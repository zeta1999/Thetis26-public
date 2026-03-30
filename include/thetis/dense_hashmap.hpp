#pragma once

#include <array>
#include <cstddef>
#include <functional>
#include <optional>
#include <shared_mutex>
#include <type_traits>
#include <utility>

namespace thetis {

/// Dense open-addressing hashmap with linear probing, protected by a
/// readers-writer lock.
///
/// @tparam K   Key type (must be equality comparable and hashable).
/// @tparam V   Value type.
/// @tparam N   Table capacity — must be a power of two.
template <typename K, typename V, std::size_t N>
class dense_hashmap {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");

    enum class slot_state : std::uint8_t {
        empty    = 0,
        occupied = 1,
        deleted  = 2,
    };

    struct slot {
        slot_state state{slot_state::empty};
        K          key{};
        V          value{};
    };

public:
    using key_type = K;
    using mapped_type = V;

    dense_hashmap() = default;

    /// Insert or update. Returns true if a new key was inserted.
    bool insert(const K& key, const V& value) {
        std::unique_lock lock(mtx_);
        if (count_ == N) return false;

        std::size_t idx = hash_(key) & mask_;
        std::size_t first_deleted = N; // sentinel

        for (std::size_t i = 0; i < N; ++i) {
            auto& s = slots_[idx];
            if (s.state == slot_state::empty) {
                std::size_t target = (first_deleted < N) ? first_deleted : idx;
                slots_[target].state = slot_state::occupied;
                slots_[target].key   = key;
                slots_[target].value = value;
                ++count_;
                return true;
            }
            if (s.state == slot_state::deleted && first_deleted == N) {
                first_deleted = idx;
            }
            if (s.state == slot_state::occupied && s.key == key) {
                s.value = value;
                return false; // update, not insertion
            }
            idx = (idx + 1) & mask_;
        }

        // Table should not be full here (count_ < N), but handle edge case.
        if (first_deleted < N) {
            slots_[first_deleted].state = slot_state::occupied;
            slots_[first_deleted].key   = key;
            slots_[first_deleted].value = value;
            ++count_;
            return true;
        }
        return false;
    }

    /// Erase a key. Returns true if found and erased.
    bool erase(const K& key) {
        std::unique_lock lock(mtx_);
        std::size_t idx = hash_(key) & mask_;

        for (std::size_t i = 0; i < N; ++i) {
            auto& s = slots_[idx];
            if (s.state == slot_state::empty) return false;
            if (s.state == slot_state::occupied && s.key == key) {
                s.state = slot_state::deleted;
                --count_;
                return true;
            }
            idx = (idx + 1) & mask_;
        }
        return false;
    }

    /// Find a key. Returns std::nullopt if not found.
    std::optional<V> find(const K& key) const {
        std::shared_lock lock(mtx_);
        std::size_t idx = hash_(key) & mask_;

        for (std::size_t i = 0; i < N; ++i) {
            auto& s = slots_[idx];
            if (s.state == slot_state::empty) return std::nullopt;
            if (s.state == slot_state::occupied && s.key == key) {
                return s.value;
            }
            idx = (idx + 1) & mask_;
        }
        return std::nullopt;
    }

    /// Check if a key exists.
    bool contains(const K& key) const {
        return find(key).has_value();
    }

    std::size_t size() const {
        std::shared_lock lock(mtx_);
        return count_;
    }

    bool empty() const {
        std::shared_lock lock(mtx_);
        return count_ == 0;
    }

    static constexpr std::size_t capacity() noexcept { return N; }

private:
    static constexpr std::size_t mask_ = N - 1;

    std::array<slot, N>         slots_{};
    std::size_t                 count_{0};
    std::hash<K>                hash_;
    mutable std::shared_mutex   mtx_;
};

} // namespace thetis
