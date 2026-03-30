#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/dense_hashmap_v4.hpp>
#include <thetis/dense_hashmap_wf_v4.hpp>
#include <thetis/dense_hashmap_lf.hpp>
#include <thetis/dense_hashmap_wf_v3.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

// ═══════════════════════════════════════════════════════════════════════════════
// Step 3.1 — Fibonacci hash distribution
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("fibonacci_hash: uniform distribution for sequential keys") {
    thetis::fibonacci_hash<int> h;
    constexpr int kBins = 1024;
    int counts[kBins] = {};

    for (int i = 0; i < kBins * 10; ++i)
        counts[h(i) % kBins]++;

    // Each bin should have ~10 entries. Check max/min ratio < 3x.
    int max_count = 0, min_count = kBins * 10;
    for (int i = 0; i < kBins; ++i) {
        if (counts[i] > max_count) max_count = counts[i];
        if (counts[i] < min_count) min_count = counts[i];
    }

    CHECK(max_count <= 30);  // Should be ~10, allow 3x
    CHECK(min_count >= 3);   // At least 30% of expected
    std::printf("  fibonacci_hash distribution: min=%d max=%d (expected ~10)\n",
                min_count, max_count);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Step 3.3 — v4 hashmap correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("dense_hashmap_v4: single-thread correctness") {
    thetis::dense_hashmap_v4<int, int, 1024> m;

    CHECK(m.empty());
    CHECK(m.size() == 0);

    // Insert
    for (int i = 0; i < 100; ++i)
        CHECK(m.insert(i, i * 10));

    CHECK(m.size() == 100);

    // Find
    for (int i = 0; i < 100; ++i) {
        auto v = m.find(i);
        REQUIRE(v.has_value());
        CHECK(*v == i * 10);
    }

    CHECK(!m.find(999).has_value());

    // Contains
    CHECK(m.contains(50));
    CHECK(!m.contains(500));

    // Erase
    CHECK(m.erase(50));
    CHECK(!m.contains(50));
}

TEST_CASE("dense_hashmap_wf_v4: single-thread correctness") {
    thetis::dense_hashmap_wf_v4<int, int, 1024> m;

    for (int i = 0; i < 100; ++i)
        CHECK(m.insert(i, i * 10));

    for (int i = 0; i < 100; ++i) {
        auto v = m.find(i);
        REQUIRE(v.has_value());
        CHECK(*v == i * 10);
    }

    CHECK(m.erase(50));
    CHECK(!m.contains(50));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Step 3.4 — Probe limit
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("dense_hashmap_v4: probe limit bounds operations") {
    // Use std::hash (identity) to force clustering.
    thetis::dense_hashmap_v4<int, int, 256, std::hash<int>> m;

    // Insert 200 items into 256-slot table (78% load factor).
    int inserted = 0;
    for (int i = 0; i < 200; ++i) {
        if (m.insert(i, i)) ++inserted;
    }

    // With identity hash + sequential keys, probe limit (128) may prevent
    // some inserts at high load. That's expected behavior.
    CHECK(inserted >= 128);  // At least kMaxProbe items inserted
    CHECK(inserted <= 200);

    // Find should return results for inserted keys.
    int found = 0;
    for (int i = 0; i < 200; ++i) {
        if (m.find(i).has_value()) ++found;
    }
    CHECK(found == inserted);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Step 3.5 — Read-heavy benchmark (the fix for 0.1 M pathology)
// ═══════════════════════════════════════════════════════════════════════════════

template <typename Map>
double bench_read_heavy(Map& m, int nthreads, int ops_per_thread,
                        const char* label) {
    constexpr int kTableSize = 4096;

    // Pre-fill the table.
    for (int i = 0; i < kTableSize; ++i)
        m.insert(i, i * 10);

    auto worker = [&](int tid) {
        int per_thread = ops_per_thread;
        int base = tid * kTableSize;  // Avoid key conflicts between threads
        for (int i = 0; i < per_thread; ++i) {
            if (i % 10 == 0) {
                // 10% insert (update existing keys)
                m.insert(i % kTableSize, base + i);
            } else {
                // 90% find
                (void)m.find(i % kTableSize);
            }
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
    std::printf("  [%-24s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                label, total_ops, ms, mops);
    return mops;
}

template <typename Map>
double bench_write_heavy(Map& m, int nthreads, int ops_per_thread,
                         const char* label) {
    auto worker = [&](int tid) {
        int base = tid * 10000;
        for (int i = 0; i < ops_per_thread; ++i) {
            m.insert(base + i, i);
            (void)m.find(base + i);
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
    int total_ops = nthreads * ops_per_thread * 2;  // insert + find
    double mops = total_ops / 1000.0 / ms;
    std::printf("  [%-24s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                label, total_ops, ms, mops);
    return mops;
}

TEST_CASE("dense_hashmap_v4: read-heavy benchmark" * doctest::skip(false)) {
    constexpr int kOpsPerThread = 50'000;
    constexpr int kThreads = 4;
    constexpr std::size_t kSize = 65536;

    std::printf("\n  === Read-heavy (90%% find, 4T, 64K table) ===\n");

    {
        auto m = std::make_unique<thetis::dense_hashmap_lf<int, int, kSize>>();
        bench_read_heavy(*m, kThreads, kOpsPerThread, "LF (std::hash)");
    }
    {
        auto m = std::make_unique<thetis::dense_hashmap_wf_v3<int, int, kSize>>();
        bench_read_heavy(*m, kThreads, kOpsPerThread, "WF v3 (std::hash)");
    }
    {
        auto m = std::make_unique<thetis::dense_hashmap_v4<int, int, kSize>>();
        bench_read_heavy(*m, kThreads, kOpsPerThread, "LF v4 (fibonacci)");
    }
    {
        auto m = std::make_unique<thetis::dense_hashmap_wf_v4<int, int, kSize>>();
        bench_read_heavy(*m, kThreads, kOpsPerThread, "WF v4 (fibonacci)");
    }
    {
        // v4 with std::hash for comparison
        auto m = std::make_unique<thetis::dense_hashmap_v4<int, int, kSize, std::hash<int>>>();
        bench_read_heavy(*m, kThreads, kOpsPerThread, "LF v4 (std::hash)");
    }
}

TEST_CASE("dense_hashmap_v4: write-heavy benchmark" * doctest::skip(false)) {
    constexpr int kOpsPerThread = 5'000;
    constexpr int kThreads = 4;
    constexpr std::size_t kSize = 65536;

    std::printf("\n  === Write-heavy (50%% insert + 50%% find, 4T, 64K table) ===\n");

    {
        auto m = std::make_unique<thetis::dense_hashmap_lf<int, int, kSize>>();
        bench_write_heavy(*m, kThreads, kOpsPerThread, "LF (std::hash)");
    }
    {
        auto m = std::make_unique<thetis::dense_hashmap_wf_v3<int, int, kSize>>();
        bench_write_heavy(*m, kThreads, kOpsPerThread, "WF v3 (std::hash)");
    }
    {
        auto m = std::make_unique<thetis::dense_hashmap_v4<int, int, kSize>>();
        bench_write_heavy(*m, kThreads, kOpsPerThread, "LF v4 (fibonacci)");
    }
    {
        auto m = std::make_unique<thetis::dense_hashmap_wf_v4<int, int, kSize>>();
        bench_write_heavy(*m, kThreads, kOpsPerThread, "WF v4 (fibonacci)");
    }
}

TEST_CASE("dense_hashmap_v4: MPMC 4-thread correctness") {
    auto m = std::make_unique<thetis::dense_hashmap_v4<int, int, 65536>>();

    constexpr int kPerThread = 1000;
    std::atomic<int> found_count{0};

    auto worker = [&](int tid) {
        int base = tid * kPerThread;
        for (int i = 0; i < kPerThread; ++i)
            m->insert(base + i, base + i);
        for (int i = 0; i < kPerThread; ++i) {
            if (m->find(base + i).has_value())
                found_count.fetch_add(1, std::memory_order_relaxed);
        }
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back(worker, t);
    for (auto& th : threads) th.join();

    CHECK(found_count.load() == 4 * kPerThread);
}
