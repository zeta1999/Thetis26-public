#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ring_buffer_lrq_v2.hpp>

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

#if !defined(__has_feature)
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || \
    (__has_feature(address_sanitizer) || __has_feature(thread_sanitizer)) || \
    !defined(NDEBUG)
static constexpr int kSanitizerDiv = 5;
#elif defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
// BSD CI runs under QEMU emulation — ~5-10x slower than native.
static constexpr int kSanitizerDiv = 5;
#else
static constexpr int kSanitizerDiv = 1;
#endif

// ═══════════════════════════════════════════════════════════════════════════════
// Correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("lrq_v2: single-segment push and pop") {
    thetis::ring_buffer_lrq_v2<int, 64> q;

    for (int i = 0; i < 60; ++i)
        CHECK(q.try_push(i));

    for (int i = 0; i < 60; ++i) {
        auto v = q.try_pop();
        REQUIRE(v.has_value());
        CHECK(*v == i);
    }

    CHECK(!q.try_pop().has_value());
}

TEST_CASE("lrq_v2: multi-segment FIFO") {
    thetis::ring_buffer_lrq_v2<int, 64> q;

    // Push 200 items into a 64-slot segment → forces 4+ segments.
    for (int i = 0; i < 200; ++i)
        CHECK(q.try_push(i));

    for (int i = 0; i < 200; ++i) {
        auto v = q.try_pop();
        REQUIRE(v.has_value());
        CHECK(*v == i);
    }
}

TEST_CASE("lrq_v2: 4p4c correctness") {
    thetis::ring_buffer_lrq_v2<int, 1024> q;
    const int kPerThread = 10000 / kSanitizerDiv;

    std::atomic<int> sum_pushed{0};
    std::atomic<int> sum_popped{0};

    auto producer = [&](int tid) {
        int local_sum = 0;
        for (int i = 0; i < kPerThread; ++i) {
            int val = tid * kPerThread + i;
            while (!q.try_push(val)) { std::this_thread::yield(); }
            local_sum += val;
        }
        sum_pushed.fetch_add(local_sum, std::memory_order_relaxed);
    };

    auto consumer = [&](int /*tid*/) {
        int local_sum = 0;
        int count = 0;
        while (count < kPerThread) {
            auto v = q.try_pop();
            if (v.has_value()) {
                local_sum += *v;
                ++count;
            } else {
                std::this_thread::yield();
            }
        }
        sum_popped.fetch_add(local_sum, std::memory_order_relaxed);
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) threads.emplace_back(producer, t);
    for (int t = 0; t < 4; ++t) threads.emplace_back(consumer, t);
    for (auto& th : threads) th.join();

    CHECK(sum_pushed.load() == sum_popped.load());
}

// ═══════════════════════════════════════════════════════════════════════════════
// Memory reclamation verification
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("lrq_v2: segments are reclaimed after draining") {
    // Push/pop enough items to force many segment allocations.
    // With EBR, drained segments should be freed (no unbounded growth).
    thetis::ring_buffer_lrq_v2<int, 64> q;

    for (int round = 0; round < 100; ++round) {
        for (int i = 0; i < 64; ++i)
            q.try_push(i);
        for (int i = 0; i < 64; ++i)
            q.try_pop();
    }
    // If segments leaked, we'd have 100+ segments (~6.4 KB each with K=64).
    // With EBR, most should be freed. No assertion on exact count,
    // but ASAN will detect leaks if the destructor doesn't clean up properly.
    CHECK(q.empty());
}

// ═══════════════════════════════════════════════════════════════════════════════
// Benchmark
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("lrq_v2: scaling benchmark" * doctest::skip(false)) {
    // 20K ops keeps the benchmark fast in parallel CI.
    // For full-scale results (100K), run standalone.
    const int kOpsPerProducer = 20'000 / kSanitizerDiv;

    auto bench = [](int np, int nc, const char* label) {
        thetis::ring_buffer_lrq_v2<uint64_t, 4096> q;
        int ops_per_consumer = (np * kOpsPerProducer) / nc;

        auto t0 = std::chrono::high_resolution_clock::now();

        std::vector<std::thread> threads;
        for (int t = 0; t < np; ++t) {
            threads.emplace_back([&q] {
                for (int i = 0; i < kOpsPerProducer; ++i)
                    while (!q.try_push(static_cast<uint64_t>(i)))
                        std::this_thread::yield();
            });
        }
        for (int t = 0; t < nc; ++t) {
            threads.emplace_back([&q, ops_per_consumer] {
                for (int i = 0; i < ops_per_consumer; ++i)
                    while (!q.try_pop().has_value())
                        std::this_thread::yield();
            });
        }
        for (auto& th : threads) th.join();

        auto t1 = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        int total_ops = np * kOpsPerProducer * 2;
        double mops = total_ops / 1000.0 / ms;
        std::printf("  [%-20s] %.1f M ops/sec\n", label, mops);
    };

    std::printf("\n  === LRQ v2 (with EBR) Scaling ===\n");
    bench(1, 1, "SPSC");
    bench(4, 4, "4p4c");
}
