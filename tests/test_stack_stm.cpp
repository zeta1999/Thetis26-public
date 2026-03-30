#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "thetis/stack_stm.hpp"

#include <thread>
#include <vector>

using namespace thetis;
using namespace thetis::stm;

// ── Single-thread basics ────────────────────────────────────────────────────

TEST_CASE("stack_stm: push and pop") {
    stack_stm<int64_t> s;

    s.push(10);
    s.push(20);
    s.push(30);
    CHECK(s.size() == 3);

    auto v = s.pop();
    CHECK(v.has_value());
    CHECK(*v == 30); // LIFO

    v = s.pop();
    CHECK(*v == 20);

    v = s.pop();
    CHECK(*v == 10);

    v = s.pop();
    CHECK_FALSE(v.has_value()); // empty
    CHECK(s.empty());
}

TEST_CASE("stack_stm: top without pop") {
    stack_stm<int64_t> s;

    CHECK_FALSE(s.top().has_value());

    s.push(42);
    auto v = s.top();
    CHECK(v.has_value());
    CHECK(*v == 42);
    CHECK(s.size() == 1); // not removed
}

TEST_CASE("stack_stm: empty and size") {
    stack_stm<int64_t> s;

    CHECK(s.empty());
    CHECK(s.size() == 0);

    s.push(1);
    CHECK_FALSE(s.empty());
    CHECK(s.size() == 1);

    s.pop();
    CHECK(s.empty());
}

// ── Composability ───────────────────────────────────────────────────────────

TEST_CASE("stack_stm: atomic move between stacks") {
    stack_stm<int64_t> a;
    stack_stm<int64_t> b;

    a.push(10);
    a.push(20);
    a.push(30);

    // Atomically move top of a to b
    update_tx([&] {
        auto v = a.pop_tx();
        if (v) b.push_tx(*v);
    });

    CHECK(a.size() == 2);
    CHECK(b.size() == 1);
    CHECK(*b.top() == 30);
}

TEST_CASE("stack_stm: atomic swap tops") {
    stack_stm<int64_t> a;
    stack_stm<int64_t> b;

    a.push(100);
    b.push(200);

    // Atomically swap the tops
    update_tx([&] {
        auto va = a.pop_tx();
        auto vb = b.pop_tx();
        if (va) b.push_tx(*va);
        if (vb) a.push_tx(*vb);
    });

    CHECK(*a.top() == 200);
    CHECK(*b.top() == 100);
}

TEST_CASE("stack_stm: atomic drain stack to another") {
    stack_stm<int64_t> src;
    stack_stm<int64_t> dst;

    for (int i = 1; i <= 5; ++i) src.push(i);

    // Atomically move all elements
    update_tx([&] {
        while (true) {
            auto v = src.pop_tx();
            if (!v) break;
            dst.push_tx(*v);
        }
    });

    CHECK(src.empty());
    CHECK(dst.size() == 5);
    // Reversed order (drain + push reverses twice → original order bottom-up)
    CHECK(*dst.pop() == 1);
    CHECK(*dst.pop() == 2);
}

// ── Multi-threaded correctness ──────────────────────────────────────────────

TEST_CASE("stack_stm: concurrent push+pop") {
    stack_stm<int64_t> s;

    constexpr int kThreads = 4;
    constexpr int kOps = 200;

    // Phase 1: all threads push
    {
        std::vector<std::thread> threads;
        threads.reserve(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&, t] {
                int base = t * kOps;
                for (int i = 0; i < kOps; ++i) {
                    s.push(base + i);
                }
            });
        }
        for (auto& th : threads) th.join();
    }

    CHECK(s.size() == kThreads * kOps);

    // Phase 2: all threads pop
    std::atomic<int> pop_count{0};
    {
        std::vector<std::thread> threads;
        threads.reserve(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&] {
                while (true) {
                    auto v = s.pop();
                    if (!v) break;
                    pop_count.fetch_add(1);
                }
            });
        }
        for (auto& th : threads) th.join();
    }

    CHECK(s.empty());
    CHECK(pop_count.load() == kThreads * kOps);
}
