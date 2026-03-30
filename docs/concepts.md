# C++20 Concepts for Thetis26 Data Structures

**Header:** `include/thetis/concepts.hpp`

## Why Concepts?

Thetis26 has 32+ data structure variants across 5 families (ring buffers, hashmaps,
ordered dicts, stacks, priority queues). Each family has lock-based, lock-free, and
wait-free implementations with identical public APIs but different concurrency
guarantees.

C++20 concepts solve three problems:

1. **Generic algorithms** — write a benchmark, fuzz harness, or adapter once, use it
   with any ring buffer variant. Before concepts, this required either duck typing
   (poor error messages) or manual SFINAE (verbose, brittle).

2. **Interface enforcement** — a new `ring_buffer_v5` must satisfy `RingBuffer` at
   compile time. If it's missing `try_pop()`, the error points at the concept
   requirement, not at a template instantiation 40 levels deep.

3. **Documentation as code** — the concept definition IS the interface spec. No need
   to keep a separate document in sync with the code.

## The Five Concepts

### `RingBuffer`

```cpp
template <typename RB>
concept RingBuffer = requires(RB& rb, const typename RB::value_type& cval,
                               typename RB::value_type&& rval) {
    typename RB::value_type;
    { rb.try_push(cval) } -> std::convertible_to<bool>;
    { rb.try_push(std::move(rval)) } -> std::convertible_to<bool>;
    { rb.try_pop() } -> std::convertible_to<std::optional<typename RB::value_type>>;
};
```

Satisfied by all 13 ring buffer variants:
- `ring_buffer<T,N>` (mutex)
- `ring_buffer_spsc<T,N>` (wait-free SPSC)
- `ring_buffer_lf<T,N>`, `_v2`, `_v3` (lock-free MPMC)
- `ring_buffer_wf<T,N>`, `_v2`, `_v3`, `_v4` (wait-free)
- `ring_buffer_v4<T,N>` (hybrid SPSC/MPMC auto-detect)
- `ring_buffer_lrq<T>`, `_v2`, `_wf` (linked ring queue, unbounded)

**Design note:** The interface uses `try_push`/`try_pop` (non-blocking, returns bool/optional)
rather than blocking `push`/`pop`. This is intentional — lock-free structures cannot
block, so the non-blocking API is the common denominator. Callers decide whether to
spin, yield, or backoff on failure.

### `Hashmap`

```cpp
template <typename HM>
concept Hashmap = requires(HM& hm, const typename HM::key_type& key,
                            const typename HM::mapped_type& val) {
    typename HM::key_type;
    typename HM::mapped_type;
    { hm.insert(key, val) } -> std::convertible_to<bool>;
    { hm.find(key) } -> std::convertible_to<std::optional<typename HM::mapped_type>>;
    { hm.erase(key) } -> std::convertible_to<bool>;
};
```

Satisfied by all 10 hashmap variants (v1 through v6, LF and WF).

**Design note:** No `size()` in the concept. Some implementations (v5, v6) only have
an approximate count for resize heuristics — public `size()` scans the table, which
is O(N) and non-linearizable under concurrency.

### `OrderedDict`

```cpp
template <typename OD>
concept OrderedDict = requires(OD& od, const typename OD::key_type& key,
                                const typename OD::mapped_type& val) {
    typename OD::key_type;
    typename OD::mapped_type;
    requires std::totally_ordered<typename OD::key_type>;
    { od.insert(key, val) } -> std::convertible_to<bool>;
    { od.find(key) } -> std::convertible_to<std::optional<typename OD::mapped_type>>;
    { od.erase(key) } -> std::convertible_to<bool>;
};
```

Adds `std::totally_ordered<K>` constraint — skip lists need `<` for traversal.
Satisfied by all 6 ordered dict variants.

### `Stack`

```cpp
template <typename S>
concept Stack = requires(S& s, const typename S::value_type& val) {
    typename S::value_type;
    { s.push(val) };
    { s.pop() } -> std::convertible_to<std::optional<typename S::value_type>>;
};
```

Satisfied by `stack<T>`, `stack_lf<T>`, `stack_wf<T>`.

**Design note:** `push()` returns `void` (not `bool`) because stacks are unbounded —
push always succeeds (or throws on OOM, which is exceptional).

### `PriorityQueue`

```cpp
template <typename PQ>
concept PriorityQueue = requires(PQ& pq, const typename PQ::key_type& key,
                                  const typename PQ::mapped_type& val) {
    typename PQ::key_type;
    typename PQ::mapped_type;
    requires std::totally_ordered<typename PQ::key_type>;
    { pq.insert(key, val) };
    { pq.delete_min() } -> std::convertible_to<
        std::optional<std::pair<typename PQ::key_type, typename PQ::mapped_type>>>;
};
```

Uses `delete_min()` instead of `pop()` because priority queues remove the
minimum element, not LIFO.

## Element Constraints

Two additional concepts constrain element types:

```cpp
template <typename T>
concept AtomicElement = std::is_trivially_copyable_v<T> &&
                        (sizeof(T) <= sizeof(std::size_t));
```

For types stored directly in CAS-based slots (hashmaps v1-v5 encode K,V into
atom_t via bit packing — keys must be trivially copyable and fit in a word).

```cpp
template <typename T>
concept QueueElement = std::is_nothrow_move_constructible_v<T> &&
                       std::is_nothrow_move_assignable_v<T>;
```

For ring buffer elements. Lock-free queues move elements between slots without
holding locks — if move throws, the data structure enters an unrecoverable state.

## Usage Example

```cpp
#include <thetis/concepts.hpp>
#include <thetis/ring_buffer_lf.hpp>
#include <thetis/ring_buffer_wf.hpp>

// Generic benchmark that works with ANY ring buffer variant
template <thetis::RingBuffer RB>
double benchmark_throughput(RB& rb, int ops) {
    // ... push/pop ops, measure time ...
}

// Compile-time error if you pass something that isn't a ring buffer
// std::vector<int> v;
// benchmark_throughput(v, 1000);  // ERROR: constraints not satisfied

// Works with any variant
thetis::ring_buffer_lf<int, 1024> lf;
thetis::ring_buffer_wf<int, 1024> wf;
benchmark_throughput(lf, 10000);
benchmark_throughput(wf, 10000);
```

## Type Aliases

All 32 data structures now expose standard type aliases:

- Ring buffers and stacks: `using value_type = T;`
- Hashmaps, ordered dicts, priority queues: `using key_type = K; using mapped_type = V;`

These are required by the concepts (the `typename RB::value_type` expressions).
