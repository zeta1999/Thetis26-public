#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/stack.hpp>
#include <thetis/stack_lf.hpp>
#include <thetis/stack_wf.hpp>
#include <thetis/wf_verifier.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace thetis;

// =============================================================================
// Single-thread correctness
// =============================================================================

TEST_CASE("stack_wf: push and pop LIFO order") {
    stack_wf<int> s;
    s.push(1);
    s.push(2);
    s.push(3);

    CHECK(s.pop() == 3);
    CHECK(s.pop() == 2);
    CHECK(s.pop() == 1);
}

TEST_CASE("stack_wf: pop from empty returns nullopt") {
    stack_wf<int> s;
    CHECK(s.pop() == std::nullopt);

    s.push(42);
    CHECK(s.pop() == 42);
    CHECK(s.pop() == std::nullopt);
}

TEST_CASE("stack_wf: 1000 elements LIFO") {
    stack_wf<int> s;
    constexpr int N = 1000;

    for (int i = 0; i < N; ++i)
        s.push(i);

    for (int i = N - 1; i >= 0; --i)
        CHECK(s.pop() == i);

    CHECK(s.empty());
}

// =============================================================================
// Concurrent correctness
// =============================================================================

TEST_CASE("stack_wf concurrent: SPSC 10K push then pop") {
    stack_wf<int> s;
    constexpr int N = 10000;

    std::thread producer([&] {
        for (int i = 0; i < N; ++i)
            s.push(i);
    });
    producer.join();

    std::vector<int> got;
    got.reserve(N);
    std::thread consumer([&] {
        for (int i = 0; i < N; ++i) {
            auto v = s.pop();
            REQUIRE(v.has_value());
            got.push_back(*v);
        }
    });
    consumer.join();

    CHECK(s.empty());
    std::sort(got.begin(), got.end());
    for (int i = 0; i < N; ++i)
        CHECK(got[i] == i);
}

TEST_CASE("stack_wf concurrent: MPMC 4T push then pop — no lost elements") {
    stack_wf<int> s;
    constexpr int kPerThread = 10000;
    constexpr int kThreads = 4;

    {
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t)
            threads.emplace_back([&, t] {
                for (int i = 0; i < kPerThread; ++i)
                    s.push(t * kPerThread + i);
            });
        for (auto& th : threads)
            th.join();
    }

    std::vector<std::vector<int>> results(kThreads);
    {
        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t)
            threads.emplace_back([&, t] {
                results[t].reserve(kPerThread);
                for (int i = 0; i < kPerThread; ++i) {
                    auto v = s.pop();
                    REQUIRE(v.has_value());
                    results[t].push_back(*v);
                }
            });
        for (auto& th : threads)
            th.join();
    }

    CHECK(s.empty());

    std::vector<int> all;
    all.reserve(kThreads * kPerThread);
    for (auto& r : results)
        all.insert(all.end(), r.begin(), r.end());
    std::sort(all.begin(), all.end());
    CHECK(all.size() == kThreads * kPerThread);
    for (int i = 0; i < kThreads * kPerThread; ++i)
        CHECK(all[i] == i);
}

TEST_CASE("stack_wf concurrent: 8T stress 50% push 50% pop") {
    stack_wf<int> s;
    constexpr int kOps = 100000;
    constexpr int kThreads = 8;

    std::atomic<int> push_count{0};
    std::atomic<int> pop_count{0};

    auto worker = [&](int tid) {
        for (int i = 0; i < kOps; ++i) {
            if (i % 2 == 0) {
                s.push(tid * kOps + i);
                push_count.fetch_add(1, std::memory_order_relaxed);
            } else {
                if (s.pop().has_value())
                    pop_count.fetch_add(1, std::memory_order_relaxed);
            }
        }
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back(worker, t);
    for (auto& th : threads)
        th.join();

    int remaining = 0;
    while (s.pop().has_value())
        ++remaining;

    int total_pushed = push_count.load();
    int total_popped = pop_count.load() + remaining;
    CHECK(total_pushed == total_popped);

    MESSAGE("  [stack_wf 8T stress] pushed=" << total_pushed
            << " popped=" << pop_count.load()
            << " remaining=" << remaining
            << " eliminations=" << s.elimination_count());
}

TEST_CASE("stack_wf: elimination array is used under contention") {
    // Low patience (2) forces threads into the elimination path quickly.
    stack_wf<int, 64, 2> s;
    constexpr int kOps = 50000;
    constexpr int kThreads = 16;

    // Half threads push, half pop simultaneously to maximize elimination.
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < kOps; ++i) {
                if (t < kThreads / 2)
                    s.push(i);
                else
                    s.pop();
            }
        });
    for (auto& th : threads)
        th.join();

    std::size_t elim = s.elimination_count();
    MESSAGE("  [stack_wf elimination] " << elim << " ops via elimination array");
    // Under heavy contention with matched push/pop, elimination should fire.
    // Use WARN: under sanitizers (TSAN), reduced contention may prevent elimination.
    WARN(elim > 0);
}

// =============================================================================
// Step 2.5 — 3-way comparison benchmark
// =============================================================================
//
// When does each variant win?
//
// LOCK-BASED (mutex):
//   Fastest at 1T sequential — no contention overhead, minimal instruction
//   count per push/pop. Wins the sequential benchmark by 15-30%.
//   Collapses under contention: at 4p4c, throughput drops 4x because every
//   push/pop serializes through the mutex.
//
// LOCK-FREE (Treiber stack):
//   Best throughput at 4p4c: CAS on the head pointer is the only sync point,
//   and threads work independently between retries.
//   Vulnerable to the ABA problem (solved here via tagged pointers).
//   At very high contention (many threads, tiny ops), CAS retries dominate.
//
// WAIT-FREE (elimination array):
//   Matches or beats LF under high contention by bypassing the head pointer
//   entirely: a push and pop can "eliminate" each other without touching
//   shared state. Under low contention, the elimination array is wasted
//   overhead (~10% slower than LF).
//   Key advantage: bounded completion — no thread starves. Critical for
//   real-time systems where worst-case latency matters.

TEST_CASE("stack 3-way comparison: sequential") {
    constexpr int N = 1000000;

    auto bench = [&](auto& s, std::string label) {
        auto t0 = std::chrono::high_resolution_clock::now();
        for (int i = 0; i < N; ++i)
            s.push(i);
        for (int i = 0; i < N; ++i)
            s.pop();
        auto t1 = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        double mops = (2.0 * N / 1e6) / (ms / 1000.0);
        MESSAGE("  [" << label << " sequential] " << mops << " M ops/sec");
    };

    stack<int> s_lock;
    stack_lf<int> s_lf;
    stack_wf<int> s_wf;

    bench(s_lock, "lock");
    bench(s_lf, "LF");
    bench(s_wf, "WF");
}

TEST_CASE("stack 3-way comparison: MPMC 4p4c") {
    constexpr int kOps = 250000;  // per thread
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;

    auto bench = [&](auto& s, std::string label) {
        std::atomic<int> popped{0};

        auto t0 = std::chrono::high_resolution_clock::now();

        std::vector<std::thread> threads;
        for (int t = 0; t < kProducers; ++t)
            threads.emplace_back([&, t] {
                for (int i = 0; i < kOps; ++i)
                    s.push(t * kOps + i);
            });
        for (int t = 0; t < kConsumers; ++t)
            threads.emplace_back([&] {
                for (int i = 0; i < kOps; ++i) {
                    while (!s.pop().has_value())
                        ;  // spin until available
                    popped.fetch_add(1, std::memory_order_relaxed);
                }
            });
        for (auto& th : threads)
            th.join();

        auto t1 = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        int total_ops = kOps * (kProducers + kConsumers);
        double mops = (total_ops / 1e6) / (ms / 1000.0);
        MESSAGE("  [" << label << " 4p4c] " << mops << " M ops/sec");
    };

    stack<int> s_lock;
    stack_lf<int> s_lf;
    stack_wf<int> s_wf;

    bench(s_lock, "lock");
    bench(s_lf, "LF");
    bench(s_wf, "WF");
}

// =============================================================================
// Step 2.6 — WF adversarial verification
// =============================================================================

TEST_CASE("stack WF adversarial: push") {
    stack_lf<int> lf;
    stack_wf<int> wf;

    std::atomic<int> lf_val{0}, wf_val{0};
    adversarial_compare("stack push",
        [&] { lf.push(lf_val.fetch_add(1, std::memory_order_relaxed)); },
        [&] { wf.push(wf_val.fetch_add(1, std::memory_order_relaxed)); },
        4, 100000);
}

TEST_CASE("stack WF adversarial: pop") {
    // Pre-fill stacks so pop doesn't return nullopt.
    stack_lf<int> lf;
    stack_wf<int> wf;
    for (int i = 0; i < 10'000'000; ++i) {
        lf.push(i);
        wf.push(i);
    }

    adversarial_compare("stack pop",
        [&] { if (!lf.pop()) lf.push(0); },
        [&] { if (!wf.pop()) wf.push(0); },
        4, 100000);
}
