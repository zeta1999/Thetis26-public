/// @file test_pool_allocator.cpp
/// @brief Unit tests for the lock-free pool allocator.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include <thetis/pool_allocator.hpp>

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

// ── Basic alloc/free ─────────────────────────────────────────────────────────

TEST_CASE("pool_allocator: basic alloc and free") {
    thetis::pool_allocator<int, 4> pool;
    CHECK(pool.capacity() == 4);
    CHECK(pool.allocated() == 0);
    CHECK(pool.available() == 4);

    int* p1 = pool.alloc();
    REQUIRE(p1 != nullptr);
    CHECK(pool.allocated() == 1);
    CHECK(pool.available() == 3);

    *p1 = 42;
    CHECK(*p1 == 42);

    pool.free(p1);
    CHECK(pool.allocated() == 0);
    CHECK(pool.available() == 4);
}

// ── Exhaust pool ─────────────────────────────────────────────────────────────

TEST_CASE("pool_allocator: exhaust returns nullptr") {
    thetis::pool_allocator<int, 3> pool;

    int* p1 = pool.alloc();
    int* p2 = pool.alloc();
    int* p3 = pool.alloc();
    REQUIRE(p1 != nullptr);
    REQUIRE(p2 != nullptr);
    REQUIRE(p3 != nullptr);
    CHECK(pool.allocated() == 3);

    // Pool exhausted
    int* p4 = pool.alloc();
    CHECK(p4 == nullptr);

    // Free one, can alloc again
    pool.free(p2);
    int* p5 = pool.alloc();
    CHECK(p5 != nullptr);
    CHECK(pool.allocated() == 3);

    pool.free(p1);
    pool.free(p3);
    pool.free(p5);
}

// ── All pointers are unique ──────────────────────────────────────────────────

TEST_CASE("pool_allocator: unique pointers") {
    thetis::pool_allocator<int, 100> pool;
    std::vector<int*> ptrs;
    for (int i = 0; i < 100; ++i) {
        int* p = pool.alloc();
        REQUIRE(p != nullptr);
        ptrs.push_back(p);
    }

    // All unique
    std::sort(ptrs.begin(), ptrs.end());
    for (std::size_t i = 1; i < ptrs.size(); ++i)
        CHECK(ptrs[i] != ptrs[i - 1]);

    for (auto* p : ptrs) pool.free(p);
}

// ── Construct/destroy ────────────────────────────────────────────────────────

struct Widget {
    int x;
    float y;
    Widget(int x_, float y_) : x(x_), y(y_) {}
};

TEST_CASE("pool_allocator: construct and destroy") {
    thetis::pool_allocator<Widget, 4> pool;

    Widget* w = pool.construct(42, 3.14f);
    REQUIRE(w != nullptr);
    CHECK(w->x == 42);
    CHECK(w->y == doctest::Approx(3.14f));
    CHECK(pool.allocated() == 1);

    pool.destroy(w);
    CHECK(pool.allocated() == 0);
}

// ── Owns check ───────────────────────────────────────────────────────────────

TEST_CASE("pool_allocator: owns") {
    thetis::pool_allocator<int, 4> pool;
    int* p = pool.alloc();
    REQUIRE(p != nullptr);
    CHECK(pool.owns(p));

    int stack_var = 0;
    CHECK_FALSE(pool.owns(&stack_var));

    pool.free(p);
}

// ── Reuse after free ─────────────────────────────────────────────────────────

TEST_CASE("pool_allocator: freed blocks are reused") {
    thetis::pool_allocator<int, 2> pool;

    int* p1 = pool.alloc();
    int* p2 = pool.alloc();
    pool.free(p1);
    pool.free(p2);

    // Allocate again — should get the same blocks (LIFO order)
    int* p3 = pool.alloc();
    int* p4 = pool.alloc();
    CHECK(p3 != nullptr);
    CHECK(p4 != nullptr);
    // One of p3/p4 should be p1 or p2
    CHECK((p3 == p1 || p3 == p2));
    CHECK((p4 == p1 || p4 == p2));

    pool.free(p3);
    pool.free(p4);
}

// ── Multi-threaded stress ────────────────────────────────────────────────────

TEST_CASE("pool_allocator: multi-threaded alloc/free") {
    constexpr int kPoolSize = 256;
    constexpr int kThreads = 4;
    constexpr int kOpsPerThread = 10000;

    thetis::pool_allocator<int, kPoolSize> pool;
    std::atomic<int> total_allocs{0};
    std::atomic<int> total_fails{0};

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            std::vector<int*> local;
            local.reserve(32);
            for (int i = 0; i < kOpsPerThread; ++i) {
                if (local.size() < 32) {
                    int* p = pool.alloc();
                    if (p) {
                        *p = i;
                        local.push_back(p);
                        total_allocs.fetch_add(1, std::memory_order_relaxed);
                    } else {
                        total_fails.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                // Free half periodically
                if (local.size() >= 16) {
                    for (std::size_t j = 0; j < 8; ++j) {
                        pool.free(local.back());
                        local.pop_back();
                    }
                }
            }
            // Free remaining
            for (auto* p : local) pool.free(p);
        });
    }

    for (auto& t : threads) t.join();

    CHECK(pool.allocated() == 0);
    CHECK(pool.available() == kPoolSize);
    // Should have done many allocs
    CHECK(total_allocs.load() > 0);
}

// ── Alignment ────────────────────────────────────────────────────────────────

struct alignas(64) CacheAligned {
    int data[16];
};

TEST_CASE("pool_allocator: alignment respected") {
    thetis::pool_allocator<CacheAligned, 4> pool;
    CacheAligned* p = pool.alloc();
    REQUIRE(p != nullptr);
    CHECK(reinterpret_cast<std::uintptr_t>(p) % 64 == 0);
    pool.free(p);
}

// ── Capacity 1 ───────────────────────────────────────────────────────────────

TEST_CASE("pool_allocator: capacity 1") {
    thetis::pool_allocator<int, 1> pool;
    int* p = pool.alloc();
    REQUIRE(p != nullptr);
    CHECK(pool.alloc() == nullptr);  // exhausted
    pool.free(p);
    p = pool.alloc();
    CHECK(p != nullptr);
    pool.free(p);
}
