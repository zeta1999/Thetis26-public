#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include "support/fuzz_harness.hpp"

#include <thetis/priority_queue_lf.hpp>
#include <thetis/priority_queue_wf.hpp>

#include <atomic>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

using namespace thetis::fuzz;

// ---------------------------------------------------------------------------
// PQ fuzz: N inserters insert random keys, M deleters call delete_min.
// Invariant: sum(inserted values) == sum(deleted values), no lost items.
// ---------------------------------------------------------------------------

template <typename PQ>
static void fuzz_pq_mpmc(PQ& pq, const fuzz_pc_workload& w) {
    std::atomic<int64_t> insert_sum{0};
    std::atomic<int64_t> delete_sum{0};
    std::atomic<int> total_inserted{0};
    std::atomic<int> total_deleted{0};
    std::atomic<bool> inserters_done{false};

    const int total_items = w.num_producers * w.items_per_producer;

    std::vector<std::thread> threads;

    // Inserters
    for (int p = 0; p < w.num_producers; ++p) {
        threads.emplace_back([&, p] {
            fuzz_rng rng(w.seed ^ static_cast<uint64_t>(p + 100) * 0x9E3779B97F4A7C15ULL);
            for (int i = 0; i < w.items_per_producer; ++i) {
                int key = rng.uniform(0, 100000);
                int val = p * w.items_per_producer + i + 1; // unique
                pq.insert(key, val);
                insert_sum.fetch_add(val, std::memory_order_relaxed);
                total_inserted.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    // Deleters (delete_min)
    for (int c = 0; c < w.num_consumers; ++c) {
        threads.emplace_back([&] {
            while (true) {
                auto result = pq.delete_min();
                if (result) {
                    delete_sum.fetch_add(result->second, std::memory_order_relaxed);
                    total_deleted.fetch_add(1, std::memory_order_relaxed);
                } else if (inserters_done.load(std::memory_order_acquire) &&
                           total_deleted.load(std::memory_order_relaxed) >= total_items) {
                    break;
                } else {
                    std::this_thread::yield();
                }
            }
        });
    }

    // Wait for inserters
    for (int i = 0; i < w.num_producers; ++i)
        threads[i].join();
    inserters_done.store(true, std::memory_order_release);

    // Wait for deleters
    for (int i = w.num_producers; i < static_cast<int>(threads.size()); ++i)
        threads[i].join();

    CHECK(total_inserted.load() == total_items);
    CHECK(total_deleted.load() == total_items);
    CHECK(insert_sum.load() == delete_sum.load());
}

// ---------------------------------------------------------------------------
// Mixed insert + delete_min fuzz (same threads do both ops randomly).
// Weaker invariant: sum(inserted) - sum(deleted) == sum(remaining in PQ).
// ---------------------------------------------------------------------------

template <typename PQ>
static void fuzz_pq_mixed(PQ& pq, const fuzz_workload& w) {
    std::atomic<int64_t> insert_sum{0};
    std::atomic<int64_t> delete_sum{0};

    std::vector<std::thread> threads;
    for (int t = 0; t < w.num_threads; ++t) {
        threads.emplace_back([&, t] {
            fuzz_rng rng(w.seed ^ static_cast<uint64_t>(t + 1) * 0x9E3779B97F4A7C15ULL);
            for (int i = 0; i < w.ops_per_thread; ++i) {
                if (rng.uniform(0, 99) < w.insert_pct) {
                    int key = rng.uniform(0, w.key_range - 1);
                    int val = key + 1; // nonzero
                    pq.insert(key, val);
                    insert_sum.fetch_add(val, std::memory_order_relaxed);
                } else {
                    auto result = pq.delete_min();
                    if (result) {
                        delete_sum.fetch_add(result->second, std::memory_order_relaxed);
                    }
                }
            }
        });
    }
    for (auto& th : threads)
        th.join();

    // Drain remaining
    while (true) {
        auto result = pq.delete_min();
        if (!result) break;
        delete_sum.fetch_add(result->second, std::memory_order_relaxed);
    }

    CHECK(insert_sum.load() == delete_sum.load());
}

// ---------------------------------------------------------------------------
// Fuzz runners
// ---------------------------------------------------------------------------

template <typename PQ>
static void fuzz_pq_producer_consumer(const char* name) {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds();

    std::printf("Fuzz %s (p/c): seed=0x%llx rounds=%d\n", name,
                static_cast<unsigned long long>(seed), rounds);

    for (int r = 0; r < rounds; ++r) {
        uint64_t rseed = seed ^ static_cast<uint64_t>(r) * 0xBF58476D1CE4E5B9ULL;
        fuzz_pc_workload w = random_pc_workload(rseed);
        if (w.items_per_producer > 5000) w.items_per_producer = 5000;
        print_pc_workload(name, w, r);

        PQ pq;
        fuzz_pq_mpmc(pq, w);
    }
}

template <typename PQ>
static void fuzz_pq_mix(const char* name) {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds();

    std::printf("Fuzz %s (mixed): seed=0x%llx rounds=%d\n", name,
                static_cast<unsigned long long>(seed), rounds);

    for (int r = 0; r < rounds; ++r) {
        uint64_t rseed = seed ^ static_cast<uint64_t>(r) * 0xBF58476D1CE4E5B9ULL;
        fuzz_workload w = random_workload(rseed);
        // Re-purpose: insert_pct for insert, rest for delete_min
        w.insert_pct = w.insert_pct + w.find_pct / 2; // bias towards insert
        w.find_pct = 0;
        w.erase_pct = 100 - w.insert_pct;
        if (w.ops_per_thread > 5000) w.ops_per_thread = 5000;
        print_workload(name, w, r);

        PQ pq;
        fuzz_pq_mixed(pq, w);
    }
}

// ---------------------------------------------------------------------------
// Test cases
// ---------------------------------------------------------------------------

TEST_CASE("fuzz: priority_queue_lf (producer/consumer)") {
    fuzz_pq_producer_consumer<thetis::priority_queue_lf<int, int>>("priority_queue_lf");
}

TEST_CASE("fuzz: priority_queue_wf (producer/consumer)") {
    fuzz_pq_producer_consumer<thetis::priority_queue_wf<int, int>>("priority_queue_wf");
}

TEST_CASE("fuzz: priority_queue_lf (mixed)") {
    fuzz_pq_mix<thetis::priority_queue_lf<int, int>>("priority_queue_lf");
}

TEST_CASE("fuzz: priority_queue_wf (mixed)") {
    fuzz_pq_mix<thetis::priority_queue_wf<int, int>>("priority_queue_wf");
}
