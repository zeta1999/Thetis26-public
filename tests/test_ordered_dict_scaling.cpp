#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ordered_dict.hpp>
#include <thetis/ordered_dict_lf.hpp>
#include <thetis/ordered_dict_wf.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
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
static constexpr int kSanitizerDiv = 20;
#elif defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
// BSD CI runs under QEMU emulation — ~5-10x slower than native.
static constexpr int kSanitizerDiv = 20;
#else
static constexpr int kSanitizerDiv = 1;
#endif

// ═══════════════════════════════════════════════════════════════════════════════
// Ordered dict large-scale benchmarks: 256K, 1M ops
// ═══════════════════════════════════════════════════════════════════════════════
//
// Skip list scaling is cache-bound, not core-bound:
//
//   1T:   Lock-based > LF > WF (no contention; std::map = compact red-black
//         tree vs skip list = scattered heap nodes with pointer chasing)
//   2-4T: LF and WF overtake lock-based (rwlock writer exclusion kicks in)
//   4-8T: Peak throughput for LF/WF (sweet spot for cache hierarchy)
//   16-32T: All variants degrade — skip list nodes are heap-allocated and
//         accessed via pointer chasing, which thrashes L3 at high thread
//         counts regardless of synchronization strategy.
//
// Read-heavy (90% find): LF and WF hit 57M at 4T because find() only does
// atomic loads down the skip list — no CAS, no retries. Lock-based stays
// at 8M due to rwlock overhead even for readers.

template <typename Dict>
double bench_insert_find(Dict& d, int nthreads, int per_thread, const char* label) {
    auto t0 = std::chrono::high_resolution_clock::now();

    if (nthreads == 1) {
        for (int i = 0; i < per_thread; ++i) {
            d.insert(i, i);
            d.find(i);
        }
    } else {
        std::vector<std::thread> threads;
        for (int t = 0; t < nthreads; ++t) {
            threads.emplace_back([&d, t, per_thread] {
                int base = t * per_thread;
                for (int i = 0; i < per_thread; ++i) {
                    d.insert(base + i, i);
                    d.find(base + i);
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

void run_ordered_dict_scaling(const char* label, int per_thread) {
    std::printf("  --- Ordered dict %s (%d ops/thread, 50%% insert + 50%% find) ---\n",
                label, per_thread);

    // Cap thread counts to available CPUs to avoid OOM / over-subscription in
    // resource-constrained VMs (e.g. 8 GB devcontainers).
    const int max_threads = static_cast<int>(
        std::max(1u, std::thread::hardware_concurrency()));

    for (int nt : {1, 2, 4, 8, 16, 32}) {
        if (nt > max_threads) {
            std::printf("  [skipping %dT — only %d CPUs available]\n\n",
                        nt, max_threads);
            continue;
        }
        thetis::ordered_dict<int, int>    locked;
        thetis::ordered_dict_lf<int, int> lf;
        thetis::ordered_dict_wf<int, int> wf;

        bench_insert_find(locked, nt, per_thread, "lock-based");
        bench_insert_find(lf,     nt, per_thread, "lock-free");
        bench_insert_find(wf,     nt, per_thread, "wait-free");
        std::printf("\n");
    }
}

TEST_CASE("ordered_dict_scaling: 256K ops/thread" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    run_ordered_dict_scaling("256K", 256000 / kSanitizerDiv);
}

TEST_CASE("ordered_dict_scaling: 1M ops/thread" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    run_ordered_dict_scaling("1M", 1000000 / kSanitizerDiv);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Read-heavy workload: 90% find + 10% insert at 1M ops
// ═══════════════════════════════════════════════════════════════════════════════

template <typename Dict>
double bench_read_heavy(Dict& d, int nthreads, int per_thread, const char* label) {
    // Pre-fill.
    int prefill = per_thread / 2;
    for (int i = 0; i < prefill; ++i)
        d.insert(i, i);

    auto t0 = std::chrono::high_resolution_clock::now();

    std::vector<std::thread> threads;
    for (int t = 0; t < nthreads; ++t) {
        threads.emplace_back([&d, t, per_thread, prefill] {
            for (int i = 0; i < per_thread; ++i) {
                if (i % 10 == 0)
                    d.insert(t * per_thread + i, i);
                else
                    d.find(i % prefill);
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

TEST_CASE("ordered_dict_scaling: 1M read-heavy (90% find + 10% insert)" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    const int kPerThread = 1000000 / kSanitizerDiv;

    std::printf("  --- Ordered dict 1M (4T, 90%% find + 10%% insert) ---\n");

    thetis::ordered_dict<int, int>    locked;
    thetis::ordered_dict_lf<int, int> lf;
    thetis::ordered_dict_wf<int, int> wf;

    bench_read_heavy(locked, 4, kPerThread, "lock-based");
    bench_read_heavy(lf,     4, kPerThread, "lock-free");
    bench_read_heavy(wf,     4, kPerThread, "wait-free");
}
