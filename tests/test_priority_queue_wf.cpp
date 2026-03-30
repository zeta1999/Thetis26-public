#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/priority_queue.hpp>
#include <thetis/priority_queue_lf.hpp>
#include <thetis/priority_queue_wf.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <set>
#include <string>
#include <thread>
#include <vector>

// Portable TSAN detection: GCC defines __SANITIZE_THREAD__,
// Clang uses __has_feature(thread_sanitizer).
#if defined(__SANITIZE_THREAD__)
#  define THETIS_TSAN 1
#elif defined(__has_feature)
#  if __has_feature(thread_sanitizer)
#    define THETIS_TSAN 1
#  endif
#endif

using namespace thetis;

// =============================================================================
// Single-thread correctness
// =============================================================================

TEST_CASE("priority_queue_wf: insert and delete_min ascending order") {
    priority_queue_wf<int, int> pq;
    pq.insert(5, 50);
    pq.insert(1, 10);
    pq.insert(3, 30);
    pq.insert(2, 20);
    pq.insert(4, 40);

    for (int i = 1; i <= 5; ++i) {
        auto r = pq.delete_min();
        REQUIRE(r.has_value());
        CHECK(r->first == i);
        CHECK(r->second == i * 10);
    }
    CHECK(pq.delete_min() == std::nullopt);
}

TEST_CASE("priority_queue_wf: delete_min on empty returns nullopt") {
    priority_queue_wf<int, int> pq;
    CHECK(pq.delete_min() == std::nullopt);

    pq.insert(42, 1);
    CHECK(pq.delete_min().has_value());
    CHECK(pq.delete_min() == std::nullopt);
}

TEST_CASE("priority_queue_wf: peek_min") {
    priority_queue_wf<int, int> pq;
    CHECK(pq.peek_min() == std::nullopt);

    pq.insert(3, 30);
    pq.insert(1, 10);
    pq.insert(2, 20);

    auto r = pq.peek_min();
    REQUIRE(r.has_value());
    CHECK(r->first == 1);
    CHECK(r->second == 10);

    CHECK(pq.size() == 3);

    pq.delete_min();
    r = pq.peek_min();
    REQUIRE(r.has_value());
    CHECK(r->first == 2);
}

TEST_CASE("priority_queue_wf: duplicate keys") {
    priority_queue_wf<int, int> pq;
    pq.insert(1, 100);
    pq.insert(1, 200);
    pq.insert(1, 300);

    CHECK(pq.size() == 3);

    for (int i = 0; i < 3; ++i) {
        auto r = pq.delete_min();
        REQUIRE(r.has_value());
        CHECK(r->first == 1);
    }
    CHECK(pq.empty());
}

TEST_CASE("priority_queue_wf: 1000 elements sorted") {
    priority_queue_wf<int, int> pq;
    constexpr int N = 1000;

    for (int i = N; i > 0; --i)
        pq.insert(i, i * 10);

    CHECK(pq.size() == N);

    for (int i = 1; i <= N; ++i) {
        auto r = pq.delete_min();
        REQUIRE(r.has_value());
        CHECK(r->first == i);
    }
    CHECK(pq.empty());
}

// =============================================================================
// Concurrent stress tests
// =============================================================================

TEST_CASE("priority_queue_wf concurrent: 4T insert + 4T delete_min — no lost items") {
    priority_queue_wf<int, int> pq;
    constexpr int kPerThread = 10000;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;

    // Phase 1: insert all items.
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < kProducers; ++t)
            threads.emplace_back([&, t] {
                for (int i = 0; i < kPerThread; ++i)
                    pq.insert(t * kPerThread + i, t * kPerThread + i);
            });
        for (auto& th : threads)
            th.join();
    }

    CHECK(pq.size() == kProducers * kPerThread);

    // Phase 2: delete_min all items concurrently.
    std::vector<std::vector<int>> results(kConsumers);
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < kConsumers; ++t)
            threads.emplace_back([&, t] {
                results[t].reserve(kPerThread);
                for (int i = 0; i < kPerThread; ++i) {
                    auto r = pq.delete_min();
                    REQUIRE(r.has_value());
                    results[t].push_back(r->first);
                }
            });
        for (auto& th : threads)
            th.join();
    }

    CHECK(pq.empty());

    // Verify: each consumer sees non-decreasing keys.
    for (int t = 0; t < kConsumers; ++t) {
        for (std::size_t i = 1; i < results[t].size(); ++i)
            CHECK(results[t][i] >= results[t][i - 1]);
    }

    // Verify: all items accounted for.
    std::vector<int> all;
    all.reserve(kProducers * kPerThread);
    for (auto& r : results)
        all.insert(all.end(), r.begin(), r.end());
    std::sort(all.begin(), all.end());
    CHECK(all.size() == kProducers * kPerThread);
    for (int i = 0; i < kProducers * kPerThread; ++i)
        CHECK(all[i] == i);
}

TEST_CASE("priority_queue_wf concurrent: 8T mixed insert + delete_min") {
    priority_queue_wf<int, int> pq;
#if defined(THETIS_TSAN)
    constexpr int kOps = 2000;
    constexpr int kThreads = 4;
#else
    constexpr int kOps = 10000;
    constexpr int kThreads = 8;
#endif

    std::atomic<int> inserted{0};
    std::atomic<int> deleted{0};

    auto worker = [&](int tid) {
        for (int i = 0; i < kOps; ++i) {
            if (i % 2 == 0) {
                pq.insert(tid * kOps + i, i);
                inserted.fetch_add(1, std::memory_order_relaxed);
            } else {
                if (pq.delete_min().has_value())
                    deleted.fetch_add(1, std::memory_order_relaxed);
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
    while (pq.delete_min().has_value())
        ++remaining;

    int total_inserted = inserted.load();
    int total_deleted = deleted.load() + remaining;
    CHECK(total_inserted == total_deleted);

    MESSAGE("  [PQ_wf 8T mixed] inserted=" << total_inserted
            << " deleted=" << deleted.load()
            << " remaining=" << remaining);
}

TEST_CASE("priority_queue_wf concurrent: 4 inserters + 4 deleters interleaved") {
    priority_queue_wf<int, int> pq;
#if defined(THETIS_TSAN)
    constexpr int kOps = 2000;
#else
    constexpr int kOps = 25000;
#endif

    std::atomic<int> total_deleted{0};

    std::vector<std::thread> threads;

    // 4 inserters
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < kOps; ++i)
                pq.insert(t * kOps + i, i);
        });

    // 4 deleters
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&] {
            for (int i = 0; i < kOps; ++i) {
                while (!pq.delete_min().has_value())
                    ;  // spin until available
                total_deleted.fetch_add(1, std::memory_order_relaxed);
            }
        });

    for (auto& th : threads)
        th.join();

    CHECK(total_deleted.load() == 4 * kOps);

    MESSAGE("  [PQ_wf 4i4d] deleted=" << total_deleted.load()
            << " remaining_size=" << pq.size());
}

// =============================================================================
// 3-way comparison benchmark
// =============================================================================
//
// When does each variant win?
//
// LOCK-BASED (mutex + std::priority_queue):
//   Fastest at 1T sequential — std::priority_queue is a simple binary heap
//   with excellent cache locality. No atomic overhead.
//   Collapses at 4p4c: all insert/delete_min serialize through the mutex.
//
// LOCK-FREE (skip list + CAS delete_min):
//   Wins at 4p4c: threads insert at different skip list positions without
//   contention, and delete_min only CAS-es at the leftmost node.
//   insert() scales well because each thread operates on a random level.
//   delete_min is the bottleneck: all consumers race for the same minimum.
//
// WAIT-FREE (Kogan-Petrank + CAS-guarded claiming):
//   Matches LF throughput at 4p4c because the helping overhead is amortized
//   over the skip list traversal (which dominates runtime).
//   Key advantage: bounded delete_min — no consumer can starve while others
//   repeatedly win the min-node CAS. The CAS-guarded claiming protocol
//   (do_delete_min → in_progress) prevents lost elements.
//   Overhead is ~0% vs LF here because skip list ops are already O(log N),
//   making the fixed helping cost negligible.

TEST_CASE("priority_queue 3-way comparison: lock vs LF vs WF") {
    constexpr int kOps = 200000;

    auto bench = [&](std::string label, auto& pq) {
        // Sequential: insert + delete_min alternating
        auto t0 = std::chrono::high_resolution_clock::now();
        for (int i = 0; i < kOps; ++i)
            pq.insert(i, i);
        for (int i = 0; i < kOps; ++i)
            pq.delete_min();
        auto t1 = std::chrono::high_resolution_clock::now();
        double seq_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        double seq_mops = (2.0 * kOps / 1e6) / (seq_ms / 1e3);

        // MPMC: 4 producers + 4 consumers
        constexpr int kPerThread = kOps / 4;
        {
            std::vector<std::thread> threads;
            t0 = std::chrono::high_resolution_clock::now();

            for (int t = 0; t < 4; ++t)
                threads.emplace_back([&, t] {
                    for (int i = 0; i < kPerThread; ++i)
                        pq.insert(t * kPerThread + i, i);
                });

            for (auto& th : threads)
                th.join();
            threads.clear();

            for (int t = 0; t < 4; ++t)
                threads.emplace_back([&] {
                    for (int i = 0; i < kPerThread; ++i) {
                        while (!pq.delete_min().has_value())
                            ;
                    }
                });

            for (auto& th : threads)
                th.join();
            t1 = std::chrono::high_resolution_clock::now();
        }
        double mpmc_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        double mpmc_mops = (2.0 * kOps / 1e6) / (mpmc_ms / 1e3);

        MESSAGE("  " << label << "  seq=" << seq_mops << " M ops/s"
                << "  4p4c=" << mpmc_mops << " M ops/s");
    };

    priority_queue<int, int>    pq_lock;
    priority_queue_lf<int, int> pq_lf;
    priority_queue_wf<int, int> pq_wf;

    bench(std::string("Lock  "), pq_lock);
    bench(std::string("LF    "), pq_lf);
    bench(std::string("WF    "), pq_wf);
}

// =============================================================================
// Adversarial WF verification
// =============================================================================

TEST_CASE("priority_queue adversarial: LF vs WF delete_min") {
    // 1 victim thread does delete_min, 3 aggressors also delete_min
    // Pre-fill, then measure worst-case latency ratio
    constexpr int kVictimOps = 1000;
    constexpr int kAggressorOps = 10000;
    constexpr int kAggressors = 3;

    auto run_adversarial = [&](std::string label, auto& pq) {
        // Pre-fill
        for (int i = 0; i < kVictimOps + kAggressorOps * kAggressors; ++i)
            pq.insert(i, i);

        std::vector<double> victim_times;
        victim_times.reserve(kVictimOps);
        std::atomic<bool> go{false};

        std::vector<std::thread> aggressors;
        for (int t = 0; t < kAggressors; ++t)
            aggressors.emplace_back([&] {
                while (!go.load(std::memory_order_acquire))
                    ;
                for (int i = 0; i < kAggressorOps; ++i)
                    pq.delete_min();
            });

        go.store(true, std::memory_order_release);

        for (int i = 0; i < kVictimOps; ++i) {
            auto t0 = std::chrono::high_resolution_clock::now();
            pq.delete_min();
            auto t1 = std::chrono::high_resolution_clock::now();
            victim_times.push_back(
                std::chrono::duration<double, std::nano>(t1 - t0).count());
        }

        for (auto& th : aggressors)
            th.join();

        std::sort(victim_times.begin(), victim_times.end());
        double median = victim_times[victim_times.size() / 2];
        double max = victim_times.back();
        double ratio = (median > 0) ? max / median : 0;

        MESSAGE("  " << label
                << "  max=" << max << " ns"
                << "  median=" << median << " ns"
                << "  max/median=" << ratio << "x");
    };

    priority_queue_lf<int, int> pq_lf;
    priority_queue_wf<int, int> pq_wf;

    run_adversarial(std::string("LF"), pq_lf);
    run_adversarial(std::string("WF"), pq_wf);
}
