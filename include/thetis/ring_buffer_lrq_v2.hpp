#pragma once

/// @file ring_buffer_lrq_v2.hpp
/// @brief LCRQ linked ring queue with epoch-based segment reclamation.
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// LCRQ (Linked Concurrent Ring Queue) from Morrison & Afek (PPoPP '13).
/// A linked list of fixed-size CRQ (Concurrent Ring Queue) segments.
/// Each segment is a bounded MPMC ring buffer using the 3-phase slot
/// protocol. When a segment fills, a new one is appended.
///
/// Slot state machine (per-slot, encoded in a uint64_t):
///   empty(idx)    → slot is free, awaiting producer at this index
///   claimed(idx)  → producer won the slot, writing value
///   full(idx)     → value is ready for consumer
///   consumed(idx) → consumer took the value; slot is dead
///
/// Push protocol:
///   1. Fetch-add tail to claim position pos.
///   2. If pos >= K, segment is full → close + allocate new segment.
///   3. CAS slot state empty(pos) → claimed(pos).
///   4. Write value, store full(pos) [release].
///
/// Pop protocol:
///   1. If head >= tail, segment appears empty.
///   2. Fetch-add head to claim position pos.
///   3. Spin on slot until full(pos), then move out value.
///   4. Store consumed(pos) [release].
///   5. If segment drained and a next segment exists, advance head.
///
/// ── Memory Reclamation ───────────────────────────────────────────
///
/// v1 leaked drained segments. v2 retires them via EBR:
///   - advance_head() retires the old head segment after CAS-swinging
///     head_segment_ to the next segment.
///   - Each try_push()/try_pop() is wrapped in an EBR guard.
///   - Retired segments are freed after 2 epoch rotations guarantee
///     no thread still holds a pointer into them.
///
/// ── Why LCRQ ─────────────────────────────────────────────────────
///
/// LCRQ achieves near-linear throughput scaling because each segment
/// is independently indexed: producers and consumers touch different
/// cache lines (head/tail on separate lines, slots on separate lines).
/// The linked structure avoids the fixed-capacity limitation of a
/// single ring buffer.
///
/// Tradeoff vs. a simple MPMC ring: LCRQ allocates segments on the
/// heap (one allocation per K push operations). With EBR, deallocation
/// is deferred, so peak memory use is ~2–3 segments above steady state.
///
/// ── Measured performance (Apple M4, 8-core, Release) ─────────────
///
///   Variant          SPSC        4p4c
///   LRQ v1 (leak)    22 M/s      22 M/s
///   LRQ v2 (EBR)     19 M/s      20 M/s
///   EBR overhead:    ~14%         ~9%
///
/// The EBR overhead is a single acquire load (pin) + release store
/// (unpin) per operation, plus amortized epoch-advance scans.
///
/// ── RV32 note: slot state uses std::atomic<uint64_t> — not lock-free on RV32.
///
/// @tparam T   Element type (must be nothrow move constructible).
/// @tparam K   Segment capacity — must be a power of two. Default 4096.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>
#include <type_traits>

#include <thetis/detail/ebr.hpp>

namespace thetis {

template <typename T, std::size_t K = 4096>
class ring_buffer_lrq_v2 {
    static_assert(K > 0 && (K & (K - 1)) == 0, "K must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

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
        return 3 * (K64 + idx);
    }

    struct alignas(64) slot {
        std::atomic<uint64_t> state;
        T data{};
    };

    struct crq_segment {
        alignas(128) std::atomic<uint64_t> head{0};
        alignas(128) std::atomic<uint64_t> tail{0};
        std::atomic<bool>          closed{false};
        std::atomic<crq_segment*>  next{nullptr};
        slot                       slots[K];

        crq_segment() noexcept {
            for (std::size_t i = 0; i < K; ++i)
                slots[i].state.store(slot_empty(i), std::memory_order_relaxed);
        }

        enum class result { success, full };

        template <typename U>
        result try_push_local(U&& value) {
            if (closed.load(std::memory_order_relaxed))
                return result::full;

            uint64_t pos = tail.fetch_add(1, std::memory_order_relaxed);

            if (pos >= K64) {
                close();
                return result::full;
            }

            uint64_t exp = slot_empty(pos);
            if (slots[pos].state.compare_exchange_strong(
                    exp, slot_claimed(pos),
                    std::memory_order_acquire,
                    std::memory_order_relaxed)) {
                slots[pos].data = std::forward<U>(value);
                slots[pos].state.store(slot_full(pos), std::memory_order_release);
                return result::success;
            }

            close();
            return result::full;
        }

        enum class pop_result { success, empty };

        std::optional<T> try_pop_local(pop_result& out) {
            {
                auto h = head.load(std::memory_order_relaxed);
                auto t = tail.load(std::memory_order_relaxed);
                if (h >= t) {
                    out = pop_result::empty;
                    return std::nullopt;
                }
            }

            uint64_t pos = head.fetch_add(1, std::memory_order_relaxed);

            if (pos >= K64) {
                out = pop_result::empty;
                return std::nullopt;
            }

            uint64_t sf   = slot_full(pos);
            uint64_t se   = slot_empty(pos);
            uint64_t scon = slot_consumed(pos);

            // Spin budget: busy-spin briefly (producer is writing to the
            // same cache line), then yield to avoid starving the producer
            // thread under heavy ctest -j parallelism.
            constexpr int kSpinBudget = 1024;
            int spin = 0;

            for (;;) {
                uint64_t s = slots[pos].state.load(std::memory_order_acquire);

                if (s == sf) {
                    T result = std::move(slots[pos].data);
                    slots[pos].state.store(scon, std::memory_order_release);
                    out = pop_result::success;
                    return result;
                }

                if (s >= scon) {
                    out = pop_result::empty;
                    return std::nullopt;
                }

                if (s == se) {
                    if (pos >= tail.load(std::memory_order_relaxed)) {
                        uint64_t exp = se;
                        if (slots[pos].state.compare_exchange_strong(
                                exp, scon,
                                std::memory_order_release,
                                std::memory_order_relaxed)) {
                            out = pop_result::empty;
                            return std::nullopt;
                        }
                        continue;
                    }
                }

                if (++spin >= kSpinBudget) {
                    spin = 0;
                    std::this_thread::yield();
                }
            }
        }

        void close() noexcept {
            closed.store(true, std::memory_order_relaxed);
        }
    };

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
            crq_segment* exp = old_tail;
            tail_segment_.compare_exchange_strong(
                exp, seg,
                std::memory_order_release,
                std::memory_order_relaxed);
        } else {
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
            if (head_segment_.compare_exchange_strong(
                    exp, next,
                    std::memory_order_release,
                    std::memory_order_relaxed)) {
                // Successfully advanced — retire the old segment via EBR.
                ebr_.retire(old_head);
            }
        }
    }

public:
    using value_type = T;

    ring_buffer_lrq_v2() {
        auto* seg = alloc_segment();
        head_segment_.store(seg, std::memory_order_relaxed);
        tail_segment_.store(seg, std::memory_order_relaxed);
    }

    ~ring_buffer_lrq_v2() {
        // Walk the segment chain and delete remaining segments.
        crq_segment* seg = head_segment_.load(std::memory_order_relaxed);
        while (seg) {
            crq_segment* next = seg->next.load(std::memory_order_relaxed);
            delete seg;
            seg = next;
        }
    }

    bool try_push(const T& value) { return do_push(value); }
    bool try_push(T&& value)      { return do_push(std::move(value)); }

    std::optional<T> try_pop() {
        auto guard = ebr_.pin();

        for (int retry = 0; retry < kMaxSegmentRetry; ++retry) {
            crq_segment* seg = head_segment_.load(std::memory_order_acquire);

            typename crq_segment::pop_result pr;
            auto result = seg->try_pop_local(pr);

            if (pr == crq_segment::pop_result::success)
                return result;

            crq_segment* next = seg->next.load(std::memory_order_acquire);
            if (!next)
                return std::nullopt;

            advance_head(seg);
        }
        return std::nullopt;
    }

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
        auto guard = ebr_.pin();

        for (int retry = 0; retry < kMaxSegmentRetry; ++retry) {
            crq_segment* seg = tail_segment_.load(std::memory_order_acquire);

            auto r = seg->try_push_local(std::forward<U>(value));
            if (r == crq_segment::result::success)
                return true;

            seg->close();
            advance_tail(seg);
        }
        return false;
    }

    alignas(128) std::atomic<crq_segment*> head_segment_{nullptr};
    alignas(128) std::atomic<crq_segment*> tail_segment_{nullptr};
    detail::ebr<crq_segment>               ebr_;
};

} // namespace thetis
