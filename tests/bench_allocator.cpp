/// @file bench_allocator.cpp
/// @brief Allocator benchmark: malloc vs pool_allocator vs jemalloc/mimalloc.
///
/// Compares allocation throughput across:
///   1. Default system allocator (malloc/new)
///   2. Thetis pool_allocator (lock-free Treiber stack)
///   3. jemalloc (if available via LD_PRELOAD)
///   4. mimalloc (if available via LD_PRELOAD)
///
/// Usage:
///   build/tests/bench_allocator                       # malloc vs pool
///   LD_PRELOAD=/path/to/libjemalloc.so build/tests/bench_allocator  # jemalloc
///   LD_PRELOAD=/path/to/libmimalloc.so build/tests/bench_allocator  # mimalloc
///   DYLD_INSERT_LIBRARIES=/opt/homebrew/lib/libjemalloc.dylib build/tests/bench_allocator
///
/// On macOS:  brew install jemalloc mimalloc
/// On Linux:  apt install libjemalloc-dev libmimalloc-dev

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/pool_allocator.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

// ── Detect allocator ──────────────────────────────────────────────────────────

static const char* detect_allocator() {
#if defined(__APPLE__)
    const char* lib = std::getenv("DYLD_INSERT_LIBRARIES");
#else
    const char* lib = std::getenv("LD_PRELOAD");
#endif
    if (!lib) return "system malloc";
    if (std::strstr(lib, "jemalloc")) return "jemalloc";
    if (std::strstr(lib, "mimalloc")) return "mimalloc";
    if (std::strstr(lib, "tcmalloc")) return "tcmalloc";
    return lib;
}

// ── Test payload ──────────────────────────────────────────────────────────────

struct payload {
    uint64_t a, b, c, d;  // 32 bytes — typical small allocation
};

// ── Compiler barrier to prevent dead-code elimination ─────────────────────────

static void escape(void* p) {
    asm volatile("" : : "r"(p) : "memory");
}

// ── Benchmark helpers ─────────────────────────────────────────────────────────

static void bench_malloc_st(int ops, const char* label) {
    auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < ops; ++i) {
        auto* p = new payload{};
        p->a = static_cast<uint64_t>(i);
        escape(p);
        delete p;
    }
    auto elapsed = std::chrono::steady_clock::now() - start;
    double ms = std::chrono::duration<double, std::milli>(elapsed).count();
    double mops = static_cast<double>(ops) / ms / 1000.0;
    std::printf("  %-28s %d ops in %.1f ms = %.1f M ops/sec\n",
                label, ops, ms, mops);
}

static void bench_pool_st(int ops, const char* label) {
    static constexpr std::size_t kPoolSize = 64;
    thetis::pool_allocator<payload, kPoolSize> pool;

    auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < ops; ++i) {
        auto* p = pool.construct();
        p->a = static_cast<uint64_t>(i);
        pool.destroy(p);
    }
    auto elapsed = std::chrono::steady_clock::now() - start;
    double ms = std::chrono::duration<double, std::milli>(elapsed).count();
    double mops = static_cast<double>(ops) / ms / 1000.0;
    std::printf("  %-28s %d ops in %.1f ms = %.1f M ops/sec\n",
                label, ops, ms, mops);
}

static void bench_malloc_mt(int threads, int ops_per_thread, const char* label) {
    std::atomic<bool> go{false};
    std::vector<std::thread> workers;
    workers.reserve(threads);

    for (int t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            while (!go.load(std::memory_order_acquire)) {}
            for (int i = 0; i < ops_per_thread; ++i) {
                auto* p = new payload{};
                p->a = static_cast<uint64_t>(t * ops_per_thread + i);
                escape(p);
                delete p;
            }
        });
    }

    auto start = std::chrono::steady_clock::now();
    go.store(true, std::memory_order_release);
    for (auto& w : workers) w.join();
    auto elapsed = std::chrono::steady_clock::now() - start;

    int total = threads * ops_per_thread;
    double ms = std::chrono::duration<double, std::milli>(elapsed).count();
    double mops = static_cast<double>(total) / ms / 1000.0;
    std::printf("  %-28s %d ops (%dT) in %.1f ms = %.1f M ops/sec\n",
                label, total, threads, ms, mops);
}

template <std::size_t PoolSize>
static void bench_pool_mt(int threads, int ops_per_thread, const char* label) {
    // One pool per thread (no sharing — measures raw alloc speed)
    std::atomic<bool> go{false};
    std::vector<std::thread> workers;
    workers.reserve(threads);

    for (int t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            thetis::pool_allocator<payload, PoolSize> pool;
            while (!go.load(std::memory_order_acquire)) {}
            for (int i = 0; i < ops_per_thread; ++i) {
                auto* p = pool.construct();
                p->a = static_cast<uint64_t>(t * ops_per_thread + i);
                pool.destroy(p);
            }
        });
    }

    auto start = std::chrono::steady_clock::now();
    go.store(true, std::memory_order_release);
    for (auto& w : workers) w.join();
    auto elapsed = std::chrono::steady_clock::now() - start;

    int total = threads * ops_per_thread;
    double ms = std::chrono::duration<double, std::milli>(elapsed).count();
    double mops = static_cast<double>(total) / ms / 1000.0;
    std::printf("  %-28s %d ops (%dT) in %.1f ms = %.1f M ops/sec\n",
                label, total, threads, ms, mops);
}

template <std::size_t PoolSize>
static void bench_pool_shared_mt(int threads, int ops_per_thread, const char* label) {
    // Shared pool across threads — measures contention
    thetis::pool_allocator<payload, PoolSize> pool;
    std::atomic<bool> go{false};
    std::vector<std::thread> workers;
    workers.reserve(threads);

    for (int t = 0; t < threads; ++t) {
        workers.emplace_back([&] {
            while (!go.load(std::memory_order_acquire)) {}
            for (int i = 0; i < ops_per_thread; ++i) {
                auto* p = pool.construct();
                if (p) {
                    p->a = 42;
                    pool.destroy(p);
                }
            }
        });
    }

    auto start = std::chrono::steady_clock::now();
    go.store(true, std::memory_order_release);
    for (auto& w : workers) w.join();
    auto elapsed = std::chrono::steady_clock::now() - start;

    int total = threads * ops_per_thread;
    double ms = std::chrono::duration<double, std::milli>(elapsed).count();
    double mops = static_cast<double>(total) / ms / 1000.0;
    std::printf("  %-28s %d ops (%dT) in %.1f ms = %.1f M ops/sec\n",
                label, total, threads, ms, mops);
}

// ── Batch alloc/free pattern (more realistic: alloc N, then free N) ──────────

static void bench_malloc_batch(int batch_size, int iterations, const char* label) {
    std::vector<payload*> ptrs(static_cast<std::size_t>(batch_size));

    auto start = std::chrono::steady_clock::now();
    for (int it = 0; it < iterations; ++it) {
        for (int i = 0; i < batch_size; ++i) {
            ptrs[static_cast<std::size_t>(i)] = new payload{};
            escape(ptrs[static_cast<std::size_t>(i)]);
        }
        for (int i = 0; i < batch_size; ++i)
            delete ptrs[static_cast<std::size_t>(i)];
    }
    auto elapsed = std::chrono::steady_clock::now() - start;

    int total = batch_size * iterations * 2;
    double ms = std::chrono::duration<double, std::milli>(elapsed).count();
    double mops = static_cast<double>(total) / ms / 1000.0;
    std::printf("  %-28s %d ops in %.1f ms = %.1f M ops/sec\n",
                label, total, ms, mops);
}

template <std::size_t PoolSize>
static void bench_pool_batch(int batch_size, int iterations, const char* label) {
    thetis::pool_allocator<payload, PoolSize> pool;
    std::vector<payload*> ptrs(static_cast<std::size_t>(batch_size));

    auto start = std::chrono::steady_clock::now();
    for (int it = 0; it < iterations; ++it) {
        for (int i = 0; i < batch_size; ++i)
            ptrs[static_cast<std::size_t>(i)] = pool.construct();
        for (int i = 0; i < batch_size; ++i)
            pool.destroy(ptrs[static_cast<std::size_t>(i)]);
    }
    auto elapsed = std::chrono::steady_clock::now() - start;

    int total = batch_size * iterations * 2;
    double ms = std::chrono::duration<double, std::milli>(elapsed).count();
    double mops = static_cast<double>(total) / ms / 1000.0;
    std::printf("  %-28s %d ops in %.1f ms = %.1f M ops/sec\n",
                label, total, ms, mops);
}

// ── Tests ─────────────────────────────────────────────────────────────────────

TEST_CASE("allocator benchmark: single-threaded alloc+free") {
    constexpr int kOps = 1'000'000;
    const char* alloc_name = detect_allocator();
    std::printf("\n  === Single-threaded alloc+free (allocator: %s) ===\n", alloc_name);

    bench_malloc_st(kOps, alloc_name);
    bench_pool_st(kOps, "pool_allocator");
}

TEST_CASE("allocator benchmark: multi-threaded per-thread pool") {
    constexpr int kOpsPerThread = 500'000;
    const char* alloc_name = detect_allocator();

    std::printf("\n  === Multi-threaded alloc+free (allocator: %s) ===\n", alloc_name);

    for (int threads : {1, 2, 4, 8}) {
        char label[64];
        std::snprintf(label, sizeof(label), "%s (%dT)", alloc_name, threads);
        bench_malloc_mt(threads, kOpsPerThread, label);
    }

    std::printf("\n  --- pool_allocator (per-thread) ---\n");
    for (int threads : {1, 2, 4, 8}) {
        char label[64];
        std::snprintf(label, sizeof(label), "pool per-thread (%dT)", threads);
        bench_pool_mt<256>(threads, kOpsPerThread, label);
    }
}

TEST_CASE("allocator benchmark: shared pool contention") {
    constexpr int kOpsPerThread = 200'000;
    std::printf("\n  === Shared pool contention ===\n");

    for (int threads : {1, 2, 4, 8}) {
        char label[64];
        std::snprintf(label, sizeof(label), "pool shared (%dT)", threads);
        bench_pool_shared_mt<1024>(threads, kOpsPerThread, label);
    }
}

TEST_CASE("allocator benchmark: batch alloc-then-free") {
    constexpr int kBatch = 256;
    constexpr int kIter = 5000;
    const char* alloc_name = detect_allocator();

    std::printf("\n  === Batch alloc %d, then free %d (%d iterations) ===\n",
                kBatch, kBatch, kIter);

    bench_malloc_batch(kBatch, kIter, alloc_name);
    bench_pool_batch<512>(kBatch, kIter, "pool_allocator");
}
