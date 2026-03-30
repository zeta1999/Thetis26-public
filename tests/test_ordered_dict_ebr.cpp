#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ordered_dict_lf_v2.hpp>
#include <thetis/ordered_dict_wf_v3.hpp>
#include <thetis/ordered_dict_lf.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

// ═══════════════════════════════════════════════════════════════════════════════
// LF v2 (with EBR) — Correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ordered_dict_lf_v2: construction") {
    thetis::ordered_dict_lf_v2<int, std::string> d;
    CHECK(d.empty());
    CHECK(d.size() == 0);
}

TEST_CASE("ordered_dict_lf_v2: basic insert and find") {
    thetis::ordered_dict_lf_v2<int, int> d;

    CHECK(d.insert(3, 300));
    CHECK(d.insert(1, 100));
    CHECK(d.insert(2, 200));

    CHECK(d.size() == 3);

    auto v1 = d.find(1);
    REQUIRE(v1.has_value());
    CHECK(*v1 == 100);

    auto v3 = d.find(3);
    REQUIRE(v3.has_value());
    CHECK(*v3 == 300);

    CHECK_FALSE(d.find(42).has_value());
}

TEST_CASE("ordered_dict_lf_v2: update existing key") {
    thetis::ordered_dict_lf_v2<int, int> d;

    CHECK(d.insert(1, 100));
    CHECK_FALSE(d.insert(1, 999));

    auto v = d.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == 999);
    CHECK(d.size() == 1);
}

TEST_CASE("ordered_dict_lf_v2: erase") {
    thetis::ordered_dict_lf_v2<int, int> d;
    d.insert(1, 100);
    d.insert(2, 200);
    d.insert(3, 300);

    CHECK(d.contains(2));
    CHECK(d.erase(2));
    CHECK_FALSE(d.contains(2));
    CHECK_FALSE(d.erase(2));

    CHECK(d.size() == 2);
}

TEST_CASE("ordered_dict_lf_v2: insert after erase") {
    thetis::ordered_dict_lf_v2<int, int> d;

    d.insert(5, 50);
    CHECK(d.erase(5));
    CHECK(d.insert(5, 55));

    auto v = d.find(5);
    REQUIRE(v.has_value());
    CHECK(*v == 55);
}

// ═══════════════════════════════════════════════════════════════════════════════
// LF v2 — Concurrent tests
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ordered_dict_lf_v2: concurrent inserts — disjoint keys") {
    thetis::ordered_dict_lf_v2<int, int> d;
    constexpr int kThreads = 4;
    constexpr int kPerThread = 2000;

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&d, t] {
            int base = t * kPerThread;
            for (int i = 0; i < kPerThread; ++i)
                d.insert(base + i, i);
        });
    }
    for (auto& th : threads) th.join();

    CHECK(d.size() == kThreads * kPerThread);
}

TEST_CASE("ordered_dict_lf_v2: concurrent insert + erase") {
    thetis::ordered_dict_lf_v2<int, int> d;
    constexpr int kItems = 2000;

    for (int i = 0; i < kItems; ++i)
        d.insert(i, i);

    std::thread inserter([&] {
        for (int i = kItems; i < 2 * kItems; ++i)
            d.insert(i, i);
    });

    std::thread eraser([&] {
        for (int i = 0; i < kItems; ++i)
            d.erase(i);
    });

    inserter.join();
    eraser.join();

    for (int i = 0; i < kItems; ++i)
        CHECK_FALSE(d.contains(i));
    for (int i = kItems; i < 2 * kItems; ++i)
        CHECK(d.contains(i));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Memory reclamation verification
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ordered_dict_lf_v2: memory reclamation on erase") {
    // Insert many keys, erase them all, verify no ASAN leak.
    // (ASAN will report leaks if nodes aren't freed by EBR + destructor.)
    thetis::ordered_dict_lf_v2<int, int> d;

    for (int i = 0; i < 5000; ++i)
        d.insert(i, i);

    for (int i = 0; i < 5000; ++i)
        d.erase(i);

    CHECK(d.size() == 0);
}

TEST_CASE("ordered_dict_lf_v2: insert-erase churn reclaims memory") {
    // Repeated insert-erase should not accumulate unbounded memory.
    thetis::ordered_dict_lf_v2<int, int> d;

    for (int round = 0; round < 50; ++round) {
        for (int i = 0; i < 100; ++i)
            d.insert(i, round);
        for (int i = 0; i < 100; ++i)
            d.erase(i);
    }

    CHECK(d.size() == 0);
}

// ═══════════════════════════════════════════════════════════════════════════════
// WF v3 (with EBR) — Correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ordered_dict_wf_v3: basic operations") {
    thetis::ordered_dict_wf_v3<int, int> d;

    CHECK(d.insert(3, 300));
    CHECK(d.insert(1, 100));
    CHECK(d.insert(2, 200));
    CHECK(d.size() == 3);

    CHECK(*d.find(1) == 100);
    CHECK(*d.find(2) == 200);
    CHECK(*d.find(3) == 300);

    CHECK(d.erase(2));
    CHECK_FALSE(d.contains(2));
    CHECK(d.size() == 2);
}

TEST_CASE("ordered_dict_wf_v3: concurrent inserts") {
    thetis::ordered_dict_wf_v3<int, int> d;
    constexpr int kThreads = 4;
    constexpr int kPerThread = 2000;

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&d, t] {
            int base = t * kPerThread;
            for (int i = 0; i < kPerThread; ++i)
                d.insert(base + i, i);
        });
    }
    for (auto& th : threads) th.join();

    CHECK(d.size() == kThreads * kPerThread);
}

TEST_CASE("ordered_dict_wf_v3: concurrent insert + erase") {
    thetis::ordered_dict_wf_v3<int, int> d;
    constexpr int kItems = 2000;

    for (int i = 0; i < kItems; ++i)
        d.insert(i, i);

    std::thread inserter([&] {
        for (int i = kItems; i < 2 * kItems; ++i)
            d.insert(i, i);
    });

    std::thread eraser([&] {
        for (int i = 0; i < kItems; ++i)
            d.erase(i);
    });

    inserter.join();
    eraser.join();

    for (int i = 0; i < kItems; ++i)
        CHECK_FALSE(d.contains(i));
    for (int i = kItems; i < 2 * kItems; ++i)
        CHECK(d.contains(i));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Benchmarks — compare v1 (no reclamation) vs v2 (EBR)
// ═══════════════════════════════════════════════════════════════════════════════

template <typename Dict>
double bench(Dict& dict, int nthreads, int ops_per_thread, const char* label) {
    auto start = std::chrono::steady_clock::now();

    if (nthreads == 1) {
        for (int i = 0; i < ops_per_thread; ++i) {
            dict.insert(i, i);
            dict.find(i);
        }
    } else {
        std::vector<std::thread> threads;
        for (int t = 0; t < nthreads; ++t) {
            threads.emplace_back([&dict, t, ops_per_thread] {
                int base = t * ops_per_thread;
                for (int i = 0; i < ops_per_thread; ++i) {
                    dict.insert(base + i, i);
                    dict.find(base + i);
                }
            });
        }
        for (auto& th : threads) th.join();
    }

    auto end = std::chrono::steady_clock::now();
    double secs = std::chrono::duration<double>(end - start).count();
    double total_ops = nthreads * ops_per_thread * 2.0;
    double mops = total_ops / secs / 1e6;
    std::printf("  [%-28s %dT] %6.1f M ops/sec\n", label, nthreads, mops);
    return mops;
}

TEST_CASE("ordered_dict_ebr: EBR overhead benchmark" * doctest::skip(false)) {
    constexpr int kOps = 50'000;

    std::printf("\n  === Ordered Dict EBR Overhead (50K ops/thread) ===\n");

    for (int nt : {1, 4}) {
        thetis::ordered_dict_lf<int, int>    lf_v1;
        thetis::ordered_dict_lf_v2<int, int> lf_v2;
        thetis::ordered_dict_wf_v3<int, int> wf_v3;

        double m1 = bench(lf_v1, nt, kOps, "LF v1 (no reclamation)");
        double m2 = bench(lf_v2, nt, kOps, "LF v2 (EBR)");
        double m3 = bench(wf_v3, nt, kOps, "WF v3 (EBR + lazy help)");

        double ebr_overhead = 100.0 * (1.0 - m2 / m1);
        std::printf("  → EBR overhead at %dT: %.1f%%\n\n", nt, ebr_overhead);
        (void)m3;
    }
}
