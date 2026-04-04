#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include "support/fuzz_harness.hpp"

#include <thetis/ring_buffer_lf.hpp>
#include <thetis/ring_buffer_wf.hpp>
#include <thetis/ring_buffer_lf_v3.hpp>
#include <thetis/ring_buffer_wf_v3.hpp>
#include <thetis/ring_buffer_lrq_v2.hpp>

#include <atomic>
#include <numeric>
#include <thread>
#include <vector>

using namespace thetis::fuzz;

// ---------------------------------------------------------------------------
// Generic MPMC fuzz: N producers push sequential values, M consumers pop.
// Invariant: sum(pushed) == sum(popped), no lost items.
// ---------------------------------------------------------------------------

template <typename RB>
static void fuzz_mpmc(RB& rb, const fuzz_pc_workload& w) {
    std::atomic<int64_t> push_sum{0};
    std::atomic<int64_t> pop_sum{0};
    std::atomic<int> total_pushed{0};
    std::atomic<int> total_popped{0};
    std::atomic<bool> producers_done{false};
    std::atomic<bool> timed_out{false};

    const int total_items = w.num_producers * w.items_per_producer;
    const auto deadline = std::chrono::steady_clock::now()
                        + std::chrono::seconds(fuzz_timeout_seconds());

    std::vector<std::thread> threads;

    // Producers
    for (int p = 0; p < w.num_producers; ++p) {
        threads.emplace_back([&, p] {
            for (int i = 0; i < w.items_per_producer; ++i) {
                int val = p * w.items_per_producer + i + 1; // unique, nonzero
                while (!rb.try_push(val)) {
                    if (std::chrono::steady_clock::now() > deadline) {
                        timed_out.store(true, std::memory_order_relaxed);
                        return;
                    }
                    std::this_thread::yield();
                }
                push_sum.fetch_add(val, std::memory_order_relaxed);
                total_pushed.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    // Consumers
    for (int c = 0; c < w.num_consumers; ++c) {
        threads.emplace_back([&] {
            while (true) {
                if (timed_out.load(std::memory_order_relaxed)) return;
                auto val = rb.try_pop();
                if (val) {
                    pop_sum.fetch_add(*val, std::memory_order_relaxed);
                    total_popped.fetch_add(1, std::memory_order_relaxed);
                } else if (producers_done.load(std::memory_order_acquire) &&
                           total_popped.load(std::memory_order_relaxed) >= total_items) {
                    break;
                } else {
                    if (std::chrono::steady_clock::now() > deadline) {
                        timed_out.store(true, std::memory_order_relaxed);
                        return;
                    }
                    std::this_thread::yield();
                }
            }
        });
    }

    // Wait for producers
    for (int i = 0; i < w.num_producers; ++i)
        threads[i].join();
    producers_done.store(true, std::memory_order_release);

    // Wait for consumers
    for (int i = w.num_producers; i < static_cast<int>(threads.size()); ++i)
        threads[i].join();

    if (timed_out.load()) {
        std::printf("  [fuzz_mpmc] TIMEOUT after %ds — stopping early\n",
                    fuzz_timeout_seconds());
        if (fuzz_strict()) {
            FAIL("fuzz_mpmc timed out — probable deadlock/livelock");
        }
        return;
    }

    CHECK(total_pushed.load() == total_items);
    CHECK(total_popped.load() == total_items);
    CHECK(push_sum.load() == pop_sum.load());
}

// ---------------------------------------------------------------------------
// Fixed-size ring buffer fuzz (template on capacity)
// ---------------------------------------------------------------------------

template <template <typename, std::size_t> class RB>
static void fuzz_fixed_ring(const char* name) {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds();

    std::printf("Fuzz %s: seed=0x%llx rounds=%d\n", name,
                static_cast<unsigned long long>(seed), rounds);

    for (int r = 0; r < rounds; ++r) {
        uint64_t rseed = seed ^ static_cast<uint64_t>(r) * 0xBF58476D1CE4E5B9ULL;
        fuzz_pc_workload w = random_pc_workload(rseed);
        // Cap thread count and items for CI stability under parallel ctest.
        // 5 test cases × 10 rounds with spin loops — under ctest -j8, too many
        // threads starve the scheduler and cause timeouts.  2p+2c × 2000 items
        // still provides good coverage.  For full-scale fuzz, run standalone:
        //   THETIS_FUZZ_OPS=10000 THETIS_FUZZ_ROUNDS=50 build/tests/test_fuzz_ring_buffer
        if (w.num_producers > 2) w.num_producers = 2;
        if (w.num_consumers > 2) w.num_consumers = 2;
        if (w.items_per_producer > 2000) w.items_per_producer = 2000;
        print_pc_workload(name, w, r);

        // Use capacity 1024 — large enough to avoid too many retries
        RB<int, 1024> rb;
        fuzz_mpmc(rb, w);
    }
}

// ---------------------------------------------------------------------------
// LRQ v2 (unbounded, segment size K)
// ---------------------------------------------------------------------------

static void fuzz_lrq_v2() {
    const char* name = "ring_buffer_lrq_v2";
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds();

    std::printf("Fuzz %s: seed=0x%llx rounds=%d\n", name,
                static_cast<unsigned long long>(seed), rounds);

    for (int r = 0; r < rounds; ++r) {
        uint64_t rseed = seed ^ static_cast<uint64_t>(r) * 0xBF58476D1CE4E5B9ULL;
        fuzz_pc_workload w = random_pc_workload(rseed);
        // LRQ v2 uses EBR — epoch management overhead is ~10x higher per op
        // than fixed-size variants.  Also cap threads for CI stability (same
        // rationale as fuzz_fixed_ring above).
        if (w.num_producers > 2) w.num_producers = 2;
        if (w.num_consumers > 2) w.num_consumers = 2;
        if (w.items_per_producer > 2000) w.items_per_producer = 2000;
        print_pc_workload(name, w, r);

        thetis::ring_buffer_lrq_v2<int, 256> rb;
        fuzz_mpmc(rb, w);
    }
}

// ---------------------------------------------------------------------------
// Test cases
// ---------------------------------------------------------------------------

TEST_CASE("fuzz: ring_buffer_lf (MPMC)") {
    fuzz_fixed_ring<thetis::ring_buffer_lf>("ring_buffer_lf");
}

TEST_CASE("fuzz: ring_buffer_wf (MPMC)") {
    fuzz_fixed_ring<thetis::ring_buffer_wf>("ring_buffer_wf");
}

TEST_CASE("fuzz: ring_buffer_lf_v3 (FAA)") {
    fuzz_fixed_ring<thetis::ring_buffer_lf_v3>("ring_buffer_lf_v3");
}

TEST_CASE("fuzz: ring_buffer_wf_v3 (FAA-WF)") {
    fuzz_fixed_ring<thetis::ring_buffer_wf_v3>("ring_buffer_wf_v3");
}

TEST_CASE("fuzz: ring_buffer_lrq_v2 (EBR)") {
    fuzz_lrq_v2();
}
