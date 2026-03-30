#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ordered_dict_lf.hpp>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

// ============================================================================
// Single-threaded tests
// ============================================================================

TEST_CASE("ordered_dict_lf: construction") {
    thetis::ordered_dict_lf<int, std::string> d;
    CHECK(d.empty());
    CHECK(d.size() == 0);
}

TEST_CASE("ordered_dict_lf: basic insert and find") {
    thetis::ordered_dict_lf<int, int> d;

    CHECK(d.insert(3, 300));
    CHECK(d.insert(1, 100));
    CHECK(d.insert(2, 200));

    CHECK(d.size() == 3);

    auto v1 = d.find(1);
    REQUIRE(v1.has_value());
    CHECK(*v1 == 100);

    auto v2 = d.find(2);
    REQUIRE(v2.has_value());
    CHECK(*v2 == 200);

    auto v3 = d.find(3);
    REQUIRE(v3.has_value());
    CHECK(*v3 == 300);

    CHECK_FALSE(d.find(42).has_value());
}

TEST_CASE("ordered_dict_lf: update existing key") {
    thetis::ordered_dict_lf<int, int> d;

    CHECK(d.insert(1, 100));       // new key
    CHECK_FALSE(d.insert(1, 999)); // update

    auto v = d.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == 999);
    CHECK(d.size() == 1);
}

TEST_CASE("ordered_dict_lf: erase") {
    thetis::ordered_dict_lf<int, int> d;
    d.insert(1, 100);
    d.insert(2, 200);
    d.insert(3, 300);

    CHECK(d.contains(2));
    CHECK(d.erase(2));
    CHECK_FALSE(d.contains(2));
    CHECK_FALSE(d.erase(2)); // double erase

    CHECK(d.size() == 2);
    CHECK(d.contains(1));
    CHECK(d.contains(3));
}

TEST_CASE("ordered_dict_lf: insert after erase") {
    thetis::ordered_dict_lf<int, int> d;

    d.insert(5, 50);
    CHECK(d.erase(5));
    CHECK_FALSE(d.contains(5));

    CHECK(d.insert(5, 55));
    auto v = d.find(5);
    REQUIRE(v.has_value());
    CHECK(*v == 55);
}

TEST_CASE("ordered_dict_lf: contains with strings") {
    thetis::ordered_dict_lf<std::string, int> d;

    d.insert("alpha", 1);
    d.insert("beta", 2);
    d.insert("gamma", 3);

    CHECK(d.contains("alpha"));
    CHECK(d.contains("beta"));
    CHECK(d.contains("gamma"));
    CHECK_FALSE(d.contains("delta"));
}

// ============================================================================
// Multi-threaded tests
// ============================================================================

TEST_CASE("ordered_dict_lf: stress — writers and readers") {
    thetis::ordered_dict_lf<int, int> d;
    constexpr int kPerWriter = 5000;

    std::vector<std::thread> threads;

    // 2 writers, disjoint ranges
    for (int w = 0; w < 2; ++w) {
        threads.emplace_back([&d, w] {
            int base = w * kPerWriter;
            for (int i = 0; i < kPerWriter; ++i)
                d.insert(base + i, i);
        });
    }

    // 2 readers
    std::atomic<bool> done{false};
    for (int r = 0; r < 2; ++r) {
        threads.emplace_back([&d, &done] {
            while (!done.load(std::memory_order_relaxed)) {
                for (int i = 0; i < 100; ++i)
                    d.find(i);
            }
        });
    }

    // Join writers
    threads[0].join();
    threads[1].join();
    done.store(true, std::memory_order_relaxed);
    threads[2].join();
    threads[3].join();

    CHECK(d.size() == 2 * kPerWriter);
}

TEST_CASE("ordered_dict_lf: concurrent inserts — disjoint keys") {
    thetis::ordered_dict_lf<int, int> d;
    constexpr int kThreads = 4;
    constexpr int kPerThread = 2000;

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&d, t] {
            int base = t * kPerThread;
            for (int i = 0; i < kPerThread; ++i)
                d.insert(base + i, i);
        });
    }
    for (auto& th : threads) th.join();

    CHECK(d.size() == kThreads * kPerThread);
    for (int i = 0; i < kThreads * kPerThread; ++i)
        CHECK(d.contains(i));
}

TEST_CASE("ordered_dict_lf: concurrent reads") {
    thetis::ordered_dict_lf<int, int> d;
    for (int i = 0; i < 1000; ++i)
        d.insert(i, i * 10);

    std::vector<std::thread> threads;
    for (int t = 0; t < 3; ++t) {
        threads.emplace_back([&d] {
            for (int i = 0; i < 1000; ++i) {
                auto v = d.find(i);
                CHECK(v.has_value());
                CHECK(*v == i * 10);
            }
        });
    }
    for (auto& th : threads) th.join();
}

TEST_CASE("ordered_dict_lf: concurrent insert + read same keys") {
    thetis::ordered_dict_lf<int, int> d;
    constexpr int kItems = 2000;

    std::atomic<bool> writer_done{false};

    std::thread writer([&] {
        for (int round = 0; round < 3; ++round) {
            for (int i = 0; i < kItems; ++i)
                d.insert(i, round);
        }
        writer_done.store(true, std::memory_order_release);
    });

    std::thread reader([&] {
        while (!writer_done.load(std::memory_order_acquire)) {
            for (int i = 0; i < kItems; ++i) {
                auto v = d.find(i);
                if (v.has_value()) {
                    CHECK(*v >= 0);
                    CHECK(*v <= 2);
                }
            }
        }
    });

    writer.join();
    reader.join();
}

TEST_CASE("ordered_dict_lf: concurrent insert + erase") {
    thetis::ordered_dict_lf<int, int> d;
    constexpr int kItems = 2000;

    // Pre-populate erase range
    for (int i = 0; i < kItems; ++i)
        d.insert(i, i);

    std::thread inserter([&] {
        for (int i = kItems; i < 2 * kItems; ++i)
            d.insert(i, i);
    });

    std::thread eraser([&] {
        for (int i = 0; i < kItems; ++i)
            d.erase(i);
    });

    inserter.join();
    eraser.join();

    // All erased keys gone, all inserted keys present
    for (int i = 0; i < kItems; ++i)
        CHECK_FALSE(d.contains(i));
    for (int i = kItems; i < 2 * kItems; ++i)
        CHECK(d.contains(i));
}

// ============================================================================
// Performance benchmark
// ============================================================================

TEST_CASE("ordered_dict_lf: throughput benchmark" * doctest::skip(false)) {
    thetis::ordered_dict_lf<int, int> d;
    constexpr int kThreads = 4;
    constexpr int kOps     = 100'000;

    auto start = std::chrono::steady_clock::now();

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&d, t] {
            int base = t * kOps;
            for (int i = 0; i < kOps; ++i) {
                d.insert(base + i, i);
                d.find(base + i);
            }
        });
    }
    for (auto& th : threads) th.join();

    auto end = std::chrono::steady_clock::now();
    double secs = std::chrono::duration<double>(end - start).count();
    double total_ops = kThreads * kOps * 2.0; // insert + find
    double mops = total_ops / secs / 1e6;

    MESSAGE("LF skip list: " << mops << " M ops/sec (" << kThreads
            << " threads, " << kOps << " ops/thread)");
    CHECK(mops > 0);
}
