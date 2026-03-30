/// @file concepts_demo.cpp
/// @brief C++20 concepts in action: generic algorithms over Thetis data structures.
///
/// Demonstrates how Thetis concepts (RingBuffer, Hashmap, OrderedDict, Stack,
/// PriorityQueue) enable writing generic algorithms that work across all
/// variants — lock-based, lock-free, and wait-free — with zero runtime
/// dispatch overhead.
///
/// Build:
///   cmake --build build --target concepts_demo
///   ./build/examples/concepts_demo
///
/// The key insight: concepts replace virtual dispatch with compile-time
/// polymorphism. A `void benchmark(RingBuffer auto& rb)` function compiles
/// to direct calls for each concrete type — no vtable, no indirection.

#include <thetis/concepts.hpp>

// Ring buffer variants
#include <thetis/ring_buffer.hpp>
#include <thetis/ring_buffer_lf.hpp>
#include <thetis/ring_buffer_wf.hpp>
#include <thetis/ring_buffer_spsc.hpp>

// Hashmap variants
#include <thetis/dense_hashmap.hpp>
#include <thetis/dense_hashmap_v6.hpp>
#include <thetis/dense_hashmap_wf_v6.hpp>

// Ordered dict variants
#include <thetis/ordered_dict.hpp>
#include <thetis/ordered_dict_lf.hpp>
#include <thetis/ordered_dict_wf.hpp>

// Stacks
#include <thetis/stack.hpp>
#include <thetis/stack_lf.hpp>
#include <thetis/stack_wf.hpp>

#include <chrono>
#include <cstdio>

// ── Generic algorithms using concepts ───────────────────────────────────────

/// Push N items, then pop them all. Works with any RingBuffer.
template <thetis::RingBuffer RB>
int ring_buffer_round_trip(RB& rb, int n) {
    int popped = 0;
    for (int i = 0; i < n; ++i)
        rb.try_push(i);
    for (int i = 0; i < n; ++i)
        if (rb.try_pop().has_value()) ++popped;
    return popped;
}

/// Insert N key-value pairs, find them all, erase them all. Works with any Hashmap.
template <thetis::Hashmap HM>
int hashmap_round_trip(HM& hm, int n) {
    int found = 0;
    for (int i = 0; i < n; ++i)
        hm.insert(i, i * 100);
    for (int i = 0; i < n; ++i)
        if (hm.find(i).has_value()) ++found;
    for (int i = 0; i < n; ++i)
        hm.erase(i);
    return found;
}

/// Insert N items in order, verify sorted traversal via find. Works with any OrderedDict.
template <thetis::OrderedDict OD>
int ordered_dict_round_trip(OD& od, int n) {
    int found = 0;
    for (int i = 0; i < n; ++i)
        od.insert(i, i * 10);
    for (int i = 0; i < n; ++i)
        if (od.find(i).has_value()) ++found;
    for (int i = 0; i < n; ++i)
        od.erase(i);
    return found;
}

/// Push N items, pop them all. Works with any Stack.
template <thetis::Stack S>
int stack_round_trip(S& s, int n) {
    int popped = 0;
    for (int i = 0; i < n; ++i)
        s.push(i);
    for (int i = 0; i < n; ++i)
        if (s.pop().has_value()) ++popped;
    return popped;
}

/// Time a callable, return elapsed microseconds.
template <typename F>
double time_us(F&& f) {
    auto t0 = std::chrono::steady_clock::now();
    f();
    auto t1 = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::micro>(t1 - t0).count();
}

// ── Benchmark runner ────────────────────────────────────────────────────────

template <thetis::RingBuffer RB>
void bench_ring(const char* name, int ops) {
    RB rb;
    int result = 0;
    auto us = time_us([&] { result = ring_buffer_round_trip(rb, ops); });
    printf("  %-28s %6d ops  %8.0f us  (%d recovered)\n", name, ops, us, result);
}

template <thetis::Hashmap HM>
void bench_hashmap(const char* name, HM& hm, int ops) {
    int result = 0;
    auto us = time_us([&] { result = hashmap_round_trip(hm, ops); });
    printf("  %-28s %6d ops  %8.0f us  (%d found)\n", name, ops, us, result);
}

template <thetis::OrderedDict OD>
void bench_ordered_dict(const char* name, int ops) {
    OD od;
    int result = 0;
    auto us = time_us([&] { result = ordered_dict_round_trip(od, ops); });
    printf("  %-28s %6d ops  %8.0f us  (%d found)\n", name, ops, us, result);
}

template <thetis::Stack S>
void bench_stack(const char* name, int ops) {
    S s;
    int result = 0;
    auto us = time_us([&] { result = stack_round_trip(s, ops); });
    printf("  %-28s %6d ops  %8.0f us  (%d popped)\n", name, ops, us, result);
}

int main() {
    constexpr int N = 1000;

    printf("=== Thetis26 C++20 Concepts Demo ===\n\n");
    printf("Generic algorithms over lock-based / lock-free / wait-free variants.\n");
    printf("Same algorithm, different guarantees — zero-cost abstraction via concepts.\n\n");

    printf("Ring Buffers (push %d, pop %d):\n", N, N);
    bench_ring<thetis::ring_buffer<int, 1024>>("lock-based", N);
    bench_ring<thetis::ring_buffer_lf<int, 1024>>("lock-free", N);
    bench_ring<thetis::ring_buffer_wf<int, 1024>>("wait-free", N);
    bench_ring<thetis::ring_buffer_spsc<int, 1024>>("SPSC", N);

    printf("\nHashmaps (insert %d, find %d, erase %d):\n", N, N, N);
    {
        thetis::dense_hashmap<int, int, 2048> hm1;
        bench_hashmap("lock-based", hm1, N);
    }
    {
        thetis::dense_hashmap_v6<int, int> hm2(2048);
        bench_hashmap("lock-free (v6)", hm2, N);
    }
    {
        thetis::dense_hashmap_wf_v6<int, int> hm3(2048);
        bench_hashmap("wait-free (v6)", hm3, N);
    }

    printf("\nOrdered Dicts (insert %d, find %d, erase %d):\n", N, N, N);
    bench_ordered_dict<thetis::ordered_dict<int, int>>("lock-based", N);
    bench_ordered_dict<thetis::ordered_dict_lf<int, int>>("lock-free", N);
    bench_ordered_dict<thetis::ordered_dict_wf<int, int>>("wait-free", N);

    printf("\nStacks (push %d, pop %d):\n", N, N);
    bench_stack<thetis::stack<int>>("lock-based", N);
    bench_stack<thetis::stack_lf<int>>("lock-free (Treiber)", N);
    bench_stack<thetis::stack_wf<int>>("wait-free (elim.)", N);

    printf("\n=== Done ===\n");
    return 0;
}
