#pragma once

/// @file ring_buffer_lf_v3.hpp
/// @brief SCQ-style FAA lock-free MPMC ring buffer.
///
/// Replaces the CAS-based Vyukov design (v1/v2) with fetch-add on head/tail
/// and per-slot generation flags, inspired by Nikolaev's SCQ (SPAA 2022).
///
/// Key differences from Vyukov:
///   - head_/tail_ are claimed with fetch_add (always succeeds first try)
///   - Each slot has a generation-encoded state flag with three phases:
///     EMPTY (available for push), CLAIMED (push writing), FULL (pop ready)
///   - CAS on per-slot state handles push abandonment and gap recovery
///   - Per-slot contention replaces CAS retry loops on head/tail
///
/// ── RV32 portability ───────────────────────────────────────────
///
/// Slot state and head/tail use std::atomic<uint64_t>.  On RV32,
/// 64-bit atomics fall back to libatomic (NOT lock-free).  The v1/v2
/// variants (ring_buffer_lf.hpp, ring_buffer_wf.hpp) use size_t-based
/// counters and are fully lock-free on RV32.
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
class ring_buffer_lf_v3 {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

    // ── Slot state encoding ─────────────────────────────────────────────
    //
    // state = 3 * cycle_key + phase
    //   cycle_key = cycle * N + idx
    //   phase: 0 = EMPTY, 1 = CLAIMED (push writing data), 2 = FULL
    //
    // Ordering: EMPTY(C) < CLAIMED(C) < FULL(C) < EMPTY(C+1) < ...

    static constexpr uint64_t N64 = static_cast<uint64_t>(N);
    static constexpr uint64_t mask_ = N64 - 1;
    static constexpr int kMaxSpin = 1 << 14;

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

public:
    using value_type = T;

    ring_buffer_lf_v3() noexcept {
        for (std::size_t i = 0; i < N; ++i)
            slots_[i].state.store(make_state(0, i, PHASE_EMPTY),
                                  std::memory_order_relaxed);
    }

    // ── try_push ──────────────────────────────────────────────────────────

    bool try_push(const T& value) { return do_push(value); }
    bool try_push(T&& value)      { return do_push(std::move(value)); }

    // ── try_pop ───────────────────────────────────────────────────────────

    std::optional<T> try_pop() {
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

        // Spin until slot reaches a state we can handle.
        // FULL(our cycle)   → consume data (success)
        // EMPTY(our cycle)  → push abandoned, CAS to next_empty (gap)
        // CLAIMED(our cycle)→ push writing data, will complete (spin)
        // prev-cycle state  → prev consumer will resolve (spin)
        // s > FULL          → recycled past us (return nullopt)
        //
        // Only FULL, EMPTY(gap), and s>FULL are terminal. CLAIMED and
        // prev-cycle always resolve because push/prev-pop always complete
        // within a bounded number of steps.
        for (;;) {
            uint64_t s = slots_[idx].state.load(std::memory_order_acquire);

            if (s == st_full) {
                T result = std::move(slots_[idx].data);
                slots_[idx].state.store(next_empty,
                                        std::memory_order_release);
                return result;
            }

            if (s > st_full) {
                return std::nullopt;
            }

            if (s == st_empty) {
                uint64_t exp = st_empty;
                if (slots_[idx].state.compare_exchange_strong(
                        exp, next_empty,
                        std::memory_order_release,
                        std::memory_order_relaxed)) {
                    return std::nullopt;
                }
                // CAS failed — push just claimed. Retry.
                continue;
            }

            // CLAIMED or prev-cycle: keep spinning.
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

        uint64_t st_empty = make_state(cycle, idx, PHASE_EMPTY);
        uint64_t st_claimed = make_state(cycle, idx, PHASE_CLAIMED);
        uint64_t st_full = make_state(cycle, idx, PHASE_FULL);

        for (int spin = 0; spin < kMaxSpin; ++spin) {
            uint64_t s = slots_[idx].state.load(std::memory_order_acquire);

            if (s == st_empty) {
                // CAS EMPTY → CLAIMED to atomically claim the slot.
                uint64_t exp = st_empty;
                if (slots_[idx].state.compare_exchange_strong(
                        exp, st_claimed,
                        std::memory_order_acquire,
                        std::memory_order_relaxed)) {
                    // Slot claimed. Write data then mark FULL.
                    slots_[idx].data = std::forward<U>(value);
                    slots_[idx].state.store(st_full,
                                            std::memory_order_release);
                    return true;
                }
                // CAS failed — consumer CAS'd EMPTY→next_empty (gap recovery).
                // Retry will see s > st_empty and return false.
                continue;
            }

            if (s > st_empty) {
                // Slot recycled past us — queue was full or consumer recovered.
                return false;
            }

            // s < st_empty: prev cycle not freed yet. Keep spinning.
        }

        return false;  // spin budget exhausted
    }

    // 128-byte aligned indices — full prefetch-pair isolation.
    alignas(128) std::atomic<uint64_t> head_{0};
    alignas(128) std::atomic<uint64_t> tail_{0};
    std::array<slot, N>                slots_{};
};

} // namespace thetis
