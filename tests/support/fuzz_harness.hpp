#pragma once
/// fuzz_harness.hpp — Randomized stress-testing infrastructure for Thetis26.
///
/// Provides seeded RNG, randomized workload generation, and a generic
/// multi-threaded fuzz runner. All randomness is deterministic given a seed,
/// so failures are reproducible via THETIS_FUZZ_SEED.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <thread>
#include <vector>

namespace thetis::fuzz {

// ---------------------------------------------------------------------------
// Seeded xorshift64* RNG — fast, deterministic, one per thread.
// ---------------------------------------------------------------------------

struct fuzz_rng {
    uint64_t state;

    explicit fuzz_rng(uint64_t seed) : state(seed ? seed : 1) {}

    uint64_t next() {
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        return state * 0x2545F4914F6CDD1DULL;
    }

    /// Uniform random in [lo, hi] (inclusive).
    int uniform(int lo, int hi) {
        if (lo >= hi) return lo;
        return lo + static_cast<int>(next() % static_cast<uint64_t>(hi - lo + 1));
    }

    /// Weighted choice among indices. Returns index [0, weights.size()).
    int pick(std::initializer_list<int> weights) {
        int total = 0;
        for (int w : weights) total += w;
        int r = uniform(0, total - 1);
        int acc = 0;
        int idx = 0;
        for (int w : weights) {
            acc += w;
            if (r < acc) return idx;
            ++idx;
        }
        return static_cast<int>(weights.size()) - 1;
    }
};

// ---------------------------------------------------------------------------
// Global seed — from THETIS_FUZZ_SEED env or time-based.
// ---------------------------------------------------------------------------

inline uint64_t global_seed() {
    static uint64_t seed = []() -> uint64_t {
        const char* env = std::getenv("THETIS_FUZZ_SEED");
        if (env && env[0]) {
            return std::strtoull(env, nullptr, 0);
        }
        auto now = std::chrono::high_resolution_clock::now();
        return static_cast<uint64_t>(now.time_since_epoch().count());
    }();
    return seed;
}

inline int fuzz_rounds() {
    const char* env = std::getenv("THETIS_FUZZ_ROUNDS");
    if (env && env[0]) return std::atoi(env);
    return 10;
}

inline int fuzz_max_ops() {
    const char* env = std::getenv("THETIS_FUZZ_OPS");
    if (env && env[0]) return std::atoi(env);
    return 10000;
}

inline int fuzz_timeout_seconds() {
    const char* env = std::getenv("THETIS_FUZZ_TIMEOUT");
    if (env && env[0]) return std::atoi(env);
    return 10;
}

inline bool fuzz_strict() {
    const char* env = std::getenv("THETIS_FUZZ_STRICT");
    return env && env[0] && env[0] != '0';
}

inline int fuzz_max_threads() {
    const char* env = std::getenv("THETIS_FUZZ_MAX_THREADS");
    if (env && env[0]) return std::atoi(env);
    int hw = static_cast<int>(std::thread::hardware_concurrency());
    return hw > 0 ? hw : 4;
}

// ---------------------------------------------------------------------------
// Operation types for map/dict/set-like containers.
// ---------------------------------------------------------------------------

enum class fuzz_op { insert, find, erase, contains };

// ---------------------------------------------------------------------------
// Randomized workload parameters.
// ---------------------------------------------------------------------------

struct fuzz_workload {
    int num_threads;
    int ops_per_thread;
    int key_range;
    int insert_pct;
    int find_pct;
    int erase_pct;
    uint64_t seed;
};

inline fuzz_workload random_workload(uint64_t seed) {
    fuzz_rng rng(seed);
    fuzz_workload w;
    w.seed = seed;
    w.num_threads = rng.uniform(1, fuzz_max_threads());
    w.ops_per_thread = rng.uniform(1000, fuzz_max_ops());
    w.key_range = rng.uniform(16, 10000);
    w.insert_pct = rng.uniform(10, 70);
    w.erase_pct = rng.uniform(5, 40);
    w.find_pct = 100 - w.insert_pct - w.erase_pct;
    if (w.find_pct < 0) {
        w.find_pct = 0;
        w.erase_pct = 100 - w.insert_pct;
    }
    return w;
}

// ---------------------------------------------------------------------------
// Generic fuzz runner for map-like containers.
// ---------------------------------------------------------------------------

/// Runs `w.num_threads` threads, each performing `w.ops_per_thread` random
/// operations from the weighted distribution on keys in [0, w.key_range).
/// `apply` is called with (ds, op, key) for each operation.
template <typename DS, typename ApplyFn>
void fuzz_run(DS& ds, const fuzz_workload& w, ApplyFn apply) {
    std::vector<std::thread> threads;
    threads.reserve(w.num_threads);
    for (int t = 0; t < w.num_threads; ++t) {
        threads.emplace_back([&, t] {
            fuzz_rng rng(w.seed ^ static_cast<uint64_t>(t + 1) * 0x9E3779B97F4A7C15ULL);
            for (int i = 0; i < w.ops_per_thread; ++i) {
                int r = rng.uniform(0, 99);
                fuzz_op op;
                if (r < w.insert_pct)
                    op = fuzz_op::insert;
                else if (r < w.insert_pct + w.find_pct)
                    op = fuzz_op::find;
                else
                    op = fuzz_op::erase;

                int key = rng.uniform(0, w.key_range - 1);
                apply(ds, op, key);
            }
        });
    }
    for (auto& th : threads)
        th.join();
}

// ---------------------------------------------------------------------------
// Fuzz runner for producer/consumer containers (ring buffers, stacks).
// ---------------------------------------------------------------------------

struct fuzz_pc_workload {
    int num_producers;
    int num_consumers;
    int items_per_producer;
    uint64_t seed;
};

inline fuzz_pc_workload random_pc_workload(uint64_t seed) {
    fuzz_rng rng(seed);
    fuzz_pc_workload w;
    w.seed = seed;
    int max_t = fuzz_max_threads();
    w.num_producers = rng.uniform(1, max_t / 2 > 0 ? max_t / 2 : 1);
    w.num_consumers = rng.uniform(1, max_t / 2 > 0 ? max_t / 2 : 1);
    w.items_per_producer = rng.uniform(500, fuzz_max_ops());
    return w;
}

// ---------------------------------------------------------------------------
// Logging helper — prints seed and workload for reproduction.
// ---------------------------------------------------------------------------

inline void print_workload(const char* name, const fuzz_workload& w, int round) {
    std::printf("  [fuzz %s] round=%d seed=0x%llx threads=%d ops=%d keys=%d "
                "ins=%d%% find=%d%% era=%d%%\n",
                name, round,
                static_cast<unsigned long long>(w.seed),
                w.num_threads, w.ops_per_thread, w.key_range,
                w.insert_pct, w.find_pct, w.erase_pct);
}

inline void print_pc_workload(const char* name, const fuzz_pc_workload& w, int round) {
    std::printf("  [fuzz %s] round=%d seed=0x%llx prod=%d cons=%d items/prod=%d\n",
                name, round,
                static_cast<unsigned long long>(w.seed),
                w.num_producers, w.num_consumers, w.items_per_producer);
}

inline void print_failure(const char* test_name, uint64_t seed, int round) {
    std::fprintf(stderr,
        "\nFUZZ FAILURE -- seed=0x%llx round=%d\n"
        "Replay: THETIS_FUZZ_SEED=0x%llx ctest -R %s\n\n",
        static_cast<unsigned long long>(seed), round,
        static_cast<unsigned long long>(seed), test_name);
}

} // namespace thetis::fuzz
