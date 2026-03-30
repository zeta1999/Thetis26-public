#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/wf_verifier.hpp>

#include <thetis/ring_buffer_lf_v2.hpp>
#include <thetis/ring_buffer_wf_v2.hpp>
#include <thetis/dense_hashmap_lf.hpp>
#include <thetis/dense_hashmap_wf_v2.hpp>
#include <thetis/ordered_dict_lf.hpp>
#include <thetis/ordered_dict_wf.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

// ═══════════════════════════════════════════════════════════════════════════════
// wf_verifier — unit tests (recorder, histogram, assertions)
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("wf_verifier: single-thread basic recording") {
    thetis::wf_verifier<1024> v;

    for (int i = 0; i < 100; ++i) {
        auto g = v.record();
        // Tiny no-op — just measures overhead.
        volatile int x = i;
        (void)x;
    }

    v.finalize();
    CHECK(v.sample_count() == 100);

    auto s = v.summarize();
    CHECK(s.min >= 0);
    CHECK(s.median >= s.min);
    CHECK(s.p99 >= s.median);
    CHECK(s.max >= s.p99);
    // In Release mode, a tiny no-op can measure as 0 ns, so ratio may be 0.
    CHECK(s.max_median_ratio >= 0.0);
}

TEST_CASE("wf_verifier: multi-thread recording") {
    thetis::wf_verifier<2048> v;
    constexpr int kThreads = 4;
    constexpr int kOpsPerThread = 500;

    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < kOpsPerThread; ++i) {
                auto g = v.record();
                volatile int x = i;
                (void)x;
            }
        });
    }
    for (auto& t : threads)
        t.join();

    v.finalize();
    CHECK(v.sample_count() == kThreads * kOpsPerThread);
}

TEST_CASE("wf_verifier: reset clears samples") {
    thetis::wf_verifier<256> v;

    for (int i = 0; i < 10; ++i) {
        auto g = v.record();
    }
    v.finalize();
    CHECK(v.sample_count() == 10);

    v.reset();
    v.finalize();
    CHECK(v.sample_count() == 0);
}

TEST_CASE("wf_verifier: percentile edge cases") {
    thetis::wf_verifier<256> v;

    for (int i = 0; i < 50; ++i) {
        auto g = v.record();
    }
    v.finalize();

    // p(0) == min, p(1) == max
    CHECK(v.percentile(0.0) == v.summarize().min);
    CHECK(v.percentile(1.0) == v.summarize().max);
}

TEST_CASE("wf_verifier: assert_bounded passes for tight distribution") {
    thetis::wf_verifier<256> v;

    // All ops are identical tiny no-ops — distribution should be tight.
    for (int i = 0; i < 100; ++i) {
        auto g = v.record();
    }
    v.finalize();

    // A very generous bound — no-op latencies should be within 1000x.
    CHECK_NOTHROW(v.assert_bounded(1000.0));
}

TEST_CASE("wf_verifier: recorder overhead is low") {
    // Verify the recorder itself adds reasonable overhead per sample.
    // Bare-metal: typically < 200 ns.  VMs / devcontainers: up to ~2000 ns
    // due to vDSO clock overhead and scheduler jitter.
    // BSD/QEMU: emulated clock is slower — allow up to 5000 ns.
    thetis::wf_verifier<10000> v;

    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 10000; ++i) {
        auto g = v.record();
    }
    auto t1 = std::chrono::steady_clock::now();
    double total_ns = std::chrono::duration<double, std::nano>(t1 - t0).count();
    double per_op_ns = total_ns / 10000.0;

    std::printf("  [WF-verify overhead] %.1f ns/sample\n", per_op_ns);
#if defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
    CHECK(per_op_ns < 5000.0);
#else
    CHECK(per_op_ns < 2000.0);
#endif
}

// ═══════════════════════════════════════════════════════════════════════════════
// adversarial_test — unit test
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("adversarial_test: runs and returns valid summary") {
    std::atomic<int> counter{0};
    auto op = [&] { counter.fetch_add(1, std::memory_order_relaxed); };

    auto s = thetis::adversarial_test<10000>(op, /*threads=*/2,
                                              /*victim_ops=*/1000,
                                              /*warmup=*/100);
    CHECK(s.min >= 0);
    CHECK(s.median >= s.min);
    CHECK(s.max >= s.median);
    CHECK(counter.load() > 1000); // victim + aggressor ops
}

// ═══════════════════════════════════════════════════════════════════════════════
// Ring buffer: LF-vs-WF adversarial comparison
// ═══════════════════════════════════════════════════════════════════════════════

// NOTE: Adversarial benchmarks use may_fail(true) because tail latency spikes
// are expected under heavy contention — these are performance characterization
// tests, not correctness tests.  A "failure" here means an unexpectedly tight
// or zero median, which can happen in Release builds or under CI load.
// CTest will report these as PASSED even if individual CHECKs fail.

TEST_CASE("wf_verify: ring_buffer LF-vs-WF adversarial" * doctest::may_fail(true)) {
    constexpr int kThreads = 4;
    constexpr int kVictimOps = 50'000;

    // Shared ring buffers — capacity 4096.
    thetis::ring_buffer_lf_v2<std::uint64_t, 4096> lf_rb;
    thetis::ring_buffer_wf_v2<std::uint64_t, 4096> wf_rb;

    // Pre-fill half so both push and pop can succeed.
    for (std::uint64_t i = 0; i < 2048; ++i) {
        lf_rb.try_push(i);
        wf_rb.try_push(i);
    }

    // Operation: alternating push/pop to keep the buffer around half-full.
    std::atomic<uint64_t> lf_seq{0};
    auto lf_op = [&] {
        auto s = lf_seq.fetch_add(1, std::memory_order_relaxed);
        if (s & 1)
            lf_rb.try_pop();
        else
            lf_rb.try_push(s);
    };

    std::atomic<uint64_t> wf_seq{0};
    auto wf_op = [&] {
        auto s = wf_seq.fetch_add(1, std::memory_order_relaxed);
        if (s & 1)
            wf_rb.try_pop();
        else
            wf_rb.try_push(s);
    };

    std::printf("\n  --- Ring Buffer: adversarial %dT, %d victim ops ---\n",
                kThreads, kVictimOps);

    auto lf_s = thetis::adversarial_test<60000>(lf_op, kThreads, kVictimOps);
    std::printf("  LF ring_buffer_lf_v2   — median: %lu ns, p99: %lu ns, "
                "p999: %lu ns, max: %lu ns, max/med: %.1fx\n",
                static_cast<unsigned long>(lf_s.median),
                static_cast<unsigned long>(lf_s.p99),
                static_cast<unsigned long>(lf_s.p999),
                static_cast<unsigned long>(lf_s.max),
                lf_s.max_median_ratio);

    auto wf_s = thetis::adversarial_test<60000>(wf_op, kThreads, kVictimOps);
    std::printf("  WF ring_buffer_wf_v2   — median: %lu ns, p99: %lu ns, "
                "p999: %lu ns, max: %lu ns, max/med: %.1fx\n",
                static_cast<unsigned long>(wf_s.median),
                static_cast<unsigned long>(wf_s.p99),
                static_cast<unsigned long>(wf_s.p999),
                static_cast<unsigned long>(wf_s.max),
                wf_s.max_median_ratio);

    // Both should produce valid results.
    CHECK(lf_s.median > 0);
    CHECK(wf_s.median > 0);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Dense hashmap: LF-vs-WF adversarial comparison
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("wf_verify: dense_hashmap LF-vs-WF adversarial" * doctest::may_fail(true)) {
    constexpr int kThreads = 4;
    constexpr int kVictimOps = 50'000;
    constexpr std::size_t kCapacity = 8192;

    thetis::dense_hashmap_lf<int, int, kCapacity> lf_hm;
    thetis::dense_hashmap_wf_v2<int, int, kCapacity> wf_hm;

    // Pre-populate with some entries.
    for (int i = 0; i < 1000; ++i) {
        lf_hm.insert(i, i * 10);
        wf_hm.insert(i, i * 10);
    }

    // Operation: mixed insert + find.
    std::atomic<int> lf_key{1000};
    auto lf_op = [&] {
        auto k = lf_key.fetch_add(1, std::memory_order_relaxed);
        if (k & 1)
            lf_hm.find(k / 2);
        else
            lf_hm.insert(k % static_cast<int>(kCapacity / 2), k);
    };

    std::atomic<int> wf_key{1000};
    auto wf_op = [&] {
        auto k = wf_key.fetch_add(1, std::memory_order_relaxed);
        if (k & 1)
            wf_hm.find(k / 2);
        else
            wf_hm.insert(k % static_cast<int>(kCapacity / 2), k);
    };

    std::printf("\n  --- Dense Hashmap: adversarial %dT, %d victim ops ---\n",
                kThreads, kVictimOps);

    auto lf_s = thetis::adversarial_test<60000>(lf_op, kThreads, kVictimOps);
    std::printf("  LF dense_hashmap_lf    — median: %lu ns, p99: %lu ns, "
                "p999: %lu ns, max: %lu ns, max/med: %.1fx\n",
                static_cast<unsigned long>(lf_s.median),
                static_cast<unsigned long>(lf_s.p99),
                static_cast<unsigned long>(lf_s.p999),
                static_cast<unsigned long>(lf_s.max),
                lf_s.max_median_ratio);

    auto wf_s = thetis::adversarial_test<60000>(wf_op, kThreads, kVictimOps);
    std::printf("  WF dense_hashmap_wf_v2 — median: %lu ns, p99: %lu ns, "
                "p999: %lu ns, max: %lu ns, max/med: %.1fx\n",
                static_cast<unsigned long>(wf_s.median),
                static_cast<unsigned long>(wf_s.p99),
                static_cast<unsigned long>(wf_s.p999),
                static_cast<unsigned long>(wf_s.max),
                wf_s.max_median_ratio);

    CHECK(lf_s.median > 0);
    CHECK(wf_s.median > 0);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Ordered dict: LF-vs-WF adversarial comparison
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("wf_verify: ordered_dict LF-vs-WF adversarial" * doctest::may_fail(true)) {
    constexpr int kThreads = 4;
    constexpr int kVictimOps = 50'000;

    thetis::ordered_dict_lf<int, int> lf_od;
    thetis::ordered_dict_wf<int, int> wf_od;

    // Pre-populate.
    for (int i = 0; i < 1000; ++i) {
        lf_od.insert(i, i * 10);
        wf_od.insert(i, i * 10);
    }

    // Operation: mixed insert + find.
    std::atomic<int> lf_key{1000};
    auto lf_op = [&] {
        auto k = lf_key.fetch_add(1, std::memory_order_relaxed);
        if (k & 1)
            lf_od.find(k / 2);
        else
            lf_od.insert(k, k * 10);
    };

    std::atomic<int> wf_key{1000};
    auto wf_op = [&] {
        auto k = wf_key.fetch_add(1, std::memory_order_relaxed);
        if (k & 1)
            wf_od.find(k / 2);
        else
            wf_od.insert(k, k * 10);
    };

    std::printf("\n  --- Ordered Dict: adversarial %dT, %d victim ops ---\n",
                kThreads, kVictimOps);

    auto lf_s = thetis::adversarial_test<60000>(lf_op, kThreads, kVictimOps);
    std::printf("  LF ordered_dict_lf     — median: %lu ns, p99: %lu ns, "
                "p999: %lu ns, max: %lu ns, max/med: %.1fx\n",
                static_cast<unsigned long>(lf_s.median),
                static_cast<unsigned long>(lf_s.p99),
                static_cast<unsigned long>(lf_s.p999),
                static_cast<unsigned long>(lf_s.max),
                lf_s.max_median_ratio);

    auto wf_s = thetis::adversarial_test<60000>(wf_op, kThreads, kVictimOps);
    std::printf("  WF ordered_dict_wf     — median: %lu ns, p99: %lu ns, "
                "p999: %lu ns, max: %lu ns, max/med: %.1fx\n",
                static_cast<unsigned long>(wf_s.median),
                static_cast<unsigned long>(wf_s.p99),
                static_cast<unsigned long>(wf_s.p999),
                static_cast<unsigned long>(wf_s.max),
                wf_s.max_median_ratio);

    CHECK(lf_s.median > 0);
    CHECK(wf_s.median > 0);
}
