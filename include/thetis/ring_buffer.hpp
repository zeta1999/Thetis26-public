#pragma once

#include <array>
#include <cstddef>
#include <mutex>
#include <optional>
#include <type_traits>

namespace thetis {

/// Mutex-protected fixed-size ring buffer.
/// @tparam T   Element type (must be nothrow move constructible).
/// @tparam N   Capacity — must be a power of two.
template <typename T, std::size_t N>
class ring_buffer {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
    static_assert(std::is_nothrow_move_constructible_v<T>);

public:
    using value_type = T;

    ring_buffer() noexcept = default;

    /// Try to push a value. Returns false if full.
    bool try_push(const T& value) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (count_ == N) return false;
        buf_[tail_] = value;
        tail_ = (tail_ + 1) & mask_;
        ++count_;
        return true;
    }

    bool try_push(T&& value) {
        std::lock_guard<std::mutex> lock(mtx_);
        if (count_ == N) return false;
        buf_[tail_] = std::move(value);
        tail_ = (tail_ + 1) & mask_;
        ++count_;
        return true;
    }

    /// Try to pop a value. Returns std::nullopt if empty.
    std::optional<T> try_pop() {
        std::lock_guard<std::mutex> lock(mtx_);
        if (count_ == 0) return std::nullopt;
        T val = std::move(buf_[head_]);
        head_ = (head_ + 1) & mask_;
        --count_;
        return val;
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return count_;
    }

    bool empty() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return count_ == 0;
    }

    bool full() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return count_ == N;
    }

    static constexpr std::size_t capacity() noexcept { return N; }

private:
    static constexpr std::size_t mask_ = N - 1;

    std::array<T, N>    buf_{};
    std::size_t         head_{0};
    std::size_t         tail_{0};
    std::size_t         count_{0};
    mutable std::mutex  mtx_;
};

} // namespace thetis
