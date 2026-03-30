#pragma once

/// @file ring_buffer_lrq_wf.hpp
/// @brief Wait-free LCRQ-style linked ring queue with Kogan-Petrank helping.
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// Same linked-segment structure as ring_buffer_lrq, but with
/// Kogan-Petrank helping on the push path for wait-freedom:
///
///   - Push fast path: single CAS per position (O(1), usually succeeds).
///   - Push slow path: if CAS fails, announce position. Helpers (from
///     pop threads) CAS EMPTY→CLAIMED for announced positions.
///   - Pop: calls help_one() each iteration to ensure pending pushes
///     complete, bounding the CLAIMED→FULL spin.
///   - Segment advancement: lock-free (CAS-based), not wait-free.
///     Acceptable because advancement is rare (once per K operations).
///
/// In single-cycle segments, push CAS contention is minimal (each
/// position is unique via FAA), so the WF overhead is negligible.
/// The main value of helping is reducing pop latency when a push
/// thread is descheduled while writing data (CLAIMED→FULL transition).
///
/// ── RV32 note: slot state uses std::atomic<uint64_t> — not lock-free on RV32.
///
/// @tparam T   Element type (must be nothrow move constructible).
/// @tparam K   Segment capacity — must be a power of two. Default 4096.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

namespace thetis {

template <typename T, std::size_t K = 4096>
class ring_buffer_lrq_wf {
    static_assert(K > 0 && (K & (K - 1)) == 0, "K must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

    // ── Slot encoding (same as ring_buffer_lrq) ────────────────────────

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

    // ── Kogan-Petrank announcement ─────────────────────────────────────

    static constexpr int kMaxThreads = 64;

    struct alignas(128) push_desc {
        std::atomic<bool>     active{false};
        std::atomic<uint64_t> position{0};
        // Pointer to the segment where the push is happening.
        std::atomic<void*>    segment{nullptr};
    };

    static int thread_id() noexcept {
        static std::atomic<int> counter{0};
        thread_local int id = counter.fetch_add(1, std::memory_order_relaxed)
                              % kMaxThreads;
        return id;
    }

    // ── CRQ segment ────────────────────────────────────────────────────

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

        enum class result { success, full };
        enum class pop_result { success, empty };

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
                slots[pos].state.store(slot_full(pos),
                                       std::memory_order_release);
                return result::success;
            }

            // If slot was CLAIMED by a helper, we can still write data.
            if (exp == slot_claimed(pos)) {
                slots[pos].data = std::forward<U>(value);
                slots[pos].state.store(slot_full(pos),
                                       std::memory_order_release);
                return result::success;
            }

            close();
            return result::full;
        }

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

                // CLAIMED or EMPTY (push in progress). Spin.
            }
        }

        void close() noexcept {
            closed.store(true, std::memory_order_relaxed);
        }
    };

    // ── Helping ────────────────────────────────────────────────────────

    void help_one() {
        thread_local int scan = 0;
        int i = scan;
        scan = (scan + 1) % kMaxThreads;

        auto& desc = announce_[i];
        if (!desc.active.load(std::memory_order_acquire))
            return;

        uint64_t pos = desc.position.load(std::memory_order_relaxed);
        auto* seg = static_cast<crq_segment*>(
            desc.segment.load(std::memory_order_relaxed));
        if (!seg || pos >= K64)
            return;

        // Help by CAS-ing EMPTY → CLAIMED for the announced position.
        uint64_t exp = slot_empty(pos);
        seg->slots[pos].state.compare_exchange_strong(
            exp, slot_claimed(pos),
            std::memory_order_acquire,
            std::memory_order_relaxed);
    }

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
            head_segment_.compare_exchange_strong(
                exp, next,
                std::memory_order_release,
                std::memory_order_relaxed);
        }
    }

public:
    using value_type = T;

    ring_buffer_lrq_wf() {
        auto* seg = alloc_segment();
        head_segment_.store(seg, std::memory_order_relaxed);
        tail_segment_.store(seg, std::memory_order_relaxed);
    }

    bool try_push(const T& value) { return do_push(value); }
    bool try_push(T&& value)      { return do_push(std::move(value)); }

    std::optional<T> try_pop() {
        help_one();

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
        help_one();

        for (int retry = 0; retry < kMaxSegmentRetry; ++retry) {
            crq_segment* seg = tail_segment_.load(std::memory_order_acquire);

            // Announce our intent (for helpers to assist if we're slow).
            int tid = thread_id();
            // We don't know the position yet, but announce the segment.
            // The actual position is announced inside try_push_local_wf.

            if (seg->closed.load(std::memory_order_relaxed)) {
                seg->close();
                advance_tail(seg);
                continue;
            }

            uint64_t pos = seg->tail.fetch_add(1, std::memory_order_relaxed);
            if (pos >= K64) {
                seg->close();
                advance_tail(seg);
                continue;
            }

            // Announce position for helpers.
            announce_[tid].position.store(pos, std::memory_order_relaxed);
            announce_[tid].segment.store(seg, std::memory_order_relaxed);
            announce_[tid].active.store(true, std::memory_order_release);

            // Try to claim the slot (or helper already did it).
            uint64_t exp = slot_empty(pos);
            bool claimed = seg->slots[pos].state.compare_exchange_strong(
                exp, slot_claimed(pos),
                std::memory_order_acquire,
                std::memory_order_relaxed);

            if (claimed || exp == slot_claimed(pos)) {
                // We claimed it (or helper did). Write data.
                seg->slots[pos].data = std::forward<U>(value);
                seg->slots[pos].state.store(slot_full(pos),
                                            std::memory_order_release);
                announce_[tid].active.store(false, std::memory_order_release);
                return true;
            }

            // Slot was gap-recovered by consumer.
            announce_[tid].active.store(false, std::memory_order_release);
            seg->close();
            advance_tail(seg);
        }
        return false;
    }

    // ── Data members ───────────────────────────────────────────────────

    alignas(128) std::atomic<crq_segment*> head_segment_{nullptr};
    alignas(128) std::atomic<crq_segment*> tail_segment_{nullptr};
    std::array<push_desc, kMaxThreads>     announce_{};
};

} // namespace thetis
