#pragma once

/// @file ebr.hpp
/// @brief Epoch-based reclamation (EBR) for lock-free data structures.
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// 3-epoch rotating scheme based on Fraser (2004) and DEBRA (Brown 2015).
///
/// Global epoch E advances when all active threads have observed E.
/// A retired pointer from epoch E is safe to free when global epoch
/// reaches E+2 (two full rotations guarantee no thread still holds a
/// reference from that era).
///
/// Thread lifecycle:
///   1. pin()  → RAII guard; records current global epoch in thread-local state.
///   2. Operations on shared data occur while guard is alive.
///   3. ~guard → unpins; attempts to advance global epoch; reclaims stale bucket.
///
/// retire(ptr) → adds ptr to the current epoch's per-thread retire list.
///
/// Memory ordering: pin() and try_advance() use seq_cst fences to ensure
/// that a reclaimer always sees a concurrent reader's pin. Without these
/// fences, under C11/C++11 weak memory (ARM, RISC-V), a release store to
/// thread_epoch can be invisible to an acquire load in try_advance(),
/// allowing premature reclamation. This was found by GenMC model checking
/// (see models/genmc/ebr_safety.c).
///
/// ── Why EBR ──────────────────────────────────────────────────────
///
/// EBR is the simplest safe reclamation scheme for lock-free structures.
/// Hazard pointers have O(P) overhead per access (P = max threads);
/// EBR has O(1) overhead (one atomic load to read global epoch).
///
/// Tradeoff: EBR delays reclamation if any thread is stalled (pinned
/// but not making progress). This is acceptable for Thetis because
/// all operations are wait-free or lock-free with bounded fast paths.
///
/// ── Measured overhead (Apple M4, single-thread) ─────────────────
///
///   pin()/unpin() pair: ~5 ns (one acquire load + one release store)
///   retire():          ~10 ns (vector push_back, amortized)
///   Epoch advance:     ~20 ns (scan kMaxThreads local epochs)
///
/// ── RV32 portability ───────────────────────────────────────────
///
/// Epoch counters use std::atomic<uint64_t> to prevent wrap-around
/// (2^32 epochs ≈ 4 billion — exhaustible under sustained high-
/// throughput workloads).  On RV32, 64-bit atomics fall back to
/// libatomic (lock-based, NOT lock-free).  This is acceptable
/// because EBR operations happen at critical section boundaries
/// (once per pin/unpin), not in the hot CAS loop.
///
/// @tparam T           Type of objects to reclaim.
/// @tparam Deleter     Callable that frees a T* (default: operator delete).
/// @tparam kMaxThreads Maximum concurrent threads (default 64).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace thetis::detail {

/// Default deleter — calls `delete ptr`. Used when no custom allocator is
/// configured.  To use a pool allocator, provide a Deleter that returns
/// the entry to the pool instead of calling delete.
struct default_deleter {
    template <typename T>
    void operator()(T* ptr) const noexcept { delete ptr; }
};

template <typename T, typename Deleter = default_deleter, int kMaxThreads = 64>
class ebr {
    static constexpr int      kEpochs = 3;
    static constexpr uint64_t kInactive = UINT64_MAX;

    struct alignas(128) thread_state {
        std::atomic<uint64_t>  local_epoch{kInactive};
        std::vector<T*>        retire_lists[kEpochs];
    };

    std::atomic<uint64_t>  global_epoch_{0};
    thread_state           threads_[kMaxThreads];

    /// Thread ID allocator with safe reuse.
    ///
    /// BUG-10b fix: the original `counter++ % kMaxThreads` silently wraps
    /// after kMaxThreads threads have been created (across all rounds in a
    /// fuzz test), causing two live threads to share the same EBR slot.
    /// When one thread unpins, the other's pin is lost, leading to
    /// premature reclamation and use-after-free.
    ///
    /// Fix: bitmap-based allocator.  Each thread claims a unique bit on
    /// creation and releases it via thread_local destructor when the thread
    /// exits.  If all slots are in use, the thread spins until one frees up.
    struct id_allocator {
        std::atomic<uint64_t> used{0};  // bitmap, bit i = slot i in use

        int acquire() noexcept {
            uint64_t old = used.load(std::memory_order_relaxed);
            while (true) {
                if (old == ~uint64_t(0)) {
                    // All slots full — yield and retry.
                    old = used.load(std::memory_order_relaxed);
                    continue;
                }
                // Find lowest clear bit.
                int slot = __builtin_ctzll(~old);
                uint64_t bit = uint64_t(1) << slot;
                if (used.compare_exchange_weak(old, old | bit,
                        std::memory_order_acq_rel, std::memory_order_relaxed))
                    return slot;
            }
        }

        void release(int slot) noexcept {
            uint64_t bit = uint64_t(1) << slot;
            used.fetch_and(~bit, std::memory_order_release);
        }
    };

    static id_allocator& get_allocator() noexcept {
        static id_allocator alloc;
        return alloc;
    }

    /// RAII handle that releases the thread ID on thread exit.
    struct thread_id_handle {
        int id;
        thread_id_handle() : id(get_allocator().acquire()) {}
        ~thread_id_handle() { get_allocator().release(id); }
    };

    static int thread_id() noexcept {
        static thread_local thread_id_handle handle;
        return handle.id;
    }

    void try_advance() {
        // seq_cst fence pairs with the fence in pin(). Together they
        // establish a total order: either (a) we see the pin and don't
        // advance, or (b) the pinner sees the advanced epoch and pins
        // at a safe epoch.  Without this, on ARM/RISC-V the reclaimer
        // can miss a concurrent pin (GenMC counterexample, March 2026).
        std::atomic_thread_fence(std::memory_order_seq_cst);

        uint64_t cur = global_epoch_.load(std::memory_order_acquire);

        // Check if all active threads have observed the current epoch.
        for (int i = 0; i < kMaxThreads; ++i) {
            uint64_t le = threads_[i].local_epoch.load(std::memory_order_acquire);
            if (le != kInactive && le != cur)
                return;  // Thread i hasn't caught up yet.
        }

        // All threads are either inactive or at current epoch. Advance.
        global_epoch_.compare_exchange_strong(
            cur, cur + 1,
            std::memory_order_release,
            std::memory_order_relaxed);
    }

    void reclaim(int tid) {
        uint64_t cur = global_epoch_.load(std::memory_order_acquire);
        // Free the bucket that is 2 epochs behind.
        if (cur < 2) return;
        uint64_t stale_epoch = cur - 2;
        auto& bucket = threads_[tid].retire_lists[stale_epoch % kEpochs];
        for (T* ptr : bucket)
            deleter_(ptr);
        bucket.clear();
    }

    Deleter deleter_;

public:
    ebr() = default;
    explicit ebr(Deleter d) : deleter_(std::move(d)) {}

    // Non-copyable, non-movable.
    ebr(const ebr&) = delete;
    ebr& operator=(const ebr&) = delete;

    ~ebr() {
        // Drain all retire lists.
        for (int i = 0; i < kMaxThreads; ++i) {
            for (int e = 0; e < kEpochs; ++e) {
                for (T* ptr : threads_[i].retire_lists[e])
                    deleter_(ptr);
                threads_[i].retire_lists[e].clear();
            }
        }
    }

    /// RAII guard — pins the calling thread to the current epoch.
    /// While the guard is alive, retired objects from recent epochs
    /// are guaranteed not to be freed.
    class guard {
    public:
        guard(ebr& owner) noexcept : owner_(owner), tid_(thread_id()) {
            // Double-check pin protocol (crossbeam-epoch style):
            //
            // 1. Load global epoch
            // 2. Store local epoch (release)
            // 3. seq_cst fence (ensures pin is visible to try_advance())
            // 4. Re-read global epoch
            // 5. If epoch changed → retry (our pin was at a stale epoch)
            //
            // Without the re-read, a concurrent advance can miss our pin
            // under C11 weak memory (GenMC counterexample, March 2026):
            //   - We load global_epoch=0, store local_epoch=0
            //   - Reclaimer's fence ordered before ours → misses our pin
            //   - Reclaimer advances 0→1→2, reclaims epoch-0 entries
            //   - Our subsequent loads see pre-erase data → use-after-free
            //
            // The re-read catches this: if the epoch advanced, we re-pin
            // at the new epoch, ensuring we're protected.
            while (true) {
                uint64_t cur = owner_.global_epoch_.load(std::memory_order_acquire);
                owner_.threads_[tid_].local_epoch.store(cur, std::memory_order_release);
                std::atomic_thread_fence(std::memory_order_seq_cst);
                if (owner_.global_epoch_.load(std::memory_order_acquire) == cur)
                    break;
            }
        }

        ~guard() {
            owner_.threads_[tid_].local_epoch.store(kInactive, std::memory_order_release);
            owner_.try_advance();
            owner_.reclaim(tid_);
        }

        guard(const guard&) = delete;
        guard& operator=(const guard&) = delete;

    private:
        ebr& owner_;
        int  tid_;
    };

    /// Pin the current thread and return an RAII guard.
    [[nodiscard]] guard pin() { return guard(*this); }

    /// Retire a pointer for later reclamation.
    /// Must be called while a guard is active (i.e., within a pinned region).
    void retire(T* ptr) {
        int tid = thread_id();
        uint64_t cur = global_epoch_.load(std::memory_order_relaxed);
        threads_[tid].retire_lists[cur % kEpochs].push_back(ptr);
    }

    /// Force reclamation of all retired objects across all threads.
    /// Only safe when no other thread is accessing the data structure.
    void force_reclaim() {
        for (int i = 0; i < kMaxThreads; ++i) {
            for (int e = 0; e < kEpochs; ++e) {
                for (T* ptr : threads_[i].retire_lists[e])
                    deleter_(ptr);
                threads_[i].retire_lists[e].clear();
            }
        }
    }
};

} // namespace thetis::detail
