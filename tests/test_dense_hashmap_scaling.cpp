#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/dense_hashmap.hpp>
#include <thetis/dense_hashmap_lf.hpp>
#include <thetis/dense_hashmap_wf_v2.hpp>
#include <thetis/dense_hashmap_wf_v3.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

// Global wall-clock deadline: all test cases combined must finish within 60s.
using clk = std::chrono::steady_clock;
static constexpr double kDeadlineSecs = 55.0;
static clk::time_point g_t0 = clk::now();
static bool past_deadline() {
    return std::chrono::duration<double>(clk::now() - g_t0).count() >= kDeadlineSecs;
}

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
static constexpr int kSanitizerDiv = 5;
#else
static constexpr int kSanitizerDiv = 1;
#endif

// ═══════════════════════════════════════════════════════════════════════════════
// Dense hashmap large-table scaling: 256K, 1M, 4M entries
// ═══════════════════════════════════════════════════════════════════════════════
//
// This is the real benchmark — it sweeps thread counts (1T to 32T) across
// lock-based, lock-free, WF v2, and WF v3 on large tables. This is where
// you see the crossover points that the small 3-way test cannot show.
//
// Expected behavior:
//
//   1T:  Lock-based ~ LF ~ WF v3 (no contention, similar instruction count)
//   2-4T: LF and WF v3 pull ahead (mutex starts serializing writes)
//   8T+: LF and WF v3 scale, lock-based flatlines at ~12-16M
//   16-32T: LF and WF v3 continue scaling (117-119M on 9950X3D at 32T)
//           Lock-based stays at ~12M. WF v2 is 3-5x slower than v3 (ring
//           cleanup overhead).
//
// M4 (heterogeneous cores): throughput drops at 8T+ as threads land on
// efficiency cores (~2.7 GHz vs 4.5 GHz). This is a platform artifact,
// not an algorithm limit — the 9950X3D (homogeneous) shows no such wall.
//
// Read-heavy (90% find + 10% insert): LF and WF are near-identical because
// find() is inherently wait-free (just atomic loads, no CAS).
// Lock-based is 5-10x slower due to rwlock reader serialization.
//
// ═══════════════════════════════════════════════════════════════════════════════

// 50% insert + 50% find workload
template <typename Map>
double bench_insert_find(Map& m, int nthreads, int per_thread, const char* label) {
    auto t0 = std::chrono::high_resolution_clock::now();

    if (nthreads == 1) {
        for (int i = 0; i < per_thread; ++i) {
            m.insert(i, i);
            m.find(i);
        }
    } else {
        std::vector<std::thread> threads;
        for (int t = 0; t < nthreads; ++t) {
            threads.emplace_back([&m, t, per_thread] {
                int base = t * per_thread;
                for (int i = 0; i < per_thread; ++i) {
                    m.insert(base + i, i);
                    m.find(base + i);
                }
            });
        }
        for (auto& th : threads) th.join();
    }

    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    int total_ops = nthreads * per_thread * 2;
    double mops = total_ops / 1000.0 / ms;
    std::printf("  [%-14s %dT] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                label, nthreads, total_ops, ms, mops);
    return mops;
}

// Templated per table size (compile-time constant).
template <std::size_t TableSize>
void run_hashmap_scaling(const char* size_label, int per_thread) {
    std::printf("  --- Dense hashmap %s (%zu entries, 50%% insert + 50%% find) ---\n",
                size_label, TableSize);

    for (int nt : {1, 2, 4, 8, 16, 32}) {
        auto locked = std::make_unique<thetis::dense_hashmap<int, int, TableSize>>();
        auto lf     = std::make_unique<thetis::dense_hashmap_lf<int, int, TableSize>>();
        auto wf_v2  = std::make_unique<thetis::dense_hashmap_wf_v2<int, int, TableSize>>();
        auto wf_v3  = std::make_unique<thetis::dense_hashmap_wf_v3<int, int, TableSize>>();

        bench_insert_find(*locked, nt, per_thread, "lock-based");
        bench_insert_find(*lf,     nt, per_thread, "lock-free");
        bench_insert_find(*wf_v2,  nt, per_thread, "WF v2");
        bench_insert_find(*wf_v3,  nt, per_thread, "WF v3");
        std::printf("\n");
    }
}

TEST_CASE("dense_hashmap_scaling: 256K table" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    run_hashmap_scaling<262144>("256K", 10000 / kSanitizerDiv);
}

TEST_CASE("dense_hashmap_scaling: 1M table" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    run_hashmap_scaling<1048576>("1M", 20000 / kSanitizerDiv);
}

TEST_CASE("dense_hashmap_scaling: 4M table" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    run_hashmap_scaling<4194304>("4M", 50000 / kSanitizerDiv);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Workload variants at 1M table
// ═══════════════════════════════════════════════════════════════════════════════

template <typename Map>
double bench_read_heavy(Map& m, int nthreads, int per_thread, const char* label) {
    // Pre-fill with some data.
    int prefill = per_thread * nthreads / 2;
    for (int i = 0; i < prefill; ++i)
        m.insert(i, i);

    auto t0 = std::chrono::high_resolution_clock::now();

    std::vector<std::thread> threads;
    for (int t = 0; t < nthreads; ++t) {
        threads.emplace_back([&m, t, per_thread, prefill] {
            for (int i = 0; i < per_thread; ++i) {
                if (i % 10 == 0)
                    m.insert(t * per_thread + i, i);
                else
                    m.find(i % prefill);
            }
        });
    }
    for (auto& th : threads) th.join();

    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    int total_ops = nthreads * per_thread;
    double mops = total_ops / 1000.0 / ms;
    std::printf("  [%-14s 4T] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                label, total_ops, ms, mops);
    return mops;
}

template <typename Map>
double bench_write_heavy(Map& m, int nthreads, int per_thread, const char* label) {
    auto t0 = std::chrono::high_resolution_clock::now();

    std::vector<std::thread> threads;
    for (int t = 0; t < nthreads; ++t) {
        threads.emplace_back([&m, t, per_thread] {
            int base = t * per_thread;
            for (int i = 0; i < per_thread; ++i)
                m.insert(base + i, i);
        });
    }
    for (auto& th : threads) th.join();

    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    int total_ops = nthreads * per_thread;
    double mops = total_ops / 1000.0 / ms;
    std::printf("  [%-14s 4T] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                label, total_ops, ms, mops);
    return mops;
}

TEST_CASE("dense_hashmap_scaling: 1M read-heavy (90% find + 10% insert)" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    constexpr std::size_t kSize = 1048576;
    const int kPerThread = 50000 / kSanitizerDiv;

    std::printf("  --- Dense hashmap 1M (4T, 90%% find + 10%% insert) ---\n");

    auto locked = std::make_unique<thetis::dense_hashmap<int, int, kSize>>();
    auto lf     = std::make_unique<thetis::dense_hashmap_lf<int, int, kSize>>();
    auto wf_v2  = std::make_unique<thetis::dense_hashmap_wf_v2<int, int, kSize>>();
    auto wf_v3  = std::make_unique<thetis::dense_hashmap_wf_v3<int, int, kSize>>();

    bench_read_heavy(*locked, 4, kPerThread, "lock-based");
    bench_read_heavy(*lf,     4, kPerThread, "lock-free");
    bench_read_heavy(*wf_v2,  4, kPerThread, "WF v2");
    bench_read_heavy(*wf_v3,  4, kPerThread, "WF v3");
}

TEST_CASE("dense_hashmap_scaling: 1M write-heavy (100% insert)" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    constexpr std::size_t kSize = 1048576;
    const int kPerThread = 50000 / kSanitizerDiv;

    std::printf("  --- Dense hashmap 1M (4T, 100%% insert) ---\n");

    auto locked = std::make_unique<thetis::dense_hashmap<int, int, kSize>>();
    auto lf     = std::make_unique<thetis::dense_hashmap_lf<int, int, kSize>>();
    auto wf_v2  = std::make_unique<thetis::dense_hashmap_wf_v2<int, int, kSize>>();
    auto wf_v3  = std::make_unique<thetis::dense_hashmap_wf_v3<int, int, kSize>>();

    bench_write_heavy(*locked, 4, kPerThread, "lock-based");
    bench_write_heavy(*lf,     4, kPerThread, "lock-free");
    bench_write_heavy(*wf_v2,  4, kPerThread, "WF v2");
    bench_write_heavy(*wf_v3,  4, kPerThread, "WF v3");
}
