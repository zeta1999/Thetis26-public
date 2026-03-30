#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ring_buffer_lf_v2.hpp>
#include <thetis/ring_buffer_wf_v2.hpp>
#include <thetis/ring_buffer_lf_v3.hpp>
#include <thetis/ring_buffer_wf_v3.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

// Sanitizers and coverage builds are ~5-10x slower; scale workloads down
// to stay within CTest timeout.  Debug (-O0) without NDEBUG catches coverage.
#if !defined(__has_feature)
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || \
    (defined(__has_feature) && (__has_feature(address_sanitizer) || __has_feature(thread_sanitizer))) || \
    !defined(NDEBUG)
static constexpr int kSanitizerDiv = 5;
#elif defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
// BSD CI runs under QEMU emulation — ~5-10x slower than native.
// Ring buffer scaling sweeps many thread counts × 4 variants → needs 10x reduction.
static constexpr int kSanitizerDiv = 10;
#else
static constexpr int kSanitizerDiv = 1;
#endif

// ═══════════════════════════════════════════════════════════════════════════════
// Ring buffer large-capacity scaling: 64K, 256K, 1M slots
// ═══════════════════════════════════════════════════════════════════════════════
//
// v2 (128B-aligned) vs v3 (FAA + generation flags):
//
//   v2 uses per-slot CAS like v1 but with cache-line alignment to eliminate
//   false sharing. Good for SPSC; MPMC still bottlenecks on head/tail CAS.
//
//   v3 replaces head/tail CAS with fetch_add (FAA), which is hardware-
//   arbitrated and never fails — no retries. Each slot has a generation
//   counter to handle wrap-around. This is the key to MPMC scaling:
//     4p4c: ~11M (v3) vs ~7M (v1/v2) — 57% improvement
//     8p8c: v3 sustains 11.5M on 9950X3D while v1/v2 collapse
//
// WF variants add Kogan-Petrank helping on top: ~10% overhead vs LF.
//
// Larger capacity = fewer wrap-around collisions = better throughput.

template <typename RB>
double bench_mpmc(RB& rb, int np, int nc, int total_items, const char* label) {
    int per_producer = total_items / np;
    int total = per_producer * np;
    std::atomic<int> consumed{0};

    auto producer = [&](int base) {
        for (int i = 0; i < per_producer; ++i)
            while (!rb.try_push(static_cast<std::uint64_t>(base + i))) {}
    };

    auto consumer = [&] {
        while (consumed.load(std::memory_order_relaxed) < total) {
            if (rb.try_pop().has_value())
                consumed.fetch_add(1, std::memory_order_relaxed);
        }
    };

    auto t0 = std::chrono::high_resolution_clock::now();

    std::vector<std::thread> threads;
    for (int t = 0; t < np; ++t)
        threads.emplace_back(producer, t * per_producer);
    for (int t = 0; t < nc; ++t)
        threads.emplace_back(consumer);
    for (auto& th : threads)
        th.join();

    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double mops = total / 1000.0 / ms;
    std::printf("  [%-10s %-14s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                label, "", total, ms, mops);
    return mops;
}

// Templated so each capacity is a compile-time constant.
template <std::size_t Cap>
void run_ring_scaling(const char* cap_label) {
    const int kTotal = 1'000'000 / kSanitizerDiv;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;

    std::printf("  --- Ring buffer %s (4p4c, 1M ops) ---\n", cap_label);

    auto lf_v2 = std::make_unique<thetis::ring_buffer_lf_v2<std::uint64_t, Cap>>();
    auto wf_v2 = std::make_unique<thetis::ring_buffer_wf_v2<std::uint64_t, Cap>>();
    auto lf_v3 = std::make_unique<thetis::ring_buffer_lf_v3<std::uint64_t, Cap>>();
    auto wf_v3 = std::make_unique<thetis::ring_buffer_wf_v3<std::uint64_t, Cap>>();

    bench_mpmc(*lf_v2, kProducers, kConsumers, kTotal, "LF v2");
    bench_mpmc(*wf_v2, kProducers, kConsumers, kTotal, "WF v2");
    bench_mpmc(*lf_v3, kProducers, kConsumers, kTotal, "LF v3");
    bench_mpmc(*wf_v3, kProducers, kConsumers, kTotal, "WF v3");
    std::printf("\n");
}

// BSD/QEMU: MPMC scaling with 4 variants × 3 capacities + thread sweep
// exceeds the 300s CTest timeout even with kSanitizerDiv=10.  Skip.
#if defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
#define THETIS_SKIP_SCALING true
#else
#define THETIS_SKIP_SCALING false
#endif

TEST_CASE("ring_buffer_scaling: 64K capacity" * doctest::skip(THETIS_SKIP_SCALING)) {
    run_ring_scaling<65536>("64K");
}

TEST_CASE("ring_buffer_scaling: 256K capacity" * doctest::skip(THETIS_SKIP_SCALING)) {
    run_ring_scaling<262144>("256K");
}

TEST_CASE("ring_buffer_scaling: 1M capacity" * doctest::skip(THETIS_SKIP_SCALING)) {
    run_ring_scaling<1048576>("1M");
}

// ═══════════════════════════════════════════════════════════════════════════════
// Ring buffer thread scaling: NpNc at 256K capacity, 1M ops
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_scaling: thread count 1–16" * doctest::skip(THETIS_SKIP_SCALING)) {
    constexpr std::size_t kCap = 262144;
    const int kTotal = 1'000'000 / kSanitizerDiv;

    std::printf("  --- Ring buffer 256K thread scaling (1M ops) ---\n");
    for (int np : {1, 2, 4, 8, 16}) {
        int nc = np;
        char label[64];

        auto lf_v3 = std::make_unique<thetis::ring_buffer_lf_v3<std::uint64_t, kCap>>();
        std::snprintf(label, sizeof(label), "LF v3 %dp%dc", np, nc);
        bench_mpmc(*lf_v3, np, nc, kTotal, label);

        auto wf_v3 = std::make_unique<thetis::ring_buffer_wf_v3<std::uint64_t, kCap>>();
        std::snprintf(label, sizeof(label), "WF v3 %dp%dc", np, nc);
        bench_mpmc(*wf_v3, np, nc, kTotal, label);

        std::printf("\n");
    }
}
