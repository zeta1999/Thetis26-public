#pragma once

#include <cstddef>
#include <map>
#include <optional>
#include <shared_mutex>

namespace thetis {

/// Ordered dictionary protected by a readers-writer lock.
/// @tparam K   Key type (must be less-than comparable).
/// @tparam V   Value type.
template <typename K, typename V>
class ordered_dict {
public:
    using key_type = K;
    using mapped_type = V;

    ordered_dict() = default;

    /// Insert or update a key-value pair. Returns true if a new key was inserted.
    bool insert(const K& key, const V& value) {
        std::unique_lock lock(mtx_);
        auto [it, inserted] = map_.insert_or_assign(key, value);
        (void)it;
        return inserted;
    }

    /// Erase a key. Returns true if the key existed.
    bool erase(const K& key) {
        std::unique_lock lock(mtx_);
        return map_.erase(key) > 0;
    }

    /// Find a key. Returns std::nullopt if not found.
    std::optional<V> find(const K& key) const {
        std::shared_lock lock(mtx_);
        auto it = map_.find(key);
        if (it == map_.end()) return std::nullopt;
        return it->second;
    }

    /// Check if a key exists.
    bool contains(const K& key) const {
        std::shared_lock lock(mtx_);
        return map_.count(key) > 0;
    }

    std::size_t size() const {
        std::shared_lock lock(mtx_);
        return map_.size();
    }

    bool empty() const {
        std::shared_lock lock(mtx_);
        return map_.empty();
    }

private:
    std::map<K, V>              map_;
    mutable std::shared_mutex   mtx_;
};

} // namespace thetis
