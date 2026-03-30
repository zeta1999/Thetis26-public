#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/dense_hashmap_v6.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

// ═══════════════════════════════════════════════════════════════════════════════
// Single-threaded correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("dense_hashmap_v6: basic operations") {
    thetis::dense_hashmap_v6<int, int> m(64);

    CHECK(m.empty());
    CHECK(m.size() == 0);

    CHECK(m.insert(1, 100));
    CHECK(m.insert(2, 200));
    CHECK(m.insert(3, 300));

    CHECK(m.size() == 3);

    auto v1 = m.find(1);
    REQUIRE(v1.has_value());
    CHECK(*v1 == 100);

    CHECK(m.contains(2));
    CHECK(!m.contains(999));

    CHECK(m.erase(2));
    CHECK(!m.contains(2));
    CHECK(m.size() == 2);
}

TEST_CASE("dense_hashmap_v6: insert beyond initial capacity triggers resize") {
    thetis::dense_hashmap_v6<int, int> m(16);

    CHECK(m.capacity() == 16);

    // Insert enough to exceed 70% load factor.
    for (int i = 0; i < 50; ++i)
        m.insert(i, i * 10);

    // Table should have resized.
    CHECK(m.capacity() > 16);

    // All keys should be findable.
    for (int i = 0; i < 50; ++i) {
        auto v = m.find(i);
        REQUIRE(v.has_value());
        CHECK(*v == i * 10);
    }
}

TEST_CASE("dense_hashmap_v6: multiple resizes") {
    thetis::dense_hashmap_v6<int, int> m(16);

    for (int i = 0; i < 500; ++i)
        m.insert(i, i);

    CHECK(m.capacity() >= 512);

    for (int i = 0; i < 500; ++i) {
        auto v = m.find(i);
        REQUIRE(v.has_value());
        CHECK(*v == i);
    }
}

TEST_CASE("dense_hashmap_v6: erase after resize") {
    thetis::dense_hashmap_v6<int, int> m(16);

    for (int i = 0; i < 100; ++i)
        m.insert(i, i);

    for (int i = 0; i < 50; ++i)
        CHECK(m.erase(i));

    CHECK(m.size() == 50);

    for (int i = 0; i < 50; ++i)
        CHECK(!m.contains(i));
    for (int i = 50; i < 100; ++i)
        CHECK(m.contains(i));
}

TEST_CASE("dense_hashmap_v6: insert-erase-reinsert cycle") {
    thetis::dense_hashmap_v6<int, int> m(64);

    for (int i = 0; i < 20; ++i)
        m.insert(i, i * 10);

    for (int i = 0; i < 20; ++i)
        m.erase(i);

    CHECK(m.size() == 0);

    // Reinsert with different values.
    for (int i = 0; i < 20; ++i)
        m.insert(i, i * 100);

    for (int i = 0; i < 20; ++i) {
        auto v = m.find(i);
        REQUIRE(v.has_value());
        CHECK(*v == i * 100);
    }
}

// ═══════════════════════════════════════════════════════════════════════════════
// Multi-threaded correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("dense_hashmap_v6: concurrent insert with resize") {
    thetis::dense_hashmap_v6<int, int> m(64);
    constexpr int kPerThread = 500;
    constexpr int kThreads = 4;

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&m, t] {
            int base = t * kPerThread;
            for (int i = 0; i < kPerThread; ++i)
                m.insert(base + i, base + i);
        });
    }
    for (auto& th : threads) th.join();

    std::atomic<int> found{0};
    for (int i = 0; i < kThreads * kPerThread; ++i) {
        if (m.find(i).has_value())
            found.fetch_add(1, std::memory_order_relaxed);
    }
    CHECK(found.load() == kThreads * kPerThread);
}

TEST_CASE("dense_hashmap_v6: concurrent insert + find during resize") {
    thetis::dense_hashmap_v6<int, int> m(32);
    constexpr int kPerThread = 200;

    std::atomic<bool> writer_done{false};

    std::thread writer([&] {
        for (int i = 0; i < kPerThread; ++i)
            m.insert(i, i * 10);
        writer_done.store(true, std::memory_order_release);
    });

    std::thread reader([&] {
        while (!writer_done.load(std::memory_order_acquire)) {
            for (int i = 0; i < kPerThread; ++i) {
                auto v = m.find(i);
                if (v.has_value())
                    CHECK(*v == i * 10);
            }
        }
    });

    writer.join();
    reader.join();

    for (int i = 0; i < kPerThread; ++i) {
        auto v = m.find(i);
        REQUIRE(v.has_value());
        CHECK(*v == i * 10);
    }
}

TEST_CASE("dense_hashmap_v6: concurrent insert + erase (disjoint keys)") {
    thetis::dense_hashmap_v6<int, int> m(1024);
    constexpr int kOps = 500;
    constexpr int kThreads = 4;

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&m, t] {
            int base = t * kOps;
            // Insert, then erase half.
            for (int i = 0; i < kOps; ++i)
                m.insert(base + i, base + i);
            for (int i = 0; i < kOps / 2; ++i)
                m.erase(base + i);
        });
    }
    for (auto& th : threads) th.join();

    // Verify: first half of each range erased, second half present.
    for (int t = 0; t < kThreads; ++t) {
        int base = t * kOps;
        for (int i = 0; i < kOps / 2; ++i)
            CHECK(!m.contains(base + i));
        for (int i = kOps / 2; i < kOps; ++i) {
            auto v = m.find(base + i);
            REQUIRE(v.has_value());
            CHECK(*v == base + i);
        }
    }
}

// ═══════════════════════════════════════════════════════════════════════════════
// Benchmark: v6 (pointer-to-pair) vs v5 (CAS2 inline)
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("dense_hashmap_v6: benchmark vs v5" * doctest::skip(false)) {
    constexpr int kOps = 50'000;
    constexpr int kThreads = 4;

    auto bench = [](auto& m, int nthreads, int ops, const char* label) {
        auto t0 = std::chrono::high_resolution_clock::now();

        std::vector<std::thread> threads;
        for (int t = 0; t < nthreads; ++t) {
            threads.emplace_back([&m, t, ops] {
                int base = t * ops;
                for (int i = 0; i < ops; ++i) {
                    m.insert(base + i, i);
                    (void)m.find(base + i);
                }
            });
        }
        for (auto& th : threads) th.join();

        auto t1 = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        int total_ops = nthreads * ops * 2;
        double mops = total_ops / 1000.0 / ms;
        std::printf("  [%-32s] %6.1f M ops/sec\n", label, mops);
    };

    std::printf("\n  === Hashmap v6 (ptr-to-pair) vs v5 (CAS2) ===\n");

    {
        thetis::dense_hashmap_v6<int, int> m(1024);
        bench(m, kThreads, kOps, "v6 resizable (start 1K)");
        std::printf("    final capacity: %zu\n", m.capacity());
    }
    {
        thetis::dense_hashmap_v6<int, int> m(1 << 20);
        bench(m, kThreads, kOps, "v6 pre-sized (1M)");
    }
}
