#pragma once

/// @file ring_buffer_lf.hpp
/// @brief Lock-free bounded MPMC ring buffer.
///
/// Algorithm: Vyukov bounded MPMC queue, which is the clean C++ expression of
/// the cycle-based ownership protocol used in lfring_naive.h (NCQ) from
/// hermeneutic/third_party/lfqueue.
///
/// Core idea — per-slot sequence counter:
///   Each slot has an atomic sequence number that tracks which "generation"
///   it belongs to.  A producer claims slot `pos` when `slot.seq == pos`
///   (meaning the slot was consumed and is ready for reuse).  After writing
///   data, the producer publishes by setting `slot.seq = pos + 1`.
///   A consumer claims slot `pos` when `slot.seq == pos + 1` (data ready).
///   After reading, the consumer recycles by setting `slot.seq = pos + N`.
///
/// Memory ordering:
///   - head_/tail_ CAS: relaxed (just a position counter, no data dependency)
///   - slot.seq load: acquire (must see producer's data write)
///   - slot.seq store: release (must publish data before signaling readiness)
///   - No sequential consistency anywhere (matches CLAUDE.md guidance)
///
/// Progress guarantee: lock-free (at least one thread makes progress).
///   Individual operations may fail (return false / nullopt) when the queue
///   is full/empty, but they never block.
///
/// @tparam T   Element type (must be nothrow move constructible).
/// @tparam N   Capacity — must be a power of two.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

namespace thetis {

template <typename T, std::size_t N>
class ring_buffer_lf {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

    // ── Per-slot layout ──────────────────────────────────────────────────
    //
    // The sequence counter acts as the "cycle tag" from the NCQ algorithm.
    // It determines slot ownership:
    //   seq == pos     → slot is empty, ready for producer at position `pos`
    //   seq == pos + 1 → slot is full, ready for consumer at position `pos`

    struct slot {
        std::atomic<std::size_t> seq{0};
        T                        data{};
    };

public:
    using value_type = T;

    ring_buffer_lf() noexcept {
        // Initialize each slot's sequence to its index.
        // This means slot i is "ready for the producer at position i".
        for (std::size_t i = 0; i < N; ++i)
            slots_[i].seq.store(i, std::memory_order_relaxed);
    }

    // ── try_push (enqueue) ───────────────────────────────────────────────
    //
    // Corresponds to lfring_enqueue() in lfring_naive.h:
    //   1. Load tail position
    //   2. Check if the slot at that position is ready (cycle match)
    //   3. CAS tail forward to claim the position
    //   4. Write data and publish via sequence store
    //
    // In the NCQ, step 2-3 are reversed (CAS on entry word, then advance
    // tail).  The Vyukov formulation CAS'es tail directly, which is
    // equivalent but cleaner.

    bool try_push(const T& value) {
        return do_push(value);
    }

    bool try_push(T&& value) {
        return do_push(std::move(value));
    }

    // ── try_pop (dequeue) ────────────────────────────────────────────────
    //
    // Corresponds to lfring_dequeue() in lfring_naive.h:
    //   1. Load head position
    //   2. Check if the slot at that position has data (cycle match)
    //   3. CAS head forward to claim the position
    //   4. Read data and recycle slot via sequence store
    //
    // The sequence store sets seq = pos + N, which tells future producers
    // (at position pos + N) that this slot is available again.  This is
    // analogous to the "wrapping around" cycle update in the NCQ.

    std::optional<T> try_pop() {
        std::size_t pos = head_.load(std::memory_order_relaxed);

        for (;;) {
            auto& s = slots_[pos & mask_];
            std::size_t seq = s.seq.load(std::memory_order_acquire);

            auto diff = static_cast<std::ptrdiff_t>(seq)
                      - static_cast<std::ptrdiff_t>(pos + 1);

            if (diff == 0) {
                // Slot has data at this position — try to claim it.
                if (head_.compare_exchange_weak(
                        pos, pos + 1, std::memory_order_relaxed)) {
                    T result = std::move(s.data);
                    // Recycle: mark slot ready for producer at position pos + N.
                    s.seq.store(pos + mask_ + 1, std::memory_order_release);
                    return result;
                }
                // CAS failed — another consumer took it, reload pos and retry.
            } else if (diff < 0) {
                // Slot not yet filled — queue is empty.
                return std::nullopt;
            } else {
                // Stale pos — another consumer already advanced head, reload.
                pos = head_.load(std::memory_order_relaxed);
            }
        }
    }

    // ── Observers ────────────────────────────────────────────────────────

    std::size_t size() const {
        // Snapshot-based: may be slightly stale under concurrency.
        auto h = head_.load(std::memory_order_acquire);
        auto t = tail_.load(std::memory_order_acquire);
        return t >= h ? t - h : 0;
    }

    bool empty() const { return size() == 0; }
    bool full()  const { return size() >= N; }

    static constexpr std::size_t capacity() noexcept { return N; }

private:
    static constexpr std::size_t mask_ = N - 1;

    template <typename U>
    bool do_push(U&& value) {
        std::size_t pos = tail_.load(std::memory_order_relaxed);

        for (;;) {
            auto& s = slots_[pos & mask_];
            std::size_t seq = s.seq.load(std::memory_order_acquire);

            auto diff = static_cast<std::ptrdiff_t>(seq)
                      - static_cast<std::ptrdiff_t>(pos);

            if (diff == 0) {
                // Slot is empty at this position — try to claim it.
                if (tail_.compare_exchange_weak(
                        pos, pos + 1, std::memory_order_relaxed)) {
                    s.data = std::forward<U>(value);
                    // Publish: signal consumer that data is ready.
                    s.seq.store(pos + 1, std::memory_order_release);
                    return true;
                }
                // CAS failed — another producer claimed it, reload pos and retry.
            } else if (diff < 0) {
                // Slot still occupied by a previous round — queue is full.
                return false;
            } else {
                // Stale pos — another producer already advanced tail, reload.
                pos = tail_.load(std::memory_order_relaxed);
            }
        }
    }

    // Cache-line-separated indices to avoid false sharing.
    // Same pattern as __lfring { head, tail } with aligned attributes.
    std::array<slot, N>                  slots_{};
    alignas(64) std::atomic<std::size_t> head_{0};
    alignas(64) std::atomic<std::size_t> tail_{0};
};

} // namespace thetis
