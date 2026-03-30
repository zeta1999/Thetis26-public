#pragma once

/// @file ring_buffer_wf.hpp
/// @brief Bounded-step MPMC ring buffer (SCQ-inspired, bounded patience).
///
/// Algorithm: Vyukov bounded MPMC queue (same as ring_buffer_lf) with a
/// bounded retry limit, inspired by the patience mechanism in wfring_cas2.h
/// (wCQ) from hermeneutic/third_party/lfqueue.
///
/// The wCQ algorithm uses:
///   - A fast path with bounded patience (WFRING_PATIENCE_ENQ = 16,
///     WFRING_PATIENCE_DEQ = 64)
///   - A slow path with a helping mechanism for true wait-freedom
///
/// This implementation provides the fast-path behavior: each operation
/// attempts a bounded number of CAS retries on head/tail.  If patience
/// runs out, the operation returns failure.  This gives each call a
/// bounded step count (O(kPatience) work), making it "practically
/// wait-free" / obstruction-free with bounded patience.
///
/// The per-slot sequence counter protocol is identical to ring_buffer_lf
/// (and equivalent to the cycle-based ownership in lfring_naive.h / NCQ).
/// See ring_buffer_lf.hpp for detailed documentation of the slot protocol.
///
/// Why bounded CAS instead of fetch_add?
///   The SCQ/wCQ algorithms use fetch_add on head/tail, which gives each
///   thread a unique position in O(1).  However, when try_push must fail
///   (queue full), the wasted fetch_add increment desynchronizes the
///   per-slot sequence counters, making the queue unusable after failures.
///   The CAS approach avoids this by only advancing head/tail on success.
///
/// @tparam T   Element type (must be nothrow move constructible).
/// @tparam N   Capacity — must be a power of two.

#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <type_traits>

namespace thetis {

template <typename T, std::size_t N>
class ring_buffer_wf {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

    // ── Patience constants ───────────────────────────────────────────────
    //
    // Borrowed from wfring_cas2.h:
    //   WFRING_PATIENCE_ENQ = 16   (fast path enqueue attempts)
    //   WFRING_PATIENCE_DEQ = 64   (fast path dequeue attempts)
    //
    // These bound the number of CAS loop iterations per operation.

    static constexpr int kPatienceEnq = 16;
    static constexpr int kPatienceDec = 64;

    // ── Per-slot layout ──────────────────────────────────────────────────
    //
    // Same as ring_buffer_lf: sequence counter tracks slot ownership.
    //   seq == pos     → empty, ready for producer at position pos
    //   seq == pos + 1 → full, ready for consumer at position pos

    struct slot {
        std::atomic<std::size_t> seq{0};
        T                        data{};
    };

public:
    using value_type = T;

    ring_buffer_wf() noexcept {
        for (std::size_t i = 0; i < N; ++i)
            slots_[i].seq.store(i, std::memory_order_relaxed);
    }

    // ── try_push ─────────────────────────────────────────────────────────
    //
    // Bounded-patience enqueue.  Same protocol as ring_buffer_lf::try_push
    // but stops after kPatienceEnq CAS attempts.

    bool try_push(const T& value) {
        return do_push(value);
    }

    bool try_push(T&& value) {
        return do_push(std::move(value));
    }

    // ── try_pop ──────────────────────────────────────────────────────────
    //
    // Bounded-patience dequeue.  Same protocol as ring_buffer_lf::try_pop
    // but stops after kPatienceDec CAS attempts.

    std::optional<T> try_pop() {
        std::size_t pos = head_.load(std::memory_order_relaxed);
        int patience = kPatienceDec;

        while (patience-- > 0) {
            auto& s = slots_[pos & mask_];
            std::size_t seq = s.seq.load(std::memory_order_acquire);

            auto diff = static_cast<std::ptrdiff_t>(seq)
                      - static_cast<std::ptrdiff_t>(pos + 1);

            if (diff == 0) {
                if (head_.compare_exchange_weak(
                        pos, pos + 1, std::memory_order_relaxed)) {
                    T result = std::move(s.data);
                    s.seq.store(pos + mask_ + 1, std::memory_order_release);
                    return result;
                }
            } else if (diff < 0) {
                return std::nullopt;  // Queue empty.
            } else {
                pos = head_.load(std::memory_order_relaxed);
            }
        }

        return std::nullopt;  // Patience exhausted.
    }

    // ── Observers ────────────────────────────────────────────────────────

    std::size_t size() const {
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
        int patience = kPatienceEnq;

        while (patience-- > 0) {
            auto& s = slots_[pos & mask_];
            std::size_t seq = s.seq.load(std::memory_order_acquire);

            auto diff = static_cast<std::ptrdiff_t>(seq)
                      - static_cast<std::ptrdiff_t>(pos);

            if (diff == 0) {
                if (tail_.compare_exchange_weak(
                        pos, pos + 1, std::memory_order_relaxed)) {
                    s.data = std::forward<U>(value);
                    s.seq.store(pos + 1, std::memory_order_release);
                    return true;
                }
            } else if (diff < 0) {
                return false;  // Queue full.
            } else {
                pos = tail_.load(std::memory_order_relaxed);
            }
        }

        return false;  // Patience exhausted.
    }

    std::array<slot, N>                  slots_{};
    alignas(64) std::atomic<std::size_t> head_{0};
    alignas(64) std::atomic<std::size_t> tail_{0};
};

} // namespace thetis
