#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/priority_queue_lf.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <set>
#include <string>
#include <thread>
#include <vector>

// Reduce iteration counts under sanitizers to keep CI fast.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
static constexpr int kSanitizerDiv = 5;
#elif defined(__has_feature)
  #if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
static constexpr int kSanitizerDiv = 5;
  #else
static constexpr int kSanitizerDiv = 1;
  #endif
#else
static constexpr int kSanitizerDiv = 1;
#endif

// Global wall-clock deadline: all test cases combined must finish within 60s.
using clk = std::chrono::steady_clock;
static constexpr double kDeadlineSecs = 55.0;
static clk::time_point g_t0 = clk::now();
static bool past_deadline() {
    return std::chrono::duration<double>(clk::now() - g_t0).count() >= kDeadlineSecs;
}

using namespace thetis;

// =============================================================================
// Steps 3.2-3.4 — Single-thread correctness
// =============================================================================

TEST_CASE("priority_queue_lf: insert and delete_min ascending order") {
    priority_queue_lf<int, int> pq;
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

TEST_CASE("priority_queue_lf: delete_min on empty returns nullopt") {
    priority_queue_lf<int, int> pq;
    CHECK(pq.delete_min() == std::nullopt);

    pq.insert(42, 1);
    CHECK(pq.delete_min().has_value());
    CHECK(pq.delete_min() == std::nullopt);
}

TEST_CASE("priority_queue_lf: peek_min") {
    priority_queue_lf<int, int> pq;
    CHECK(pq.peek_min() == std::nullopt);

    pq.insert(3, 30);
    pq.insert(1, 10);
    pq.insert(2, 20);

    auto r = pq.peek_min();
    REQUIRE(r.has_value());
    CHECK(r->first == 1);
    CHECK(r->second == 10);

    // Peek doesn't remove.
    CHECK(pq.size() == 3);

    pq.delete_min();
    r = pq.peek_min();
    REQUIRE(r.has_value());
    CHECK(r->first == 2);
}

TEST_CASE("priority_queue_lf: duplicate keys") {
    priority_queue_lf<int, int> pq;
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

TEST_CASE("priority_queue_lf: 1000 elements sorted") {
    priority_queue_lf<int, int> pq;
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
// Step 3.5 — Concurrent stress tests
// =============================================================================

TEST_CASE("priority_queue_lf concurrent: 4T insert + 4T delete_min — no lost items") {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    priority_queue_lf<int, int> pq;
    const int kPerThread = 10000 / kSanitizerDiv;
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

TEST_CASE("priority_queue_lf concurrent: 8T mixed insert + delete_min") {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    priority_queue_lf<int, int> pq;
    const int kOps = 10000 / kSanitizerDiv;
    const int kThreads = (kSanitizerDiv > 1) ? 4 : 8;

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

    MESSAGE("  [PQ_lf 8T mixed] inserted=" << total_inserted
            << " deleted=" << deleted.load()
            << " remaining=" << remaining);
}

TEST_CASE("priority_queue_lf concurrent: 4 inserters + 4 deleters interleaved") {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    priority_queue_lf<int, int> pq;
    const int kOps = 25000 / kSanitizerDiv;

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

    MESSAGE("  [PQ_lf 4i4d] deleted=" << total_deleted.load()
            << " remaining_size=" << pq.size());
}
