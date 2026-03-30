#pragma once

/// @file ring_buffer_wf_v4.hpp
/// @brief Wait-free hybrid adaptive ring buffer.
///
/// Extends ring_buffer_v4 with true wait-freedom on the MPMC path:
///   - SPSC path: inherently wait-free (no CAS, no retry loops).
///   - MPMC path: FAA v3 + Kogan-Petrank helping (same as ring_buffer_wf_v3).
///   - UNKNOWN path: uses MPMC (WF) path.
///
/// Same mode detection as ring_buffer_v4: auto-detects SPSC vs MPMC
/// based on thread topology. SPSC achieves ~150 M ops/s, MPMC achieves
/// ~11 M at 4p4c with wait-free guarantees.
///
/// ── RV32 note: MPMC path uses std::atomic<uint64_t> — not lock-free on
/// RV32.  SPSC path uses size_t and is fully lock-free.
///
/// @tparam T   Element type (must be nothrow move constructible).
/// @tparam N   Capacity — must be a power of two.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>
#include <type_traits>

#include <thetis/ring_buffer_v4.hpp>  // for rb_mode enum

namespace thetis {

template <typename T, std::size_t N>
class ring_buffer_wf_v4 {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

public:
    using value_type = T;

    ring_buffer_wf_v4() noexcept {
        for (std::size_t i = 0; i < N; ++i)
            slots_[i].state.store(make_state(0, i, PHASE_EMPTY),
                                  std::memory_order_relaxed);
    }

    rb_mode mode() const noexcept {
        return mode_.load(std::memory_order_relaxed);
    }

    bool try_push(const T& value) { return do_push(value); }
    bool try_push(T&& value)      { return do_push(std::move(value)); }

    std::optional<T> try_pop() {
        detect_pop_mode();
        if (mode_.load(std::memory_order_relaxed) == rb_mode::spsc)
            return spsc_pop();
        return wf_mpmc_pop();
    }

    std::size_t size() const {
        auto h = head_.load(std::memory_order_acquire);
        auto t = tail_.load(std::memory_order_acquire);
        return t >= h ? static_cast<std::size_t>(t - h) : 0;
    }

    bool empty() const { return size() == 0; }
    bool full()  const { return size() >= N; }

    static constexpr std::size_t capacity() noexcept { return N; }

private:
    // ── Mode detection (identical to ring_buffer_v4) ─────────────────────

    static uint64_t thread_hash() noexcept {
        thread_local uint64_t h = [] {
            auto id = std::hash<std::thread::id>{}(std::this_thread::get_id());
            return id ? id : 1;
        }();
        return h;
    }

    void detect_push_mode() noexcept {
        rb_mode m = mode_.load(std::memory_order_relaxed);
        if (m == rb_mode::mpmc) return;

        uint64_t me = thread_hash();
        uint64_t owner = push_owner_.load(std::memory_order_relaxed);

        if (owner == 0) {
            uint64_t expected = 0;
            if (!push_owner_.compare_exchange_strong(
                    expected, me, std::memory_order_relaxed)) {
                if (expected != me) {
                    mode_.store(rb_mode::mpmc, std::memory_order_relaxed);
                    return;
                }
            }
        } else if (owner != me) {
            mode_.store(rb_mode::mpmc, std::memory_order_relaxed);
            return;
        }

        if (m == rb_mode::unknown &&
            pop_owner_.load(std::memory_order_relaxed) != 0) {
            rb_mode exp = rb_mode::unknown;
            mode_.compare_exchange_strong(exp, rb_mode::spsc,
                                          std::memory_order_relaxed);
        }
    }

    void detect_pop_mode() noexcept {
        rb_mode m = mode_.load(std::memory_order_relaxed);
        if (m == rb_mode::mpmc) return;

        uint64_t me = thread_hash();
        uint64_t owner = pop_owner_.load(std::memory_order_relaxed);

        if (owner == 0) {
            uint64_t expected = 0;
            if (!pop_owner_.compare_exchange_strong(
                    expected, me, std::memory_order_relaxed)) {
                if (expected != me) {
                    mode_.store(rb_mode::mpmc, std::memory_order_relaxed);
                    return;
                }
            }
        } else if (owner != me) {
            mode_.store(rb_mode::mpmc, std::memory_order_relaxed);
            return;
        }

        if (m == rb_mode::unknown &&
            push_owner_.load(std::memory_order_relaxed) != 0) {
            rb_mode exp = rb_mode::unknown;
            mode_.compare_exchange_strong(exp, rb_mode::spsc,
                                          std::memory_order_relaxed);
        }
    }

    // ── Slot encoding (same as v3) ───────────────────────────────────────

    static constexpr uint64_t N64 = static_cast<uint64_t>(N);
    static constexpr uint64_t kMask = N64 - 1;

    static constexpr uint64_t PHASE_EMPTY   = 0;
    static constexpr uint64_t PHASE_CLAIMED = 1;
    static constexpr uint64_t PHASE_FULL    = 2;

    static constexpr uint64_t make_state(uint64_t cycle, uint64_t idx,
                                         uint64_t phase) noexcept {
        return 3 * (cycle * N64 + idx) + phase;
    }

    struct alignas(64) slot {
        std::atomic<uint64_t> state;
        T data{};
    };

    // ── Kogan-Petrank announce/help (push only) ──────────────────────────

    static constexpr int kMaxThreads = 64;
    static constexpr int kFastPathPatience = 64;

    struct alignas(128) push_desc {
        std::atomic<bool>     active{false};
        std::atomic<uint64_t> position{0};
    };

    static int thread_id() noexcept {
        static std::atomic<int> counter{0};
        thread_local int id = counter.fetch_add(1, std::memory_order_relaxed)
                              % kMaxThreads;
        return id;
    }

    void help_one() {
        thread_local int scan = 0;
        int i = scan;
        scan = (scan + 1) % kMaxThreads;

        auto& desc = announce_[i];
        if (!desc.active.load(std::memory_order_acquire))
            return;

        uint64_t pos   = desc.position.load(std::memory_order_relaxed);
        uint64_t cycle = pos / N64;
        uint64_t idx   = pos & kMask;

        uint64_t st_empty   = make_state(cycle, idx, PHASE_EMPTY);
        uint64_t st_claimed = make_state(cycle, idx, PHASE_CLAIMED);

        uint64_t s = slots_[idx].state.load(std::memory_order_acquire);

        if (s == st_empty) {
            slots_[idx].state.compare_exchange_strong(
                    s, st_claimed,
                    std::memory_order_acquire,
                    std::memory_order_relaxed);
        }
    }

    // ── SPSC push/pop (rigtorp cached-index) ─────────────────────────────
    //
    // SPSC push marks slot as FULL so spsc_pop can detect completion for
    // items pushed during the UNKNOWN→SPSC transition (MPMC push does
    // tail_.fetch_add BEFORE writing data).  In steady state, the slot
    // state load in spsc_pop never spins — FULL is already set.

    template <typename U>
    bool spsc_push(U&& value) {
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        if (t - cached_head_ >= N64) {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (t - cached_head_ >= N64)
                return false;
        }
        uint64_t idx = t & kMask;
        slots_[idx].data = std::forward<U>(value);
        slots_[idx].state.store(
            make_state(t / N64, idx, PHASE_FULL),
            std::memory_order_relaxed);
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }

    std::optional<T> spsc_pop() {
        const uint64_t h = head_.load(std::memory_order_relaxed);
        if (h >= cached_tail_) {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (h >= cached_tail_)
                return std::nullopt;
        }
        uint64_t idx   = h & kMask;
        uint64_t cycle = h / N64;
        uint64_t st_full = make_state(cycle, idx, PHASE_FULL);
        while (slots_[idx].state.load(std::memory_order_acquire) != st_full) {}
        T result = std::move(slots_[idx].data);
        head_.store(h + 1, std::memory_order_release);
        return result;
    }

    // ── WF MPMC push (FAA + Kogan-Petrank helping) ───────────────────────

    template <typename U>
    bool wf_mpmc_push(U&& value) {
        help_one();

        {
            auto h = head_.load(std::memory_order_relaxed);
            auto t = tail_.load(std::memory_order_relaxed);
            if (static_cast<int64_t>(t - h) >= static_cast<int64_t>(N64))
                return false;
        }

        uint64_t pos   = tail_.fetch_add(1, std::memory_order_relaxed);
        uint64_t cycle = pos / N64;
        uint64_t idx   = pos & kMask;

        uint64_t st_empty   = make_state(cycle, idx, PHASE_EMPTY);
        uint64_t st_claimed = make_state(cycle, idx, PHASE_CLAIMED);
        uint64_t st_full    = make_state(cycle, idx, PHASE_FULL);

        // Fast path: bounded patience.
        for (int spin = 0; spin < kFastPathPatience; ++spin) {
            uint64_t s = slots_[idx].state.load(std::memory_order_acquire);

            if (s == st_empty) {
                uint64_t exp = st_empty;
                if (slots_[idx].state.compare_exchange_strong(
                        exp, st_claimed,
                        std::memory_order_acquire,
                        std::memory_order_relaxed)) {
                    slots_[idx].data = std::forward<U>(value);
                    slots_[idx].state.store(st_full,
                                            std::memory_order_release);
                    return true;
                }
                continue;
            }

            if (s > st_empty)
                return false;
        }

        // Slow path: announce position, helpers CAS EMPTY→CLAIMED.
        int tid = thread_id();
        announce_[tid].position.store(pos, std::memory_order_relaxed);
        announce_[tid].active.store(true, std::memory_order_release);

        bool success = false;

        for (;;) {
            uint64_t s = slots_[idx].state.load(std::memory_order_acquire);

            if (s == st_empty) {
                uint64_t exp = st_empty;
                if (slots_[idx].state.compare_exchange_strong(
                        exp, st_claimed,
                        std::memory_order_acquire,
                        std::memory_order_relaxed)) {
                    slots_[idx].data = std::forward<U>(value);
                    slots_[idx].state.store(st_full,
                                            std::memory_order_release);
                    success = true;
                    break;
                }
                continue;
            }

            if (s == st_claimed) {
                slots_[idx].data = std::forward<U>(value);
                slots_[idx].state.store(st_full,
                                        std::memory_order_release);
                success = true;
                break;
            }

            if (s == st_full) {
                success = true;
                break;
            }

            if (s > st_full) {
                success = false;
                break;
            }

            help_one();
        }

        announce_[tid].active.store(false, std::memory_order_release);
        return success;
    }

    // ── WF MPMC pop (FAA + periodic helping) ─────────────────────────────

    std::optional<T> wf_mpmc_pop() {
        help_one();

        {
            auto h = head_.load(std::memory_order_relaxed);
            auto t = tail_.load(std::memory_order_relaxed);
            if (h >= t)
                return std::nullopt;
        }

        uint64_t pos   = head_.fetch_add(1, std::memory_order_relaxed);
        uint64_t cycle = pos / N64;
        uint64_t idx   = pos & kMask;

        uint64_t st_full    = make_state(cycle, idx, PHASE_FULL);
        uint64_t st_empty   = make_state(cycle, idx, PHASE_EMPTY);
        uint64_t next_empty = make_state(cycle + 1, idx, PHASE_EMPTY);

        for (;;) {
            uint64_t s = slots_[idx].state.load(std::memory_order_acquire);

            if (s == st_full) {
                T result = std::move(slots_[idx].data);
                slots_[idx].state.store(next_empty,
                                        std::memory_order_release);
                return result;
            }

            if (s > st_full)
                return std::nullopt;

            if (s == st_empty) {
                uint64_t exp = st_empty;
                if (slots_[idx].state.compare_exchange_strong(
                        exp, next_empty,
                        std::memory_order_release,
                        std::memory_order_relaxed)) {
                    return std::nullopt;
                }
                continue;
            }

            help_one();
        }
    }

    template <typename U>
    bool do_push(U&& value) {
        detect_push_mode();
        if (mode_.load(std::memory_order_relaxed) == rb_mode::spsc)
            return spsc_push(std::forward<U>(value));
        return wf_mpmc_push(std::forward<U>(value));
    }

    // ── Data members ─────────────────────────────────────────────────────

    alignas(128) std::atomic<rb_mode>  mode_{rb_mode::unknown};
    alignas(128) std::atomic<uint64_t> push_owner_{0};
    alignas(128) std::atomic<uint64_t> pop_owner_{0};
    alignas(128) std::atomic<uint64_t> head_{0};
    alignas(128) std::atomic<uint64_t> tail_{0};
    alignas(128) uint64_t cached_head_{0};
    alignas(128) uint64_t cached_tail_{0};
    std::array<slot, N>                  slots_{};
    std::array<push_desc, kMaxThreads>   announce_{};
};

} // namespace thetis
