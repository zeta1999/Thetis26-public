#pragma once

/// @file detail/hash.hpp
/// @brief Fibonacci hash function for open-addressing hash tables.
///
/// std::hash<int> is the identity function on GCC/Clang/MSVC, producing
/// pathological clustering with sequential keys and linear probing.
/// Fibonacci hashing multiplies by the golden ratio constant then shifts,
/// distributing sequential keys uniformly across the table.
///
/// Cost: 1 multiply + 1 shift (~3-4 ns), negligible for a hashmap
/// operation that takes 20-100 ns total.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>

namespace thetis {

/// Fibonacci hash for integral types. For non-integral types, falls back
/// to std::hash then applies fibonacci mixing.
template <typename K>
struct fibonacci_hash {
    static constexpr uint64_t kGolden = 0x9E3779B97F4A7C15ULL;

    std::size_t operator()(const K& key) const noexcept {
        if constexpr (std::is_integral_v<K>) {
            return static_cast<std::size_t>(
                static_cast<uint64_t>(key) * kGolden);
        } else {
            return static_cast<std::size_t>(
                static_cast<uint64_t>(std::hash<K>{}(key)) * kGolden);
        }
    }
};

} // namespace thetis
