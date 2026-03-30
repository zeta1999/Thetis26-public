#pragma once

/// @file stack.hpp
/// @brief Thread-safe stack (lock-based, mutex + vector).

#include <mutex>
#include <optional>
#include <vector>

namespace thetis {

template <typename T>
class stack {
    std::vector<T> data_;
    mutable std::mutex mtx_;

public:
    using value_type = T;

    void push(const T& val) {
        std::lock_guard lk(mtx_);
        data_.push_back(val);
    }

    std::optional<T> pop() {
        std::lock_guard lk(mtx_);
        if (data_.empty())
            return std::nullopt;
        T val = std::move(data_.back());
        data_.pop_back();
        return val;
    }

    std::size_t size() const {
        std::lock_guard lk(mtx_);
        return data_.size();
    }

    bool empty() const {
        std::lock_guard lk(mtx_);
        return data_.empty();
    }
};

} // namespace thetis
