#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ordered_dict.hpp>
#include <thetis/ordered_dict_lf.hpp>
#include <thetis/ordered_dict_wf.hpp>
#include <thetis/ordered_dict_wf_v2.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#if !defined(__has_feature)
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || \
    (__has_feature(address_sanitizer) || __has_feature(thread_sanitizer)) || \
    !defined(NDEBUG)
static constexpr int kSanitizerDiv = 3;
#elif defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
// BSD CI runs under QEMU emulation — ~5-10x slower than native.
static constexpr int kSanitizerDiv = 3;
#else
static constexpr int kSanitizerDiv = 1;
#endif

// ═══════════════════════════════════════════════════════════════════════════════
// Single-threaded correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ordered_dict_wf_v2: construction") {
    thetis::ordered_dict_wf_v2<int, std::string> d;
    CHECK(d.empty());
    CHECK(d.size() == 0);
}

TEST_CASE("ordered_dict_wf_v2: basic insert and find") {
    thetis::ordered_dict_wf_v2<int, int> d;

    CHECK(d.insert(3, 300));
    CHECK(d.insert(1, 100));
    CHECK(d.insert(2, 200));

    CHECK(d.size() == 3);

    auto v1 = d.find(1);
    REQUIRE(v1.has_value());
    CHECK(*v1 == 100);

    auto v2 = d.find(2);
    REQUIRE(v2.has_value());
    CHECK(*v2 == 200);

    auto v3 = d.find(3);
    REQUIRE(v3.has_value());
    CHECK(*v3 == 300);

    CHECK_FALSE(d.find(42).has_value());
}

TEST_CASE("ordered_dict_wf_v2: update existing key") {
    thetis::ordered_dict_wf_v2<int, int> d;

    CHECK(d.insert(1, 100));       // new key
    CHECK_FALSE(d.insert(1, 999)); // update

    auto v = d.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == 999);
    CHECK(d.size() == 1);
}

TEST_CASE("ordered_dict_wf_v2: erase") {
    thetis::ordered_dict_wf_v2<int, int> d;
    d.insert(1, 100);
    d.insert(2, 200);
    d.insert(3, 300);

    CHECK(d.contains(2));
    CHECK(d.erase(2));
    CHECK_FALSE(d.contains(2));
    CHECK_FALSE(d.erase(2)); // double erase

    CHECK(d.size() == 2);
    CHECK(d.contains(1));
    CHECK(d.contains(3));
}

TEST_CASE("ordered_dict_wf_v2: insert after erase") {
    thetis::ordered_dict_wf_v2<int, int> d;

    d.insert(5, 50);
    CHECK(d.erase(5));
    CHECK_FALSE(d.contains(5));

    CHECK(d.insert(5, 55));
    auto v = d.find(5);
    REQUIRE(v.has_value());
    CHECK(*v == 55);
}

TEST_CASE("ordered_dict_wf_v2: contains with strings") {
    thetis::ordered_dict_wf_v2<std::string, int> d;

    d.insert("alpha", 1);
    d.insert("beta", 2);
    d.insert("gamma", 3);

    CHECK(d.contains("alpha"));
    CHECK(d.contains("beta"));
    CHECK(d.contains("gamma"));
    CHECK_FALSE(d.contains("delta"));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Multi-threaded correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ordered_dict_wf_v2: stress — writers and readers") {
    thetis::ordered_dict_wf_v2<int, int> d;
    constexpr int kPerWriter = 5000;

    std::vector<std::thread> threads;

    for (int w = 0; w < 2; ++w) {
        threads.emplace_back([&d, w] {
            int base = w * kPerWriter;
            for (int i = 0; i < kPerWriter; ++i)
                d.insert(base + i, i);
        });
    }

    std::atomic<bool> done{false};
    for (int r = 0; r < 2; ++r) {
        threads.emplace_back([&d, &done] {
            while (!done.load(std::memory_order_relaxed)) {
                for (int i = 0; i < 100; ++i)
                    d.find(i);
            }
        });
    }

    threads[0].join();
    threads[1].join();
    done.store(true, std::memory_order_relaxed);
    threads[2].join();
    threads[3].join();

    CHECK(d.size() == 2 * kPerWriter);
}

TEST_CASE("ordered_dict_wf_v2: concurrent inserts — disjoint keys") {
    thetis::ordered_dict_wf_v2<int, int> d;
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
    for (int i = 0; i < kThreads * kPerThread; ++i)
        CHECK(d.contains(i));
}

TEST_CASE("ordered_dict_wf_v2: concurrent insert + erase") {
    thetis::ordered_dict_wf_v2<int, int> d;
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
// 4-way comparison benchmark (Step 4.6)
// ═══════════════════════════════════════════════════════════════════════════════

template <typename Dict>
double bench_dict(Dict& dict, int nthreads, int ops_per_thread, const char* label) {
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
    std::printf("  [%-24s %dT] %6.1f M ops/sec\n", label, nthreads, mops);
    return mops;
}

TEST_CASE("ordered_dict_wf_v2: 4-way comparison" * doctest::skip(false)) {
    // 5K ops/thread keeps the 4-variant × 3-thread-count sweep within CI
    // timeout under ctest -j8 contention.  For full-scale results, run manually:
    //   build/tests/test_ordered_dict_wf_v2 -tc="*4-way*"
    const int kOps = 5'000 / kSanitizerDiv;

    std::printf("\n  === Ordered Dict 4-way Comparison (5K ops/thread) ===\n");

    for (int nt : {1, 2, 4}) {
        thetis::ordered_dict<int, int>       locked;
        thetis::ordered_dict_lf<int, int>    lf;
        thetis::ordered_dict_wf<int, int>    wf_v1;
        thetis::ordered_dict_wf_v2<int, int> wf_v2;

        bench_dict(locked, nt, kOps, "Lock-based");
        double m_lf = bench_dict(lf,    nt, kOps, "Lock-free");
        bench_dict(wf_v1, nt, kOps, "WF v1");
        double m_v2 = bench_dict(wf_v2, nt, kOps, "WF v2 (lazy help)");

        if (nt == 1) {
            double overhead = 100.0 * (1.0 - m_v2 / m_lf);
            std::printf("  → WF v2 overhead at 1T: %.1f%%\n", overhead);
        }
        std::printf("\n");
    }
}

// ═══════════════════════════════════════════════════════════════════════════════
// Read-heavy benchmark (Step 4.6)
// ═══════════════════════════════════════════════════════════════════════════════

template <typename Dict>
double bench_read_heavy(Dict& dict, int nthreads, int ops_per_thread,
                        const char* label) {
    // Pre-fill
    for (int i = 0; i < 10000; ++i)
        dict.insert(i, i * 10);

    auto worker = [&](int /*tid*/) {
        for (int i = 0; i < ops_per_thread; ++i) {
            if (i % 10 == 0)
                dict.insert(i % 10000, i);  // 10% insert
            else
                (void)dict.find(i % 10000); // 90% find
        }
    };

    auto t0 = std::chrono::high_resolution_clock::now();

    std::vector<std::thread> threads;
    for (int t = 0; t < nthreads; ++t)
        threads.emplace_back(worker, t);
    for (auto& th : threads)
        th.join();

    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    int total_ops = nthreads * ops_per_thread;
    double mops = total_ops / 1000.0 / ms;
    std::printf("  [%-24s] %6.1f M ops/sec\n", label, mops);
    return mops;
}

TEST_CASE("ordered_dict_wf_v2: read-heavy benchmark" * doctest::skip(false)) {
    // 10K ops keeps the read-heavy benchmark fast in CI.
    const int kOps = 10'000 / kSanitizerDiv;
    constexpr int kThreads = 4;

    std::printf("\n  === Ordered Dict Read-Heavy (90%% find, 4T) ===\n");

    {
        thetis::ordered_dict_lf<int, int> d;
        bench_read_heavy(d, kThreads, kOps, "Lock-free");
    }
    {
        thetis::ordered_dict_wf<int, int> d;
        bench_read_heavy(d, kThreads, kOps, "WF v1");
    }
    {
        thetis::ordered_dict_wf_v2<int, int> d;
        bench_read_heavy(d, kThreads, kOps, "WF v2 (lazy help)");
    }
}

// ═══════════════════════════════════════════════════════════════════════════════
// Large-scale benchmark (Step 4.8)
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ordered_dict_wf_v2: large-scale scaling" * doctest::skip(false)) {
    // 5K ops/thread for CI. Full-scale (50K): run manually.
    const int kOps = 5'000 / kSanitizerDiv;

    std::printf("\n  === Ordered Dict Large-Scale (5K ops/thread) ===\n");

    for (int nt : {1, 2, 4}) {
        thetis::ordered_dict_lf<int, int>    lf;
        thetis::ordered_dict_wf<int, int>    wf_v1;
        thetis::ordered_dict_wf_v2<int, int> wf_v2;

        double m_lf = bench_dict(lf,    nt, kOps, "Lock-free");
        double m_v1 = bench_dict(wf_v1, nt, kOps, "WF v1");
        double m_v2 = bench_dict(wf_v2, nt, kOps, "WF v2 (lazy help)");

        double overhead_v1 = 100.0 * (1.0 - m_v1 / m_lf);
        double overhead_v2 = 100.0 * (1.0 - m_v2 / m_lf);
        std::printf("  → WF overhead at %dT: v1=%.1f%% v2=%.1f%%\n",
                    nt, overhead_v1, overhead_v2);
        std::printf("\n");
    }
}
