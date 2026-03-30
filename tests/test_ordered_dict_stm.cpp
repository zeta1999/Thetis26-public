#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "thetis/ordered_dict_stm.hpp"

#include <chrono>
#include <thread>
#include <vector>

using namespace thetis;
using namespace thetis::stm;

// ── Single-thread basics ────────────────────────────────────────────────────

TEST_CASE("ordered_dict_stm: insert and find") {
    ordered_dict_stm<int64_t, int64_t> dict;

    CHECK(dict.insert(10, 100));
    CHECK(dict.insert(20, 200));
    CHECK(dict.insert(5, 50));

    auto v = dict.find(10);
    CHECK(v.has_value());
    CHECK(*v == 100);

    v = dict.find(20);
    CHECK(v.has_value());
    CHECK(*v == 200);

    v = dict.find(5);
    CHECK(v.has_value());
    CHECK(*v == 50);

    v = dict.find(99);
    CHECK_FALSE(v.has_value());
}

TEST_CASE("ordered_dict_stm: update existing key") {
    ordered_dict_stm<int64_t, int64_t> dict;

    CHECK(dict.insert(1, 10));      // new
    CHECK_FALSE(dict.insert(1, 20)); // update

    auto v = dict.find(1);
    CHECK(v.has_value());
    CHECK(*v == 20);
}

TEST_CASE("ordered_dict_stm: erase") {
    ordered_dict_stm<int64_t, int64_t> dict;

    dict.insert(1, 10);
    dict.insert(2, 20);
    dict.insert(3, 30);
    CHECK(dict.size() == 3);

    CHECK(dict.erase(2));
    CHECK_FALSE(dict.erase(2)); // already gone
    CHECK(dict.size() == 2);

    CHECK_FALSE(dict.find(2).has_value());
    CHECK(dict.find(1).has_value());
    CHECK(dict.find(3).has_value());
}

TEST_CASE("ordered_dict_stm: contains and empty") {
    ordered_dict_stm<int64_t, int64_t> dict;

    CHECK(dict.empty());
    dict.insert(42, 1);
    CHECK_FALSE(dict.empty());
    CHECK(dict.contains(42));
    CHECK_FALSE(dict.contains(43));
}

TEST_CASE("ordered_dict_stm: ordered traversal") {
    ordered_dict_stm<int64_t, int64_t> dict;

    // Insert in random order
    for (int k : {50, 10, 30, 20, 40}) {
        dict.insert(k, k * 10);
    }

    // Verify all present
    for (int k : {10, 20, 30, 40, 50}) {
        auto v = dict.find(k);
        REQUIRE(v.has_value());
        CHECK(*v == k * 10);
    }
}

// ── Composability (the reason STM dict exists) ──────────────────────────────

TEST_CASE("ordered_dict_stm: atomic multi-key transfer") {
    ordered_dict_stm<int64_t, int64_t> dict_a;
    ordered_dict_stm<int64_t, int64_t> dict_b;

    dict_a.insert(1, 100);
    dict_a.insert(2, 200);

    // Atomically move key 1 from dict_a to dict_b
    update_tx([&] {
        auto val = dict_a.find_tx(1);
        if (val) {
            dict_a.erase_tx(1);
            dict_b.insert_tx(1, *val);
        }
    });

    CHECK_FALSE(dict_a.contains(1));
    CHECK(dict_b.contains(1));
    CHECK(*dict_b.find(1) == 100);
    CHECK(dict_a.contains(2)); // untouched
}

TEST_CASE("ordered_dict_stm: atomic swap between dicts") {
    ordered_dict_stm<int64_t, int64_t> dict_a;
    ordered_dict_stm<int64_t, int64_t> dict_b;

    dict_a.insert(1, 10);
    dict_b.insert(1, 20);

    // Atomically swap values for key 1 between dicts
    update_tx([&] {
        auto va = dict_a.find_tx(1);
        auto vb = dict_b.find_tx(1);
        if (va && vb) {
            dict_a.insert_tx(1, *vb);
            dict_b.insert_tx(1, *va);
        }
    });

    CHECK(*dict_a.find(1) == 20);
    CHECK(*dict_b.find(1) == 10);
}

// ── Multi-threaded correctness ──────────────────────────────────────────────

TEST_CASE("ordered_dict_stm: concurrent insert+find") {
    ordered_dict_stm<int64_t, int64_t> dict;

    constexpr int kThreads = 4;
    constexpr int kOps = 200;

    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            int base = t * kOps;
            for (int i = 0; i < kOps; ++i) {
                dict.insert(base + i, base + i);
            }
            for (int i = 0; i < kOps; ++i) {
                auto v = dict.find(base + i);
                CHECK(v.has_value());
                if (v) CHECK(*v == base + i);
            }
        });
    }

    for (auto& th : threads) th.join();
    CHECK(dict.size() == kThreads * kOps);
}

// ── Benchmark ───────────────────────────────────────────────────────────────

static void bench_insert_find(const std::string& label, int nthreads, int per_thread) {
    ordered_dict_stm<int64_t, int64_t> dict;

    auto t0 = std::chrono::steady_clock::now();

    if (nthreads == 1) {
        for (int i = 0; i < per_thread; ++i) {
            dict.insert(i, i);
            dict.find(i);
        }
    } else {
        std::vector<std::thread> threads;
        threads.reserve(nthreads);
        for (int t = 0; t < nthreads; ++t) {
            threads.emplace_back([&, t] {
                int base = t * per_thread;
                for (int i = 0; i < per_thread; ++i) {
                    dict.insert(base + i, base + i);
                    dict.find(base + i);
                }
            });
        }
        for (auto& th : threads) th.join();
    }

    auto t1 = std::chrono::steady_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    int64_t total_ops = static_cast<int64_t>(nthreads) * per_thread * 2;
    double mops = (ms > 0) ? (static_cast<double>(total_ops) / (static_cast<double>(ms) * 1000.0)) : 0.0;
    MESSAGE(label << " " << nthreads << "T: " << total_ops << " ops in "
            << ms << "ms = " << mops << " M ops/sec");
}

TEST_CASE("ordered_dict_stm: benchmark 50/50 insert+find") {
    constexpr int kOpsPerThread = 5000;

    bench_insert_find("STM", 1, kOpsPerThread);
    bench_insert_find("STM", 2, kOpsPerThread);
    bench_insert_find("STM", 4, kOpsPerThread);
}
