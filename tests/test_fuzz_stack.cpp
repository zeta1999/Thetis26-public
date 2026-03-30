#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>
#include "support/fuzz_harness.hpp"

#include <thetis/stack_lf.hpp>
#include <thetis/stack_wf.hpp>

#include <atomic>
#include <thread>
#include <vector>

using namespace thetis::fuzz;

// ---------------------------------------------------------------------------
// Stack fuzz: N pushers push unique values, M poppers pop.
// Invariant: sum(pushed) == sum(popped), no lost items.
// ---------------------------------------------------------------------------

template <typename Stack>
static void fuzz_stack_mpmc(Stack& stk, const fuzz_pc_workload& w) {
    std::atomic<int64_t> push_sum{0};
    std::atomic<int64_t> pop_sum{0};
    std::atomic<int> total_pushed{0};
    std::atomic<int> total_popped{0};
    std::atomic<bool> pushers_done{false};

    const int total_items = w.num_producers * w.items_per_producer;

    std::vector<std::thread> threads;

    // Pushers
    for (int p = 0; p < w.num_producers; ++p) {
        threads.emplace_back([&, p] {
            for (int i = 0; i < w.items_per_producer; ++i) {
                int val = p * w.items_per_producer + i + 1;
                stk.push(val);
                push_sum.fetch_add(val, std::memory_order_relaxed);
                total_pushed.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    // Poppers
    for (int c = 0; c < w.num_consumers; ++c) {
        threads.emplace_back([&] {
            while (true) {
                auto val = stk.pop();
                if (val) {
                    pop_sum.fetch_add(*val, std::memory_order_relaxed);
                    total_popped.fetch_add(1, std::memory_order_relaxed);
                } else if (pushers_done.load(std::memory_order_acquire) &&
                           total_popped.load(std::memory_order_relaxed) >= total_items) {
                    break;
                } else {
                    std::this_thread::yield();
                }
            }
        });
    }

    // Wait for pushers
    for (int i = 0; i < w.num_producers; ++i)
        threads[i].join();
    pushers_done.store(true, std::memory_order_release);

    // Wait for poppers
    for (int i = w.num_producers; i < static_cast<int>(threads.size()); ++i)
        threads[i].join();

    CHECK(total_pushed.load() == total_items);
    CHECK(total_popped.load() == total_items);
    CHECK(push_sum.load() == pop_sum.load());
}

// ---------------------------------------------------------------------------
// Fuzz runner
// ---------------------------------------------------------------------------

template <typename Stack>
static void fuzz_stack(const char* name) {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds();

    std::printf("Fuzz %s: seed=0x%llx rounds=%d\n", name,
                static_cast<unsigned long long>(seed), rounds);

    for (int r = 0; r < rounds; ++r) {
        uint64_t rseed = seed ^ static_cast<uint64_t>(r) * 0xBF58476D1CE4E5B9ULL;
        fuzz_pc_workload w = random_pc_workload(rseed);
        print_pc_workload(name, w, r);

        Stack stk;
        fuzz_stack_mpmc(stk, w);
    }
}

// ---------------------------------------------------------------------------
// Test cases
// ---------------------------------------------------------------------------

TEST_CASE("fuzz: stack_lf (Treiber)") {
    fuzz_stack<thetis::stack_lf<int>>("stack_lf");
}

TEST_CASE("fuzz: stack_wf") {
    fuzz_stack<thetis::stack_wf<int>>("stack_wf");
}
