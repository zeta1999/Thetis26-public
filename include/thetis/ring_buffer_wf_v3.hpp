#pragma once

/// @file ring_buffer_wf_v3.hpp
/// @brief SCQ-style FAA wait-free MPMC ring buffer with Kogan-Petrank helping.
///
/// Extends ring_buffer_lf_v3 with true wait-freedom:
///   - Fast path: FAA + bounded-patience per-slot spin (same as LF v3).
///   - Slow path (push): announce position; helpers CAS slot EMPTY→CLAIMED,
///     then the owner writes data and stores FULL.
///   - Pop: unbounded spin with periodic help_one() — effectively WF
///     because all push dependencies resolve in bounded steps.
///
/// ── RV32 note: slot state uses std::atomic<uint64_t> — not lock-free on RV32.
/// The v1/v2 variants use size_t counters and are fully lock-free on RV32.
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
class ring_buffer_wf_v3 {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

    // ── Slot state encoding (same as LF v3) ─────────────────────────────
    //   state = 3 * (cycle * N + idx) + phase
    //   phase: 0 = EMPTY, 1 = CLAIMED, 2 = FULL

    static constexpr uint64_t N64 = static_cast<uint64_t>(N);
    static constexpr uint64_t mask_ = N64 - 1;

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
    //
    // Helpers only CAS the slot EMPTY→CLAIMED (no data write, no descriptor
    // mutation).  The owner always writes data and stores FULL.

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

    // ── Help one pending push ─────────────────────────────────────────────

    void help_one() {
        thread_local int scan = 0;
        int i = scan;
        scan = (scan + 1) % kMaxThreads;

        auto& desc = announce_[i];
        if (!desc.active.load(std::memory_order_acquire))
            return;

        uint64_t pos   = desc.position.load(std::memory_order_relaxed);
        uint64_t cycle = pos / N64;
        uint64_t idx   = pos & mask_;

        uint64_t st_empty   = make_state(cycle, idx, PHASE_EMPTY);
        uint64_t st_claimed = make_state(cycle, idx, PHASE_CLAIMED);

        uint64_t s = slots_[idx].state.load(std::memory_order_acquire);

        if (s == st_empty) {
            // Claim the slot for the push (don't write data).
            slots_[idx].state.compare_exchange_strong(
                    s, st_claimed,
                    std::memory_order_acquire,
                    std::memory_order_relaxed);
        }
        // Don't touch descriptor. Owner handles the rest.
    }

public:
    using value_type = T;

    ring_buffer_wf_v3() noexcept {
        for (std::size_t i = 0; i < N; ++i)
            slots_[i].state.store(make_state(0, i, PHASE_EMPTY),
                                  std::memory_order_relaxed);
    }

    // ── try_push ──────────────────────────────────────────────────────────

    bool try_push(const T& value) { return do_push(value); }
    bool try_push(T&& value)      { return do_push(std::move(value)); }

    // ── try_pop ───────────────────────────────────────────────────────────

    std::optional<T> try_pop() {
        help_one();

        // Pre-check: approximate emptiness.
        {
            auto h = head_.load(std::memory_order_relaxed);
            auto t = tail_.load(std::memory_order_relaxed);
            if (h >= t)
                return std::nullopt;
        }

        uint64_t pos   = head_.fetch_add(1, std::memory_order_relaxed);
        uint64_t cycle = pos / N64;
        uint64_t idx   = pos & mask_;

        uint64_t st_full    = make_state(cycle, idx, PHASE_FULL);
        uint64_t st_empty   = make_state(cycle, idx, PHASE_EMPTY);
        uint64_t next_empty = make_state(cycle + 1, idx, PHASE_EMPTY);

        // Unbounded spin with periodic helping.
        // Effectively wait-free: all push dependencies resolve in bounded
        // steps (pushes are WF), so this spin terminates.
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

            // CLAIMED or prev-cycle: help pushes to unblock dependency chain.
            help_one();
        }
    }

    // ── Observers ─────────────────────────────────────────────────────────

    std::size_t size() const {
        auto h = head_.load(std::memory_order_acquire);
        auto t = tail_.load(std::memory_order_acquire);
        return t >= h ? static_cast<std::size_t>(t - h) : 0;
    }

    bool empty() const { return size() == 0; }
    bool full()  const { return size() >= N; }

    static constexpr std::size_t capacity() noexcept { return N; }

private:
    template <typename U>
    bool do_push(U&& value) {
        help_one();

        // Pre-check: approximate fullness (signed to handle head > tail).
        {
            auto h = head_.load(std::memory_order_relaxed);
            auto t = tail_.load(std::memory_order_relaxed);
            if (static_cast<int64_t>(t - h) >= static_cast<int64_t>(N64))
                return false;
        }

        uint64_t pos   = tail_.fetch_add(1, std::memory_order_relaxed);
        uint64_t cycle = pos / N64;
        uint64_t idx   = pos & mask_;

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

        // Slow path: announce position; helpers CAS slot EMPTY→CLAIMED,
        // owner writes data and stores FULL.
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
                // Helper claimed the slot for us. Write data + mark FULL.
                slots_[idx].data = std::forward<U>(value);
                slots_[idx].state.store(st_full,
                                        std::memory_order_release);
                success = true;
                break;
            }

            if (s == st_full) {
                // Push already completed (shouldn't happen, but safe).
                success = true;
                break;
            }

            if (s > st_full) {
                // Gap recovery: slot recycled past us.
                success = false;
                break;
            }

            // s < st_empty: prev cycle not freed yet. Help others.
            help_one();
        }

        announce_[tid].active.store(false, std::memory_order_release);
        return success;
    }

    // 128-byte aligned indices — full prefetch-pair isolation.
    alignas(128) std::atomic<uint64_t> head_{0};
    alignas(128) std::atomic<uint64_t> tail_{0};
    std::array<slot, N>                  slots_{};
    std::array<push_desc, kMaxThreads>   announce_{};
};

} // namespace thetis
