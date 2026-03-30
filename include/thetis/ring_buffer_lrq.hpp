#pragma once

/// @file ring_buffer_lrq.hpp
/// @brief LCRQ-style linked ring queue — lock-free MPMC with segment scaling.
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// Based on Morrison & Afek's LCRQ (PPoPP 2013), adapted with the
/// FAA + 3-state slot protocol from ring_buffer_lf_v3.
///
/// The queue is a linked list of fixed-size CRQ (Concurrent Ring Queue)
/// segments. Each segment serves exactly K positions (single-cycle):
/// once K push positions are issued, the segment is closed and a new
/// one is appended. This avoids multi-cycle slot reuse complexities.
///
/// Push and pop use FAA on per-segment head/tail counters. When a
/// segment fills up, producers CAS-append a new segment; when a
/// segment drains, consumers advance to the next one.
///
/// Contention is spread across segments: producers and consumers on
/// different segments don't contend on the same cache lines. Under
/// high thread counts (8p8c+), multiple active segments reduce the
/// serialization bottleneck of a single head_/tail_ pair.
///
/// Lifecycle:  new → active → closed → drained → (leaked, no reclamation)
///
/// ── RV32 note: slot state uses std::atomic<uint64_t> — not lock-free on RV32.
///
/// @tparam T   Element type (must be nothrow move constructible).
/// @tparam K   Segment capacity — must be a power of two. Default 4096.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

namespace thetis {

template <typename T, std::size_t K = 4096>
class ring_buffer_lrq {
    static_assert(K > 0 && (K & (K - 1)) == 0, "K must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

    // ── Slot encoding ──────────────────────────────────────────────────
    //
    // Single-cycle design: each segment uses cycle 0 only.
    // state = 3 * idx + phase
    //   phase: 0 = EMPTY, 1 = CLAIMED (push writing), 2 = FULL
    //
    // After consumption, slot is set to CONSUMED (= 3*K + 3*idx) to
    // prevent any further CAS attempts.

    static constexpr uint64_t K64 = static_cast<uint64_t>(K);

    static constexpr uint64_t PHASE_EMPTY   = 0;
    static constexpr uint64_t PHASE_CLAIMED = 1;
    static constexpr uint64_t PHASE_FULL    = 2;

    static constexpr uint64_t slot_empty(uint64_t idx) noexcept {
        return 3 * idx + PHASE_EMPTY;
    }
    static constexpr uint64_t slot_claimed(uint64_t idx) noexcept {
        return 3 * idx + PHASE_CLAIMED;
    }
    static constexpr uint64_t slot_full(uint64_t idx) noexcept {
        return 3 * idx + PHASE_FULL;
    }
    static constexpr uint64_t slot_consumed(uint64_t idx) noexcept {
        return 3 * (K64 + idx);  // cycle-1 EMPTY, used as "consumed" marker
    }

    struct alignas(64) slot {
        std::atomic<uint64_t> state;
        T data{};
    };

    // ── CRQ segment ────────────────────────────────────────────────────
    //
    // Single-cycle: each segment serves positions 0..K-1. Once tail
    // reaches K, the segment is closed. Slots are never reused.

    struct crq_segment {
        alignas(128) std::atomic<uint64_t> head{0};
        alignas(128) std::atomic<uint64_t> tail{0};
        std::atomic<bool>          closed{false};
        std::atomic<crq_segment*>  next{nullptr};
        slot                       slots[K];

        crq_segment() noexcept {
            for (std::size_t i = 0; i < K; ++i)
                slots[i].state.store(slot_empty(i),
                                     std::memory_order_relaxed);
        }

        // ── Segment-local push ──────────────────────────────────────

        enum class result { success, full };

        template <typename U>
        result try_push_local(U&& value) {
            if (closed.load(std::memory_order_relaxed))
                return result::full;

            uint64_t pos = tail.fetch_add(1, std::memory_order_relaxed);

            // Single-cycle: positions beyond K are invalid.
            if (pos >= K64) {
                close();
                return result::full;
            }

            // pos is unique (FAA), and slot starts as EMPTY(pos).
            // CAS to claim it. Only fails if consumer gap-recovered.
            uint64_t exp = slot_empty(pos);
            if (slots[pos].state.compare_exchange_strong(
                    exp, slot_claimed(pos),
                    std::memory_order_acquire,
                    std::memory_order_relaxed)) {
                slots[pos].data = std::forward<U>(value);
                slots[pos].state.store(slot_full(pos),
                                       std::memory_order_release);
                return result::success;
            }

            // Consumer gap-recovered this slot. Segment is degraded.
            close();
            return result::full;
        }

        // ── Segment-local pop ───────────────────────────────────────

        enum class pop_result { success, empty };

        std::optional<T> try_pop_local(pop_result& out) {
            // Pre-check approximate emptiness.
            {
                auto h = head.load(std::memory_order_relaxed);
                auto t = tail.load(std::memory_order_relaxed);
                if (h >= t) {
                    out = pop_result::empty;
                    return std::nullopt;
                }
            }

            uint64_t pos = head.fetch_add(1, std::memory_order_relaxed);

            // Single-cycle: positions beyond K are invalid.
            if (pos >= K64) {
                out = pop_result::empty;
                return std::nullopt;
            }

            uint64_t sf   = slot_full(pos);
            uint64_t se   = slot_empty(pos);
            uint64_t scon = slot_consumed(pos);

            // Spin waiting for push to complete. The push at this position
            // either: (a) was issued (pos < tail) and will complete, or
            // (b) was never issued (pos >= tail due to pre-check race).
            //
            // Case (a): push will CAS EMPTY→CLAIMED then write data and
            //   store FULL. The push always completes once CLAIMED, so
            //   we just spin.
            // Case (b): no push exists. Gap-recover immediately.
            for (;;) {
                uint64_t s = slots[pos].state.load(std::memory_order_acquire);

                if (s == sf) {
                    T result = std::move(slots[pos].data);
                    slots[pos].state.store(scon,
                                           std::memory_order_release);
                    out = pop_result::success;
                    return result;
                }

                if (s >= scon) {
                    out = pop_result::empty;
                    return std::nullopt;
                }

                if (s == se) {
                    // Slot still EMPTY. Check if a push was issued.
                    // tail.load() gives the NEXT position to be issued.
                    // If pos >= tail, no push will ever fill this slot.
                    if (pos >= tail.load(std::memory_order_relaxed)) {
                        uint64_t exp = se;
                        if (slots[pos].state.compare_exchange_strong(
                                exp, scon,
                                std::memory_order_release,
                                std::memory_order_relaxed)) {
                            out = pop_result::empty;
                            return std::nullopt;
                        }
                        // CAS failed — push just claimed it. Retry.
                        continue;
                    }
                    // Push was issued but hasn't CAS'd yet. Spin.
                }

                // CLAIMED: push is writing data. Will store FULL soon.
                // Spin (lock-free: push always completes once claimed).
            }
        }

        void close() noexcept {
            closed.store(true, std::memory_order_relaxed);
        }
    };

    // ── Segment management ─────────────────────────────────────────────

    static constexpr int kMaxSegmentRetry = 16;

    static crq_segment* alloc_segment() {
        return new crq_segment();
    }

    void advance_tail(crq_segment* old_tail) {
        auto* seg = alloc_segment();
        crq_segment* expected_next = nullptr;
        if (old_tail->next.compare_exchange_strong(
                expected_next, seg,
                std::memory_order_release,
                std::memory_order_acquire)) {
            // We appended. Try to advance tail_segment_.
            crq_segment* exp = old_tail;
            tail_segment_.compare_exchange_strong(
                exp, seg,
                std::memory_order_release,
                std::memory_order_relaxed);
        } else {
            // Another thread already appended.
            delete seg;
            crq_segment* exp = old_tail;
            tail_segment_.compare_exchange_strong(
                exp, expected_next,
                std::memory_order_release,
                std::memory_order_relaxed);
        }
    }

    void advance_head(crq_segment* old_head) {
        crq_segment* next = old_head->next.load(std::memory_order_acquire);
        if (next) {
            crq_segment* exp = old_head;
            head_segment_.compare_exchange_strong(
                exp, next,
                std::memory_order_release,
                std::memory_order_relaxed);
        }
    }

public:
    using value_type = T;

    ring_buffer_lrq() {
        auto* seg = alloc_segment();
        head_segment_.store(seg, std::memory_order_relaxed);
        tail_segment_.store(seg, std::memory_order_relaxed);
    }

    // ── Push ───────────────────────────────────────────────────────────

    bool try_push(const T& value) { return do_push(value); }
    bool try_push(T&& value)      { return do_push(std::move(value)); }

    // ── Pop ────────────────────────────────────────────────────────────

    std::optional<T> try_pop() {
        for (int retry = 0; retry < kMaxSegmentRetry; ++retry) {
            crq_segment* seg = head_segment_.load(std::memory_order_acquire);

            typename crq_segment::pop_result pr;
            auto result = seg->try_pop_local(pr);

            if (pr == crq_segment::pop_result::success)
                return result;

            // Segment is empty — try to advance to the next one.
            crq_segment* next = seg->next.load(std::memory_order_acquire);
            if (!next)
                return std::nullopt;  // Queue truly empty.

            advance_head(seg);
        }
        return std::nullopt;
    }

    // ── Observers ──────────────────────────────────────────────────────

    bool empty() const {
        crq_segment* seg = head_segment_.load(std::memory_order_acquire);
        auto h = seg->head.load(std::memory_order_relaxed);
        auto t = seg->tail.load(std::memory_order_relaxed);
        return h >= t && !seg->next.load(std::memory_order_relaxed);
    }

    static constexpr std::size_t segment_capacity() noexcept { return K; }

private:
    template <typename U>
    bool do_push(U&& value) {
        for (int retry = 0; retry < kMaxSegmentRetry; ++retry) {
            crq_segment* seg = tail_segment_.load(std::memory_order_acquire);

            auto r = seg->try_push_local(std::forward<U>(value));
            if (r == crq_segment::result::success)
                return true;

            // Segment full — close it and try to append a new one.
            seg->close();
            advance_tail(seg);
        }
        return false;
    }

    // ── Data members ───────────────────────────────────────────────────

    alignas(128) std::atomic<crq_segment*> head_segment_{nullptr};
    alignas(128) std::atomic<crq_segment*> tail_segment_{nullptr};
};

} // namespace thetis
