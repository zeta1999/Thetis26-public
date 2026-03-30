#pragma once

/// @file ring_buffer_lf_v2.hpp
/// @brief Improved lock-free MPMC ring buffer (Vyukov, 128-byte aligned).
///
/// Same Vyukov bounded MPMC queue algorithm as ring_buffer_lf, with two
/// improvements:
///
/// 1. **128-byte alignment** on head_/tail_ — matches kCacheBytes from
///    detail/atomic_types.hpp, isolating each counter to its own prefetch
///    pair.  v1 uses 64-byte alignment which still suffers from adjacent-line
///    prefetching false sharing on modern x86_64/AArch64.
///
/// 2. **Slot padding** — each slot is padded to a full cache line (64 bytes)
///    to prevent false sharing between adjacent slots under heavy contention.
///
/// Memory ordering is identical to ring_buffer_lf:
///   - head_/tail_ CAS: relaxed
///   - slot.seq load: acquire
///   - slot.seq store: release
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
class ring_buffer_lf_v2 {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

    // ── Per-slot layout ──────────────────────────────────────────────────
    //
    // Padded to 64 bytes to prevent false sharing between adjacent slots.

    struct alignas(64) slot {
        std::atomic<std::size_t> seq{0};
        T                        data{};
    };

public:
    using value_type = T;

    ring_buffer_lf_v2() noexcept {
        for (std::size_t i = 0; i < N; ++i)
            slots_[i].seq.store(i, std::memory_order_relaxed);
    }

    // ── try_push ──────────────────────────────────────────────────────────

    bool try_push(const T& value) {
        return do_push(value);
    }

    bool try_push(T&& value) {
        return do_push(std::move(value));
    }

    // ── try_pop ───────────────────────────────────────────────────────────

    std::optional<T> try_pop() {
        std::size_t pos = head_.load(std::memory_order_relaxed);

        for (;;) {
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
                return std::nullopt;
            } else {
                pos = head_.load(std::memory_order_relaxed);
            }
        }
    }

    // ── Observers ─────────────────────────────────────────────────────────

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

        for (;;) {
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
                return false;
            } else {
                pos = tail_.load(std::memory_order_relaxed);
            }
        }
    }

    // 128-byte aligned indices — full prefetch-pair isolation.
    // v1 uses 64-byte alignment which still suffers from adjacent-line
    // prefetch false sharing.
    alignas(128) std::atomic<std::size_t> head_{0};
    alignas(128) std::atomic<std::size_t> tail_{0};
    std::array<slot, N>                   slots_{};
};

} // namespace thetis
