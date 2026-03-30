#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ring_buffer_lrq.hpp>
#include <thetis/ring_buffer_lrq_wf.hpp>
#include <thetis/ring_buffer_lf_v3.hpp>
#include <thetis/ring_buffer_wf_v3.hpp>
#include <thetis/ring_buffer_v4.hpp>
#include <thetis/ring_buffer_wf_v4.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

// Sanitizers and coverage builds are ~5-10x slower; scale workloads down.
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
// Step 2.1 — Single-segment correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_lrq: construction") {
    thetis::ring_buffer_lrq<int, 64> rb;
    CHECK(rb.empty());
    CHECK(rb.segment_capacity() == 64);
}

TEST_CASE("ring_buffer_lrq: basic push/pop FIFO") {
    thetis::ring_buffer_lrq<int, 64> rb;

    for (int i = 0; i < 10; ++i)
        CHECK(rb.try_push(i));

    for (int i = 0; i < 10; ++i) {
        auto v = rb.try_pop();
        REQUIRE(v.has_value());
        CHECK(*v == i);
    }

    CHECK(!rb.try_pop().has_value());
}

TEST_CASE("ring_buffer_lrq: fill single segment") {
    constexpr std::size_t K = 64;
    thetis::ring_buffer_lrq<int, K> rb;

    for (int i = 0; i < static_cast<int>(K); ++i)
        CHECK(rb.try_push(i));

    // Should be able to pop all K items.
    for (int i = 0; i < static_cast<int>(K); ++i) {
        auto v = rb.try_pop();
        REQUIRE(v.has_value());
        CHECK(*v == i);
    }
}

// ═══════════════════════════════════════════════════════════════════════════════
// Step 2.3/2.4 — Multi-segment push/pop
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_lrq: push past single segment capacity") {
    constexpr std::size_t K = 64;
    thetis::ring_buffer_lrq<int, K> rb;

    // Push 3 * K items — forces 3 segments.
    constexpr int N = K * 3;
    for (int i = 0; i < N; ++i) {
        // Pop some items to avoid backpressure blocking.
        if (i > 0 && i % static_cast<int>(K) == 0) {
            for (int j = 0; j < static_cast<int>(K / 2); ++j)
                rb.try_pop();
        }
        bool ok = rb.try_push(i);
        CHECK(ok);
    }
}

TEST_CASE("ring_buffer_lrq: FIFO across segment boundaries") {
    constexpr std::size_t K = 32;
    thetis::ring_buffer_lrq<int, K> rb;

    // Interleave push and pop across segment boundaries.
    std::vector<int> pushed, popped;

    for (int round = 0; round < 4; ++round) {
        for (int i = 0; i < static_cast<int>(K); ++i) {
            int val = round * static_cast<int>(K) + i;
            CHECK(rb.try_push(val));
            pushed.push_back(val);
        }
        // Pop half.
        for (int i = 0; i < static_cast<int>(K / 2); ++i) {
            auto v = rb.try_pop();
            REQUIRE(v.has_value());
            popped.push_back(*v);
        }
    }

    // Drain remaining.
    for (;;) {
        auto v = rb.try_pop();
        if (!v.has_value()) break;
        popped.push_back(*v);
    }

    CHECK(popped.size() == pushed.size());
    CHECK(popped == pushed);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Step 2.5 — Concurrent stress tests
// ═══════════════════════════════════════════════════════════════════════════════

template <typename RB>
void mpmc_stress(RB& rb, int np, int nc, int total_items) {
    int per_producer = total_items / np;
    int total = per_producer * np;
    std::atomic<int> consumed{0};
    std::vector<std::atomic<int>> pop_counts(total);
    for (auto& c : pop_counts) c.store(0, std::memory_order_relaxed);

    auto producer = [&](int base) {
        for (int i = 0; i < per_producer; ++i)
            while (!rb.try_push(static_cast<std::uint64_t>(base + i)))
                std::this_thread::yield();
    };

    auto consumer = [&] {
        while (consumed.load(std::memory_order_relaxed) < total) {
            auto v = rb.try_pop();
            if (v.has_value()) {
                int idx = static_cast<int>(*v);
                pop_counts[idx].fetch_add(1, std::memory_order_relaxed);
                consumed.fetch_add(1, std::memory_order_relaxed);
            } else {
                std::this_thread::yield();
            }
        }
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < np; ++t)
        threads.emplace_back(producer, t * per_producer);
    for (int t = 0; t < nc; ++t)
        threads.emplace_back(consumer);
    for (auto& th : threads) th.join();

    // Every item must be consumed exactly once.
    for (int i = 0; i < total; ++i)
        CHECK(pop_counts[i].load() == 1);
}

TEST_CASE("ring_buffer_lrq: MPMC 4p4c correctness") {
    thetis::ring_buffer_lrq<std::uint64_t, 1024> rb;
    mpmc_stress(rb, 4, 4, 100'000 / kSanitizerDiv);
}

TEST_CASE("ring_buffer_lrq: MPMC 8p8c correctness") {
    thetis::ring_buffer_lrq<std::uint64_t, 1024> rb;
    mpmc_stress(rb, 8, 8, 100'000 / kSanitizerDiv);
}

TEST_CASE("ring_buffer_lrq: 1p1c correctness") {
    thetis::ring_buffer_lrq<std::uint64_t, 64> rb;

    const int N = 100'000 / kSanitizerDiv;
    std::atomic<bool> done{false};
    std::vector<uint64_t> results;
    results.reserve(N);

    std::thread producer([&] {
        for (int i = 0; i < N; ++i)
            while (!rb.try_push(static_cast<uint64_t>(i)))
                std::this_thread::yield();
        done.store(true, std::memory_order_release);
    });

    std::thread consumer([&] {
        int count = 0;
        while (count < N) {
            auto v = rb.try_pop();
            if (v.has_value()) {
                results.push_back(*v);
                ++count;
            } else {
                std::this_thread::yield();
            }
        }
    });

    producer.join();
    consumer.join();

    CHECK(results.size() == N);
    for (int i = 0; i < N; ++i)
        CHECK(results[i] == static_cast<uint64_t>(i));
}

// ═══════════════════════════════════════════════════════════════════════════════
// Step 2.6 — WF variant correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_lrq_wf: basic push/pop FIFO") {
    thetis::ring_buffer_lrq_wf<int, 64> rb;

    for (int i = 0; i < 10; ++i)
        CHECK(rb.try_push(i));

    for (int i = 0; i < 10; ++i) {
        auto v = rb.try_pop();
        REQUIRE(v.has_value());
        CHECK(*v == i);
    }

    CHECK(!rb.try_pop().has_value());
}

TEST_CASE("ring_buffer_lrq_wf: MPMC 4p4c correctness") {
    thetis::ring_buffer_lrq_wf<std::uint64_t, 1024> rb;
    mpmc_stress(rb, 4, 4, 100'000 / kSanitizerDiv);
}

TEST_CASE("ring_buffer_lrq_wf: MPMC 8p8c correctness") {
    thetis::ring_buffer_lrq_wf<std::uint64_t, 1024> rb;
    mpmc_stress(rb, 8, 8, 100'000 / kSanitizerDiv);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Step 2.7 — Benchmarks
// ═══════════════════════════════════════════════════════════════════════════════

template <typename RB>
double bench_mpmc(RB& rb, int np, int nc, int total_items, const char* label,
                  const char* config) {
    int per_producer = total_items / np;
    int total = per_producer * np;
    std::atomic<int> consumed{0};

    auto producer = [&](int base) {
        for (int i = 0; i < per_producer; ++i)
            while (!rb.try_push(static_cast<std::uint64_t>(base + i)))
                std::this_thread::yield();
    };

    auto consumer = [&] {
        while (consumed.load(std::memory_order_relaxed) < total) {
            if (rb.try_pop().has_value())
                consumed.fetch_add(1, std::memory_order_relaxed);
            else
                std::this_thread::yield();
        }
    };

    auto t0 = std::chrono::high_resolution_clock::now();

    std::vector<std::thread> threads;
    for (int t = 0; t < np; ++t)
        threads.emplace_back(producer, t * per_producer);
    for (int t = 0; t < nc; ++t)
        threads.emplace_back(consumer);
    for (auto& th : threads) th.join();

    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double mops = total / 1000.0 / ms;
    std::printf("  [%-8s %-16s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                config, label, total, ms, mops);
    return mops;
}

template <typename RB>
double bench_spsc(RB& rb, int total_items, const char* label) {
    auto t0 = std::chrono::high_resolution_clock::now();

    std::thread producer([&] {
        for (int i = 0; i < total_items; ++i)
            while (!rb.try_push(static_cast<std::uint64_t>(i)))
                std::this_thread::yield();
    });

    std::thread consumer([&] {
        int count = 0;
        while (count < total_items) {
            if (rb.try_pop().has_value())
                ++count;
            else
                std::this_thread::yield();
        }
    });

    producer.join();
    consumer.join();

    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double mops = total_items / 1000.0 / ms;
    std::printf("  [SPSC     %-16s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                label, total_items, ms, mops);
    return mops;
}

TEST_CASE("ring_buffer_lrq: scaling comparison" * doctest::skip()) {
    // 20K ops keeps the 22-benchmark suite under the 300s CTest timeout
    // under ctest -j8 contention (8p8c = 16 threads competing for 8 cores
    // that are already shared with ~7 other test processes).
    // For full-scale results (1M ops), run the test standalone:
    //   build/tests/test_ring_buffer_lrq -tc="*scaling*"
    const int kTotal = 20'000 / kSanitizerDiv;

    // ── SPSC ────────────────────────────────────────────────────────────
    std::printf("\n  === SPSC 1p1c ===\n");
    {
        auto rb = std::make_unique<thetis::ring_buffer_lf_v3<uint64_t, 1024>>();
        bench_spsc(*rb, kTotal, "LF v3");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_v4<uint64_t, 1024>>();
        bench_spsc(*rb, kTotal, "LF v4 hybrid");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq<uint64_t, 1024>>();
        bench_spsc(*rb, kTotal, "LRQ K=1024");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq<uint64_t, 4096>>();
        bench_spsc(*rb, kTotal, "LRQ K=4096");
    }

    // ── 4p4c ────────────────────────────────────────────────────────────
    std::printf("\n  === MPMC 4p4c ===\n");
    {
        auto rb = std::make_unique<thetis::ring_buffer_lf_v3<uint64_t, 1024>>();
        bench_mpmc(*rb, 4, 4, kTotal, "LF v3", "4p4c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_wf_v3<uint64_t, 1024>>();
        bench_mpmc(*rb, 4, 4, kTotal, "WF v3", "4p4c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_v4<uint64_t, 1024>>();
        bench_mpmc(*rb, 4, 4, kTotal, "LF v4 hybrid", "4p4c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq<uint64_t, 1024>>();
        bench_mpmc(*rb, 4, 4, kTotal, "LRQ K=1024", "4p4c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq<uint64_t, 4096>>();
        bench_mpmc(*rb, 4, 4, kTotal, "LRQ K=4096", "4p4c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq_wf<uint64_t, 1024>>();
        bench_mpmc(*rb, 4, 4, kTotal, "LRQ WF K=1024", "4p4c");
    }

    // ── 8p8c ────────────────────────────────────────────────────────────
    std::printf("\n  === MPMC 8p8c ===\n");
    {
        auto rb = std::make_unique<thetis::ring_buffer_lf_v3<uint64_t, 1024>>();
        bench_mpmc(*rb, 8, 8, kTotal, "LF v3", "8p8c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_wf_v3<uint64_t, 1024>>();
        bench_mpmc(*rb, 8, 8, kTotal, "WF v3", "8p8c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_v4<uint64_t, 1024>>();
        bench_mpmc(*rb, 8, 8, kTotal, "LF v4 hybrid", "8p8c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq<uint64_t, 1024>>();
        bench_mpmc(*rb, 8, 8, kTotal, "LRQ K=1024", "8p8c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq<uint64_t, 4096>>();
        bench_mpmc(*rb, 8, 8, kTotal, "LRQ K=4096", "8p8c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq_wf<uint64_t, 1024>>();
        bench_mpmc(*rb, 8, 8, kTotal, "LRQ WF K=1024", "8p8c");
    }

    // ── Segment capacity sweep (8p8c) ───────────────────────────────────
    std::printf("\n  === Segment capacity sweep (8p8c) ===\n");
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq<uint64_t, 256>>();
        bench_mpmc(*rb, 8, 8, kTotal, "LRQ K=256", "8p8c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq<uint64_t, 512>>();
        bench_mpmc(*rb, 8, 8, kTotal, "LRQ K=512", "8p8c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq<uint64_t, 1024>>();
        bench_mpmc(*rb, 8, 8, kTotal, "LRQ K=1024", "8p8c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq<uint64_t, 4096>>();
        bench_mpmc(*rb, 8, 8, kTotal, "LRQ K=4096", "8p8c");
    }
    {
        auto rb = std::make_unique<thetis::ring_buffer_lrq<uint64_t, 16384>>();
        bench_mpmc(*rb, 8, 8, kTotal, "LRQ K=16384", "8p8c");
    }
}
