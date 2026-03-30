#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/stack_lf.hpp>

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

using namespace thetis;

// =============================================================================
// Single-thread correctness
// =============================================================================

TEST_CASE("stack_lf: push and pop LIFO order") {
    stack_lf<int> s;
    s.push(1);
    s.push(2);
    s.push(3);

    CHECK(s.pop() == 3);
    CHECK(s.pop() == 2);
    CHECK(s.pop() == 1);
}

TEST_CASE("stack_lf: pop from empty returns nullopt") {
    stack_lf<int> s;
    CHECK(s.pop() == std::nullopt);

    s.push(42);
    CHECK(s.pop() == 42);
    CHECK(s.pop() == std::nullopt);
}

TEST_CASE("stack_lf: empty") {
    stack_lf<int> s;
    CHECK(s.empty());

    s.push(10);
    CHECK_FALSE(s.empty());

    s.pop();
    CHECK(s.empty());
}

TEST_CASE("stack_lf: 1000 elements LIFO") {
    stack_lf<int> s;
    constexpr int N = 1000;

    for (int i = 0; i < N; ++i)
        s.push(i);

    for (int i = N - 1; i >= 0; --i)
        CHECK(s.pop() == i);

    CHECK(s.empty());
}

// =============================================================================
// Concurrent correctness (step 2.3 tests included here)
// =============================================================================

TEST_CASE("stack_lf concurrent: SPSC 10K push then pop") {
    stack_lf<int> s;
    constexpr int N = 10000;

    // Producer pushes N items.
    std::thread producer([&] {
        for (int i = 0; i < N; ++i)
            s.push(i);
    });
    producer.join();

    // Consumer pops N items.
    std::vector<int> got;
    got.reserve(N);
    std::thread consumer([&] {
        for (int i = 0; i < N; ++i) {
            auto v = s.pop();
            REQUIRE(v.has_value());
            got.push_back(*v);
        }
    });
    consumer.join();

    CHECK(s.empty());
    // All N elements recovered (LIFO order).
    std::sort(got.begin(), got.end());
    for (int i = 0; i < N; ++i)
        CHECK(got[i] == i);
}

TEST_CASE("stack_lf concurrent: MPMC 4T push then pop — no lost elements") {
    stack_lf<int> s;
    constexpr int kPerThread = 10000;
    constexpr int kThreads = 4;

    // Phase 1: all threads push.
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t)
            threads.emplace_back([&, t] {
                for (int i = 0; i < kPerThread; ++i)
                    s.push(t * kPerThread + i);
            });
        for (auto& th : threads)
            th.join();
    }

    // Phase 2: all threads pop.
    std::vector<std::vector<int>> results(kThreads);
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t)
            threads.emplace_back([&, t] {
                results[t].reserve(kPerThread);
                for (int i = 0; i < kPerThread; ++i) {
                    auto v = s.pop();
                    REQUIRE(v.has_value());
                    results[t].push_back(*v);
                }
            });
        for (auto& th : threads)
            th.join();
    }

    CHECK(s.empty());

    // Merge and verify all elements present.
    std::vector<int> all;
    all.reserve(kThreads * kPerThread);
    for (auto& r : results)
        all.insert(all.end(), r.begin(), r.end());
    std::sort(all.begin(), all.end());
    CHECK(all.size() == kThreads * kPerThread);
    for (int i = 0; i < kThreads * kPerThread; ++i)
        CHECK(all[i] == i);
}

TEST_CASE("stack_lf concurrent: 8T stress 50% push 50% pop") {
    stack_lf<int> s;
    constexpr int kOps = 100000;
    constexpr int kThreads = 8;

    std::atomic<int> push_count{0};
    std::atomic<int> pop_count{0};

    auto worker = [&](int tid) {
        for (int i = 0; i < kOps; ++i) {
            if (i % 2 == 0) {
                s.push(tid * kOps + i);
                push_count.fetch_add(1, std::memory_order_relaxed);
            } else {
                if (s.pop().has_value())
                    pop_count.fetch_add(1, std::memory_order_relaxed);
            }
        }
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back(worker, t);
    for (auto& th : threads)
        th.join();

    // Drain remaining.
    int remaining = 0;
    while (s.pop().has_value())
        ++remaining;

    int total_pushed = push_count.load();
    int total_popped = pop_count.load() + remaining;
    CHECK(total_pushed == total_popped);

    MESSAGE("  [stack_lf 8T stress] pushed=" << total_pushed
            << " popped=" << pop_count.load()
            << " remaining=" << remaining);
}
