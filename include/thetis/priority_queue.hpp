#pragma once

/// @file priority_queue.hpp
/// @brief Thread-safe priority queue (lock-based, mutex + std::priority_queue).
///
/// Min-heap: delete_min() returns the smallest key.

#include <mutex>
#include <optional>
#include <queue>
#include <utility>
#include <vector>

namespace thetis {

template <typename K, typename V>
class priority_queue {
    using entry = std::pair<K, V>;

    struct greater {
        bool operator()(const entry& a, const entry& b) const {
            return a.first > b.first;
        }
    };

    std::priority_queue<entry, std::vector<entry>, greater> pq_;
    mutable std::mutex mtx_;

public:
    using key_type = K;
    using mapped_type = V;

    void insert(const K& key, const V& value) {
        std::lock_guard lk(mtx_);
        pq_.push({key, value});
    }

    std::optional<entry> delete_min() {
        std::lock_guard lk(mtx_);
        if (pq_.empty())
            return std::nullopt;
        entry top = pq_.top();
        pq_.pop();
        return top;
    }

    std::optional<entry> peek_min() const {
        std::lock_guard lk(mtx_);
        if (pq_.empty())
            return std::nullopt;
        return pq_.top();
    }

    std::size_t size() const {
        std::lock_guard lk(mtx_);
        return pq_.size();
    }

    bool empty() const {
        std::lock_guard lk(mtx_);
        return pq_.empty();
    }
};

} // namespace thetis
