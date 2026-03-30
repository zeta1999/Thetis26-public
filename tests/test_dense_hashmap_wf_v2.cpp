#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/dense_hashmap.hpp>
#include <thetis/dense_hashmap_lf.hpp>
#include <thetis/dense_hashmap_wf.hpp>
#include <thetis/dense_hashmap_wf_v2.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

// ── Single-threaded correctness tests ────────────────────────────────────────

TEST_CASE("dense_hashmap_wf_v2: construction") {
    thetis::dense_hashmap_wf_v2<int, int, 16> m;
    CHECK(m.empty());
    CHECK(m.size() == 0);
    CHECK(m.capacity() == 16);
}

TEST_CASE("dense_hashmap_wf_v2: basic insert/find") {
    thetis::dense_hashmap_wf_v2<int, int, 16> m;

    REQUIRE(m.insert(1, 100));
    REQUIRE(m.insert(2, 200));
    REQUIRE(m.insert(3, 300));
    CHECK(m.size() == 3);

    auto v = m.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == 100);

    v = m.find(2);
    REQUIRE(v.has_value());
    CHECK(*v == 200);

    v = m.find(3);
    REQUIRE(v.has_value());
    CHECK(*v == 300);

    CHECK_FALSE(m.find(99).has_value());
}

TEST_CASE("dense_hashmap_wf_v2: update existing key") {
    thetis::dense_hashmap_wf_v2<int, int, 8> m;
    REQUIRE(m.insert(1, 100));
    REQUIRE(m.insert(1, 200));

    auto v = m.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == 200);
}

TEST_CASE("dense_hashmap_wf_v2: erase") {
    thetis::dense_hashmap_wf_v2<int, int, 8> m;
    m.insert(1, 10);
    m.insert(2, 20);
    m.insert(3, 30);

    CHECK(m.contains(2));
    REQUIRE(m.erase(2));
    CHECK_FALSE(m.contains(2));
    CHECK_FALSE(m.erase(2));
}

TEST_CASE("dense_hashmap_wf_v2: insert after erase") {
    thetis::dense_hashmap_wf_v2<int, int, 8> m;
    REQUIRE(m.insert(1, 10));
    REQUIRE(m.insert(2, 20));

    REQUIRE(m.erase(1));
    CHECK_FALSE(m.contains(1));

    REQUIRE(m.insert(3, 30));
    auto v = m.find(3);
    REQUIRE(v.has_value());
    CHECK(*v == 30);
}

TEST_CASE("dense_hashmap_wf_v2: fill to capacity") {
    thetis::dense_hashmap_wf_v2<int, int, 8> m;
    for (int i = 0; i < 8; ++i)
        REQUIRE(m.insert(i, i * 10));
    CHECK(m.size() == 8);

    CHECK_FALSE(m.insert(99, 990));
}

// ── Multi-threaded correctness tests ─────────────────────────────────────────

TEST_CASE("dense_hashmap_wf_v2: concurrent inserts different keys") {
    thetis::dense_hashmap_wf_v2<int, int, 256> m;
    constexpr int kPerThread = 50;
    constexpr int kThreads = 4;

    auto worker = [&](int base) {
        for (int i = 0; i < kPerThread; ++i)
            m.insert(base + i, (base + i) * 10);
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back(worker, t * kPerThread);
    for (auto& th : threads)
        th.join();

    for (int i = 0; i < kThreads * kPerThread; ++i) {
        auto v = m.find(i);
        REQUIRE(v.has_value());
        CHECK(*v == i * 10);
    }
}

TEST_CASE("dense_hashmap_wf_v2: concurrent reads") {
    thetis::dense_hashmap_wf_v2<int, int, 256> m;

    for (int i = 0; i < 100; ++i)
        m.insert(i, i * 10);

    auto reader = [&]() {
        for (int i = 0; i < 100; ++i) {
            auto v = m.find(i);
            REQUIRE(v.has_value());
            CHECK(*v == i * 10);
        }
    };

    std::thread t1(reader);
    std::thread t2(reader);
    std::thread t3(reader);
    t1.join();
    t2.join();
    t3.join();
}

TEST_CASE("dense_hashmap_wf_v2: concurrent insert and read same keys") {
    thetis::dense_hashmap_wf_v2<int, int, 256> m;
    constexpr int kIters = 1000;
    constexpr int kKeys = 10;

    std::atomic<bool> done{false};

    std::thread writer([&] {
        for (int round = 0; round < kIters; ++round)
            for (int k = 0; k < kKeys; ++k)
                m.insert(k, round);
        done.store(true, std::memory_order_release);
    });

    std::thread reader([&] {
        while (!done.load(std::memory_order_acquire)) {
            for (int k = 0; k < kKeys; ++k) {
                auto v = m.find(k);
                if (v.has_value()) {
                    CHECK(*v >= 0);
                    CHECK(*v < kIters);
                }
            }
        }
    });

    writer.join();
    reader.join();
}

TEST_CASE("dense_hashmap_wf_v2: concurrent insert and erase") {
    thetis::dense_hashmap_wf_v2<int, int, 256> m;
    constexpr int kIters = 500;

    auto insert_worker = [&](int base) {
        for (int i = 0; i < kIters; ++i)
            m.insert(base + i, i);
    };

    auto erase_worker = [&](int base) {
        for (int i = 0; i < kIters; ++i)
            m.erase(base + i);
    };

    std::thread t1(insert_worker, 0);
    std::thread t2(insert_worker, kIters);
    t1.join();
    t2.join();

    std::thread t3(erase_worker, 0);
    std::thread t4(erase_worker, kIters);
    t3.join();
    t4.join();

    for (int i = 0; i < 2 * kIters; ++i)
        CHECK_FALSE(m.contains(i));
}

// ── 4-way comparison at 4096 slots ───────────────────────────────────────────

TEST_CASE("dense_hashmap_wf_v2: 4-way comparison 4096" * doctest::skip(false)) {
    constexpr std::size_t kMapSize = 4096;
    constexpr int kThreads   = 4;
    constexpr int kPerThread = 800;

    auto bench = [](auto& m, const char* label) {
        auto t0 = std::chrono::high_resolution_clock::now();

        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&m, t] {
                int base = t * kPerThread;
                for (int i = 0; i < kPerThread; ++i) {
                    m.insert(base + i, i);
                    m.find(base + i);
                }
            });
        }
        for (auto& th : threads) th.join();

        auto t1 = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        int total_ops = kThreads * kPerThread * 2;
        double mops = total_ops / 1000.0 / ms;
        std::printf("  [hashmap 4K  %-14s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                    label, total_ops, ms, mops);
        return mops;
    };

    thetis::dense_hashmap<int, int, kMapSize>        locked;
    thetis::dense_hashmap_lf<int, int, kMapSize>     lf;
    thetis::dense_hashmap_wf<int, int, kMapSize>     wf;
    thetis::dense_hashmap_wf_v2<int, int, kMapSize>  wf_v2;

    double m_locked = bench(locked, "lock-based");
    double m_lf     = bench(lf,     "lock-free");
    double m_wf     = bench(wf,     "wait-free");
    double m_wf_v2  = bench(wf_v2,  "WF-v2 epoch");

    CHECK(m_locked > 0);
    CHECK(m_lf > 0);
    CHECK(m_wf > 0);
    CHECK(m_wf_v2 > 0);
}

// ── 4-way comparison at 64K slots ────────────────────────────────────────────
// Heap-allocated to avoid stack overflow (each hashmap is ~4 MB at 64K slots).

TEST_CASE("dense_hashmap_wf_v2: 4-way comparison 64K" * doctest::skip(false)) {
    constexpr std::size_t kMapSize = 65536;
    constexpr int kThreads   = 4;
    constexpr int kPerThread = 10000;

    auto bench = [](auto& m, const char* label) {
        auto t0 = std::chrono::high_resolution_clock::now();

        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&m, t] {
                int base = t * kPerThread;
                for (int i = 0; i < kPerThread; ++i) {
                    m.insert(base + i, i);
                    m.find(base + i);
                }
            });
        }
        for (auto& th : threads) th.join();

        auto t1 = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        int total_ops = kThreads * kPerThread * 2;
        double mops = total_ops / 1000.0 / ms;
        std::printf("  [hashmap 64K %-14s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                    label, total_ops, ms, mops);
        return mops;
    };

    auto locked = std::make_unique<thetis::dense_hashmap<int, int, kMapSize>>();
    auto lf     = std::make_unique<thetis::dense_hashmap_lf<int, int, kMapSize>>();
    auto wf     = std::make_unique<thetis::dense_hashmap_wf<int, int, kMapSize>>();
    auto wf_v2  = std::make_unique<thetis::dense_hashmap_wf_v2<int, int, kMapSize>>();

    double m_locked = bench(*locked, "lock-based");
    double m_lf     = bench(*lf,     "lock-free");
    double m_wf     = bench(*wf,     "wait-free");
    double m_wf_v2  = bench(*wf_v2,  "WF-v2 epoch");

    CHECK(m_locked > 0);
    CHECK(m_lf > 0);
    CHECK(m_wf > 0);
    CHECK(m_wf_v2 > 0);
}

// ── Scaling 1T-2T-4T-8T at 64K ──────────────────────────────────────────────

TEST_CASE("dense_hashmap_wf_v2: scaling 1T-2T-4T-8T at 64K" * doctest::skip(false)) {
    constexpr std::size_t kMapSize = 65536;
    constexpr int kPerThread = 5000;

    auto bench = [](auto& m, int nthreads, const char* variant) {
        auto t0 = std::chrono::high_resolution_clock::now();

        if (nthreads == 1) {
            for (int i = 0; i < kPerThread; ++i) {
                m.insert(i, i);
                m.find(i);
            }
        } else {
            std::vector<std::thread> threads;
            for (int t = 0; t < nthreads; ++t) {
                threads.emplace_back([&m, t] {
                    int base = t * kPerThread;
                    for (int i = 0; i < kPerThread; ++i) {
                        m.insert(base + i, i);
                        m.find(base + i);
                    }
                });
            }
            for (auto& th : threads) th.join();
        }

        auto t1 = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        int total_ops = nthreads * kPerThread * 2;
        double mops = total_ops / 1000.0 / ms;
        std::printf("  [hashmap 64K %-10s %dT] %.1f M ops/sec\n",
                    variant, nthreads, mops);
        return mops;
    };

    for (int nt : {1, 2, 4, 8}) {
        auto locked = std::make_unique<thetis::dense_hashmap<int, int, kMapSize>>();
        auto lf     = std::make_unique<thetis::dense_hashmap_lf<int, int, kMapSize>>();
        auto wf     = std::make_unique<thetis::dense_hashmap_wf<int, int, kMapSize>>();
        auto wf_v2  = std::make_unique<thetis::dense_hashmap_wf_v2<int, int, kMapSize>>();

        bench(*locked, nt, "lock-based");
        bench(*lf,     nt, "lock-free");
        bench(*wf,     nt, "wait-free");
        bench(*wf_v2,  nt, "WF-v2");
        std::printf("\n");
    }
}
