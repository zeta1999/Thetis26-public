#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/dense_hashmap.hpp>
#include <thetis/dense_hashmap_lf.hpp>
#include <thetis/dense_hashmap_wf.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

// ── Single-threaded tests ────────────────────────────────────────────────────

TEST_CASE("dense_hashmap_wf: construction") {
    thetis::dense_hashmap_wf<int, int, 16> m;
    CHECK(m.empty());
    CHECK(m.size() == 0);
    CHECK(m.capacity() == 16);
}

TEST_CASE("dense_hashmap_wf: basic insert/find") {
    thetis::dense_hashmap_wf<int, int, 16> m;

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

TEST_CASE("dense_hashmap_wf: update existing key") {
    thetis::dense_hashmap_wf<int, int, 8> m;
    REQUIRE(m.insert(1, 100));
    REQUIRE(m.insert(1, 200));

    auto v = m.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == 200);
}

TEST_CASE("dense_hashmap_wf: erase") {
    thetis::dense_hashmap_wf<int, int, 8> m;
    m.insert(1, 10);
    m.insert(2, 20);
    m.insert(3, 30);

    CHECK(m.contains(2));
    REQUIRE(m.erase(2));
    CHECK_FALSE(m.contains(2));
    CHECK_FALSE(m.erase(2));
}

TEST_CASE("dense_hashmap_wf: insert after erase") {
    thetis::dense_hashmap_wf<int, int, 8> m;
    REQUIRE(m.insert(1, 10));
    REQUIRE(m.insert(2, 20));

    REQUIRE(m.erase(1));
    CHECK_FALSE(m.contains(1));

    REQUIRE(m.insert(3, 30));
    auto v = m.find(3);
    REQUIRE(v.has_value());
    CHECK(*v == 30);
}

TEST_CASE("dense_hashmap_wf: fill to capacity") {
    thetis::dense_hashmap_wf<int, int, 8> m;
    for (int i = 0; i < 8; ++i)
        REQUIRE(m.insert(i, i * 10));
    CHECK(m.size() == 8);

    CHECK_FALSE(m.insert(99, 990));
}

// ── Multi-threaded tests ─────────────────────────────────────────────────────

TEST_CASE("dense_hashmap_wf: concurrent inserts different keys") {
    thetis::dense_hashmap_wf<int, int, 256> m;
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

TEST_CASE("dense_hashmap_wf: concurrent reads") {
    thetis::dense_hashmap_wf<int, int, 256> m;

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

TEST_CASE("dense_hashmap_wf: concurrent insert and read same keys") {
    thetis::dense_hashmap_wf<int, int, 256> m;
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

TEST_CASE("dense_hashmap_wf: concurrent insert and erase") {
    thetis::dense_hashmap_wf<int, int, 256> m;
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

// ── Performance benchmark ────────────────────────────────────────────────────

TEST_CASE("dense_hashmap_wf: throughput benchmark") {
    // Each thread inserts unique keys within the map's capacity.
    constexpr std::size_t kMapSize = 4096;
    thetis::dense_hashmap_wf<int, int, kMapSize> m;
    constexpr int kPerThread = 1000;
    constexpr int kThreads = 4;

    auto t0 = std::chrono::high_resolution_clock::now();

    auto worker = [&](int base) {
        for (int i = 0; i < kPerThread; ++i) {
            m.insert(base + i, i);
            m.find(base + i);
        }
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back(worker, t * kPerThread);
    for (auto& th : threads)
        th.join();

    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    int total_ops = kPerThread * kThreads * 2;
    double mops = total_ops / 1000.0 / ms;

    std::printf("  [dense_hashmap_wf %dp] %d ops in %.1f ms = %.1f M ops/sec\n",
                kThreads, total_ops, ms, mops);

    CHECK(m.size() == static_cast<std::size_t>(kPerThread * kThreads));
}

// ── 3-way comparison ────────────────────────────────────────────────────────
//
// When does each variant win?
//
// LOCK-BASED (rwlock):
//   Wins at very low thread counts (1-2T) and tiny tables. The rwlock allows
//   concurrent reads, and the mutex path is fast when uncontended. No CAS
//   overhead, no helping protocol.
//   Collapses at 4T+: writers block all readers and each other. Throughput
//   flatlines at ~12-16 M ops/sec on the 9950X3D regardless of adding cores.
//
// LOCK-FREE (CAS2 / CAS):
//   Wins at medium-to-high thread counts (4-32T) for write-heavy workloads.
//   Each thread operates independently — insert/find only CAS on the target
//   slot, not a global lock. Scales near-linearly to 119 M ops/sec at 32T.
//   Read-heavy workloads (v4 fibonacci) hit 189 M ops/sec at 4T because
//   find() is wait-free by nature (no CAS, just atomic loads).
//
// WAIT-FREE (CAS2 + helping / Kogan-Petrank):
//   Wins when tail latency matters. Every operation completes in bounded
//   steps — no thread can starve, even under adversarial scheduling.
//   v3 (bounded inline cleanup) matches LF throughput within 5-10%:
//   117 M at 32T on 9950X3D vs 119 M for LF.
//   v1/v2 have higher overhead (ring cleanup / epoch batching) and lose to
//   LF by ~40% — this test uses v1, so expect WF < LF here.
//
// NOTE: This 3-way test uses small tables (4096 slots, 6400 ops). At this
// scale, per-op overhead dominates and results don't reflect production
// behavior. Run the full scaling benchmark for the real picture:
//   build/tests/test_dense_hashmap_scaling

TEST_CASE("dense_hashmap_wf: 3-way comparison" * doctest::skip(false)) {
    constexpr std::size_t kMapSize = 4096;
    constexpr int kThreads   = 4;
    constexpr int kPerThread = 800; // keep within capacity: 4 * 800 = 3200 < 4096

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
        std::printf("  [hashmap %-14s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                    label, total_ops, ms, mops);
        return mops;
    };

    thetis::dense_hashmap<int, int, kMapSize>    locked;
    thetis::dense_hashmap_lf<int, int, kMapSize> lf;
    thetis::dense_hashmap_wf<int, int, kMapSize> wf;

    double m_locked = bench(locked, "lock-based");
    double m_lf     = bench(lf,     "lock-free");
    double m_wf     = bench(wf,     "wait-free");

    CHECK(m_locked > 0);
    CHECK(m_lf > 0);
    CHECK(m_wf > 0);
}

TEST_CASE("dense_hashmap_wf: scaling 1T-2T-4T-8T" * doctest::skip(false)) {
    constexpr std::size_t kMapSize = 8192;
    constexpr int kPerThread = 800;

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
        std::printf("  [hashmap %-10s %dT] %.1f M ops/sec\n",
                    variant, nthreads, mops);
        return mops;
    };

    for (int nt : {1, 2, 4, 8}) {
        thetis::dense_hashmap<int, int, kMapSize>    locked;
        thetis::dense_hashmap_lf<int, int, kMapSize> lf;
        thetis::dense_hashmap_wf<int, int, kMapSize> wf;

        bench(locked, nt, "lock-based");
        bench(lf,     nt, "lock-free");
        bench(wf,     nt, "wait-free");
        std::printf("\n");
    }
}
