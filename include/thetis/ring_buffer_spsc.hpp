#pragma once

/// @file ring_buffer_spsc.hpp
/// @brief Cached-index wait-free SPSC ring buffer (rigtorp pattern).
///
/// Algorithm: Each side locally caches the remote index and only reloads it
/// when the cached copy indicates full/empty.  This eliminates ~95% of
/// cache-line transfers compared to loading the remote atomic on every op.
///
/// Wait-free by construction: exactly 1 producer, exactly 1 consumer,
/// no CAS or retry loops.  Each operation completes in bounded steps.
///
/// Head/tail are un-masked monotonic counters — masked only when indexing
/// into buf_.  This naturally distinguishes full from empty.
///
/// Layout: each field on its own 128-byte cache-line pair (matching
/// kCacheBytes from detail/atomic_types.hpp) to prevent false sharing
/// across prefetch pairs.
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
class ring_buffer_spsc {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

    static constexpr std::size_t mask_ = N - 1;

public:
    using value_type = T;

    ring_buffer_spsc() noexcept = default;

    // ── try_push (producer only) ──────────────────────────────────────────
    //
    //  1. Load tail_ (own variable, always cache-local)
    //  2. Check cached_head_ — no remote read unless apparently full
    //  3. Write data, then publish via tail_.store(release)

    bool try_push(const T& value) {
        return do_push(value);
    }

    bool try_push(T&& value) {
        return do_push(std::move(value));
    }

    // ── try_pop (consumer only) ───────────────────────────────────────────
    //
    //  1. Load head_ (own variable, always cache-local)
    //  2. Check cached_tail_ — no remote read unless apparently empty
    //  3. Read data, then publish via head_.store(release)

    std::optional<T> try_pop() {
        const std::size_t h = head_.load(std::memory_order_relaxed);

        if (h == cached_tail_) {
            cached_tail_ = tail_.load(std::memory_order_acquire);
            if (h == cached_tail_)
                return std::nullopt;  // truly empty
        }

        T result = std::move(buf_[h & mask_]);
        head_.store(h + 1, std::memory_order_release);
        return result;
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
    template <typename U>
    bool do_push(U&& value) {
        const std::size_t t = tail_.load(std::memory_order_relaxed);

        if (t - cached_head_ >= N) {
            cached_head_ = head_.load(std::memory_order_acquire);
            if (t - cached_head_ >= N)
                return false;  // truly full
        }

        buf_[t & mask_] = std::forward<U>(value);
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }

    // Each field on its own 128-byte cache-line pair to avoid false sharing.

    alignas(128) std::atomic<std::size_t> head_{0};       // consumer writes, producer reads rarely
    alignas(128) std::size_t              cached_head_{0}; // producer-local (never shared)
    alignas(128) std::atomic<std::size_t> tail_{0};       // producer writes, consumer reads rarely
    alignas(128) std::size_t              cached_tail_{0}; // consumer-local (never shared)
    alignas(128) std::array<T, N>         buf_{};
};

} // namespace thetis
