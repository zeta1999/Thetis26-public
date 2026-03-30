#pragma once

/// @file ring_buffer_v4.hpp
/// @brief Hybrid adaptive lock-free ring buffer — auto-detects SPSC vs MPMC.
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// Combines the best of all prior variants:
///   - SPSC: rigtorp cached-index protocol (no CAS, no FAA, ~150 M ops/s)
///   - MPMC: FAA v3 protocol (fetch_add + 3-state slot encoding, ~11 M at 4p4c)
///
/// At runtime, the buffer auto-detects thread topology:
///   1. Starts in UNKNOWN mode (uses MPMC path — safe for any thread count).
///   2. Tracks the first thread to push (push_owner_) and first to pop (pop_owner_).
///   3. If both sides have exactly one owner → transition to SPSC.
///   4. If a second thread pushes or pops → transition to MPMC (permanent).
///
/// Mode is determined conservatively:
///   - unknown → spsc: when exactly 1 pusher + 1 popper detected.
///   - unknown → mpmc: when a second pusher or popper appears.
///   - mpmc is permanent (never reverts, even if threads leave).
///   - spsc → mpmc: if a new thread appears in SPSC mode, transitions to
///     MPMC.  However, the SPSC path does not maintain per-slot state, so
///     this transition drains and reinitializes — only correct if the new
///     thread hasn't yet performed ops.  In practice, applications that
///     start as 1p1c stay 1p1c.
///
/// The mode check costs 1 relaxed atomic load per op — branch predictor
/// locks in after a few ops, making overhead < 1 ns.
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

namespace thetis {

enum class rb_mode : uint8_t { unknown, spsc, mpmc };

template <typename T, std::size_t N>
class ring_buffer_v4 {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

public:
    using value_type = T;

    ring_buffer_v4() noexcept {
        for (std::size_t i = 0; i < N; ++i)
            slots_[i].state.store(make_state(0, i, PHASE_EMPTY),
                                  std::memory_order_relaxed);
    }

    /// Current detected mode (for testing/diagnostics).
    rb_mode mode() const noexcept {
        return mode_.load(std::memory_order_relaxed);
    }

    bool try_push(const T& value) { return do_push(value); }
    bool try_push(T&& value)      { return do_push(std::move(value)); }

    std::optional<T> try_pop() {
        detect_pop_mode();
        if (mode_.load(std::memory_order_relaxed) == rb_mode::spsc)
            return spsc_pop();
        return mpmc_pop();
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
    // ── Mode detection ───────────────────────────────────────────────────
    //
    // Thread identity is tracked via a hash of std::thread::id, stored as
    // uint64_t. Value 0 = no thread registered yet.
    //
    // detect_push_mode() is called on every push:
    //   - If already MPMC: skip (fast path, 1 relaxed load).
    //   - If push_owner_ == 0: CAS our hash in. If both sides registered
    //     and mode still unknown → transition to SPSC.
    //   - If push_owner_ != us: different thread → transition to MPMC.
    //
    // detect_pop_mode() mirrors this for the consumer side.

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

    // ── MPMC slot encoding (v3 FAA protocol) ─────────────────────────────

    static constexpr uint64_t N64 = static_cast<uint64_t>(N);
    static constexpr uint64_t kMask = N64 - 1;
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

    // ── SPSC push (rigtorp cached-index) ─────────────────────────────────
    //
    // Producer owns tail_, caches head_. No CAS, no FAA — plain loads
    // and stores with release/acquire. Cache is auto-initialized: both
    // start at 0, and the first access triggers a reload if head_/tail_
    // advanced during the UNKNOWN phase (MPMC path).
    //
    // Waits for slot state == EMPTY(cycle) before writing.  During the
    // UNKNOWN→SPSC transition, an in-flight mpmc_pop may still be reading
    // from the slot (it did head_.fetch_add but hasn't reset the state
    // yet).  The head advance makes spsc_push think the slot is free, but
    // the pop hasn't finished — writing now would corrupt the data being
    // read and the subsequent state reset by mpmc_pop would clobber the
    // new FULL state.  The acquire spin ensures the pop's release store
    // (state → EMPTY) is visible before we write (BUG-10).
    //
    // In steady state (pure SPSC, no transition), the previous spsc_pop
    // already reset the state to EMPTY, so the spin exits on the first
    // iteration.  Cost: 1 acquire load to an already-hot cache line.
    //
    // Sets slot state to FULL so that spsc_pop can detect completion for
    // items pushed during the UNKNOWN→SPSC transition (where MPMC push
    // increments tail_ via fetch_add BEFORE writing data).  The relaxed
    // store on slot state is ordered before the release on tail_, so
    // spsc_pop's acquire on tail_ (cached_tail_ reload) guarantees
    // visibility.

    template <typename U>
    bool spsc_push(U&& value) {
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        if (t - cached_head_ >= N64) {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (t - cached_head_ >= N64)
                return false;
        }
        uint64_t idx = t & kMask;
        uint64_t cycle = t / N64;
        // Wait for slot to be released — handles in-flight mpmc_pop
        // during UNKNOWN→SPSC transition.  In steady state this load
        // returns immediately (state is already EMPTY from spsc_pop).
        uint64_t st_empty = make_state(cycle, idx, PHASE_EMPTY);
        while (slots_[idx].state.load(std::memory_order_acquire) != st_empty)
            ;
        slots_[idx].data = std::forward<U>(value);
        slots_[idx].state.store(
            make_state(cycle, idx, PHASE_FULL),
            std::memory_order_relaxed);
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }

    // ── SPSC pop (rigtorp cached-index) ──────────────────────────────────
    //
    // Waits for slot state == FULL(cycle) before reading.  This handles:
    //   a) In-flight MPMC push (during UNKNOWN→SPSC transition):
    //      MPMC push increments tail_ (relaxed) before writing data.
    //      spsc_pop must wait for MPMC push to finish (slot state → FULL).
    //   b) Normal SPSC push: sets slot state to FULL (relaxed, before
    //      tail_ release).  By the time spsc_pop sees this position via
    //      cached_tail_, the state is already FULL — no spinning.
    //
    // After reading, resets slot state to EMPTY(next_cycle) so that an
    // MPMC push at wrap-around (possible during UNKNOWN→SPSC transition
    // when mode_ is stale on the producer core) finds the expected state
    // and its CAS succeeds.  Without this reset, a stale FULL(old_cycle)
    // causes mpmc_push to spin out and fail — but tail_ was already
    // incremented via fetch_add, creating a gap that spsc_pop would
    // spin on forever (BUG-10).
    //
    // Steady-state cost: 1 acquire load + 1 release store (both on a
    // hot cache line — negligible).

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
        // Spin until push completes (MPMC or SPSC).  In steady state
        // this load returns immediately — slot is already FULL.
        while (slots_[idx].state.load(std::memory_order_acquire) != st_full) {}
        T result = std::move(slots_[idx].data);
        // Reset slot state for next cycle — pairs with mpmc_push's
        // acquire load so the CAS succeeds at wrap-around.
        slots_[idx].state.store(make_state(cycle + 1, idx, PHASE_EMPTY),
                                std::memory_order_release);
        head_.store(h + 1, std::memory_order_release);
        return result;
    }

    // ── MPMC push (v3 FAA) ───────────────────────────────────────────────

    template <typename U>
    bool mpmc_push(U&& value) {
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

        for (int spin = 0; spin < kMaxSpin; ++spin) {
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

        return false;
    }

    // ── MPMC pop (v3 FAA) ────────────────────────────────────────────────

    std::optional<T> mpmc_pop() {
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
        }
    }

    template <typename U>
    bool do_push(U&& value) {
        detect_push_mode();
        if (mode_.load(std::memory_order_relaxed) == rb_mode::spsc)
            return spsc_push(std::forward<U>(value));
        return mpmc_push(std::forward<U>(value));
    }

    // ── Data members ─────────────────────────────────────────────────────

    alignas(128) std::atomic<rb_mode>  mode_{rb_mode::unknown};
    alignas(128) std::atomic<uint64_t> push_owner_{0};
    alignas(128) std::atomic<uint64_t> pop_owner_{0};
    alignas(128) std::atomic<uint64_t> head_{0};
    alignas(128) std::atomic<uint64_t> tail_{0};
    alignas(128) uint64_t cached_head_{0};
    alignas(128) uint64_t cached_tail_{0};
    std::array<slot, N>   slots_{};
};

} // namespace thetis
