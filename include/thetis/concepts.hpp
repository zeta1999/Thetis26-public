#pragma once

/// @file concepts.hpp
/// @brief C++20 concept constraints for Thetis26 data structures.
///
/// These concepts define the common interfaces that all variants of each
/// data structure family must satisfy.  They enable:
/// - Compile-time interface checking for new implementations
/// - Generic algorithms that work with any ring buffer / hashmap / etc.
/// - Better error messages when template parameters don't match
///
/// Usage:
///   template <thetis::RingBuffer RB>
///   void benchmark(RB& rb, int ops);
///
///   // Compiles: ring_buffer_lf<int, 1024>
///   // Fails:    std::vector<int>

#include <concepts>
#include <cstddef>
#include <optional>
#include <type_traits>
#include <utility>

namespace thetis {

// ── Ring Buffer ──────────────────────────────────────────────────────────────
// All ring buffers (lock-based, LF, WF, SPSC, hybrid, LRQ) share this interface.

template <typename RB>
concept RingBuffer = requires(RB& rb, const typename RB::value_type& cval,
                               typename RB::value_type&& rval) {
    typename RB::value_type;
    { rb.try_push(cval) } -> std::convertible_to<bool>;
    { rb.try_push(std::move(rval)) } -> std::convertible_to<bool>;
    { rb.try_pop() } -> std::convertible_to<std::optional<typename RB::value_type>>;
};

// ── Hashmap ──────────────────────────────────────────────────────────────────
// All dense hashmaps (lock-based, LF, WF, v4-v6) share this interface.

template <typename HM>
concept Hashmap = requires(HM& hm,
                            const typename HM::key_type& key,
                            const typename HM::mapped_type& val) {
    typename HM::key_type;
    typename HM::mapped_type;
    { hm.insert(key, val) } -> std::convertible_to<bool>;
    { hm.find(key) } -> std::convertible_to<std::optional<typename HM::mapped_type>>;
    { hm.erase(key) } -> std::convertible_to<bool>;
};

// ── Ordered Dictionary ──────────────────────────────────────────────────────
// All ordered dicts (skip lists) share this interface.
// Key must be totally ordered for skip list traversal.

template <typename OD>
concept OrderedDict = requires(OD& od,
                                const typename OD::key_type& key,
                                const typename OD::mapped_type& val) {
    typename OD::key_type;
    typename OD::mapped_type;
    requires std::totally_ordered<typename OD::key_type>;
    { od.insert(key, val) } -> std::convertible_to<bool>;
    { od.find(key) } -> std::convertible_to<std::optional<typename OD::mapped_type>>;
    { od.erase(key) } -> std::convertible_to<bool>;
};

// ── Stack ────────────────────────────────────────────────────────────────────
// All stacks (lock-based, Treiber LF, elimination WF).

template <typename S>
concept Stack = requires(S& s, const typename S::value_type& val) {
    typename S::value_type;
    { s.push(val) };
    { s.pop() } -> std::convertible_to<std::optional<typename S::value_type>>;
};

// ── Priority Queue ──────────────────────────────────────────────────────────
// All priority queues (heap lock-based, skip-list LF/WF).

template <typename PQ>
concept PriorityQueue = requires(PQ& pq,
                                  const typename PQ::key_type& key,
                                  const typename PQ::mapped_type& val) {
    typename PQ::key_type;
    typename PQ::mapped_type;
    requires std::totally_ordered<typename PQ::key_type>;
    { pq.insert(key, val) };
    { pq.delete_min() } ->
        std::convertible_to<std::optional<std::pair<typename PQ::key_type,
                                                      typename PQ::mapped_type>>>;
};

// ── Element constraints ─────────────────────────────────────────────────────
// Common constraints for element types used in lock-free data structures.

/// Types that can be stored in CAS-based lock-free containers.
/// Must be trivially copyable and fit in an atomic word.
template <typename T>
concept AtomicElement = std::is_trivially_copyable_v<T> &&
                        (sizeof(T) <= sizeof(std::size_t));

/// Types suitable for lock-free ring buffers (can be move-constructed).
template <typename T>
concept QueueElement = std::is_nothrow_move_constructible_v<T> &&
                       std::is_nothrow_move_assignable_v<T>;

} // namespace thetis
