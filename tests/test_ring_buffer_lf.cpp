#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ring_buffer_lf.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

// ── Single-threaded tests ────────────────────────────────────────────────────

TEST_CASE("ring_buffer_lf: construction") {
    thetis::ring_buffer_lf<int, 8> rb;
    CHECK(rb.empty());
    CHECK_FALSE(rb.full());
    CHECK(rb.size() == 0);
    CHECK(rb.capacity() == 8);
}

TEST_CASE("ring_buffer_lf: basic push/pop FIFO") {
    thetis::ring_buffer_lf<int, 4> rb;

    REQUIRE(rb.try_push(10));
    REQUIRE(rb.try_push(20));
    REQUIRE(rb.try_push(30));
    REQUIRE(rb.try_push(40));
    CHECK(rb.full());
    CHECK(rb.size() == 4);

    // Full — push should fail
    CHECK_FALSE(rb.try_push(50));

    // Pop in FIFO order
    auto v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == 10);

    v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == 20);

    v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == 30);

    v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == 40);

    // Empty — pop should fail
    CHECK_FALSE(rb.try_pop().has_value());
    CHECK(rb.empty());
}

TEST_CASE("ring_buffer_lf: wraparound") {
    thetis::ring_buffer_lf<int, 4> rb;

    for (int round = 0; round < 4; ++round) {
        for (int i = 0; i < 4; ++i)
            REQUIRE(rb.try_push(round * 100 + i));
        CHECK(rb.full());
        for (int i = 0; i < 4; ++i) {
            auto v = rb.try_pop();
            REQUIRE(v.has_value());
            CHECK(*v == round * 100 + i);
        }
        CHECK(rb.empty());
    }
}

TEST_CASE("ring_buffer_lf: move semantics") {
    thetis::ring_buffer_lf<std::string, 2> rb;
    std::string s = "hello";
    REQUIRE(rb.try_push(std::move(s)));
    auto v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == "hello");
}

// ── Multi-threaded tests ─────────────────────────────────────────────────────

TEST_CASE("ring_buffer_lf: SPSC producer-consumer") {
    constexpr int kItems = 100000;
    thetis::ring_buffer_lf<int, 1024> rb;

    std::thread producer([&] {
        for (int i = 0; i < kItems; ++i)
            while (!rb.try_push(i)) {}
    });

    std::vector<int> consumed;
    consumed.reserve(kItems);

    std::thread consumer([&] {
        while (static_cast<int>(consumed.size()) < kItems) {
            auto v = rb.try_pop();
            if (v.has_value())
                consumed.push_back(*v);
        }
    });

    producer.join();
    consumer.join();

    REQUIRE(static_cast<int>(consumed.size()) == kItems);
    for (int i = 0; i < kItems; ++i)
        CHECK(consumed[static_cast<std::size_t>(i)] == i);
}

TEST_CASE("ring_buffer_lf: MPMC 4 producers 4 consumers") {
    constexpr int kPerProducer = 25000;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;
    constexpr int kTotal = kPerProducer * kProducers;

    thetis::ring_buffer_lf<int, 1024> rb;
    std::atomic<int> produced{0};
    std::atomic<int> consumed_count{0};
    std::vector<std::atomic<int>> seen(static_cast<std::size_t>(kTotal));

    auto producer = [&](int base) {
        for (int i = 0; i < kPerProducer; ++i) {
            int val = base + i;
            while (!rb.try_push(val)) {}
            produced.fetch_add(1, std::memory_order_relaxed);
        }
    };

    auto consumer = [&] {
        while (consumed_count.load(std::memory_order_relaxed) < kTotal) {
            auto v = rb.try_pop();
            if (v.has_value()) {
                seen[static_cast<std::size_t>(*v)].fetch_add(
                    1, std::memory_order_relaxed);
                consumed_count.fetch_add(1, std::memory_order_relaxed);
            }
        }
    };

    std::vector<std::thread> threads;
    for (int p = 0; p < kProducers; ++p)
        threads.emplace_back(producer, p * kPerProducer);
    for (int c = 0; c < kConsumers; ++c)
        threads.emplace_back(consumer);

    for (auto& t : threads)
        t.join();

    CHECK(consumed_count.load() == kTotal);
    for (int i = 0; i < kTotal; ++i)
        CHECK(seen[static_cast<std::size_t>(i)].load() == 1);
}

// ── Performance benchmark ────────────────────────────────────────────────────

TEST_CASE("ring_buffer_lf: throughput benchmark SPSC") {
    constexpr int kItems = 1000000;
    thetis::ring_buffer_lf<std::uint64_t, 4096> rb;

    auto t0 = std::chrono::high_resolution_clock::now();

    std::thread producer([&] {
        for (int i = 0; i < kItems; ++i)
            while (!rb.try_push(static_cast<std::uint64_t>(i))) {}
    });

    std::uint64_t sum = 0;
    std::thread consumer([&] {
        for (int i = 0; i < kItems; ++i) {
            std::optional<std::uint64_t> v;
            while (!(v = rb.try_pop())) {}
            sum += *v;
        }
    });

    producer.join();
    consumer.join();

    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double mops = kItems / 1000.0 / ms;

    std::printf("  [ring_buffer_lf SPSC] %d ops in %.1f ms = %.1f M ops/sec\n",
                kItems, ms, mops);

    // Verify correctness
    CHECK(sum == static_cast<std::uint64_t>(kItems) * (kItems - 1) / 2);
}

TEST_CASE("ring_buffer_lf: throughput benchmark MPMC") {
    constexpr int kPerThread = 250000;
    constexpr int kThreads = 4;
    thetis::ring_buffer_lf<std::uint64_t, 4096> rb;

    auto t0 = std::chrono::high_resolution_clock::now();
    std::atomic<int> consumed_total{0};

    auto producer = [&](int base) {
        for (int i = 0; i < kPerThread; ++i)
            while (!rb.try_push(static_cast<std::uint64_t>(base + i))) {}
    };

    auto consumer = [&] {
        while (consumed_total.load(std::memory_order_relaxed)
                   < kPerThread * kThreads) {
            if (rb.try_pop().has_value())
                consumed_total.fetch_add(1, std::memory_order_relaxed);
        }
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back(producer, t * kPerThread);
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back(consumer);
    for (auto& th : threads)
        th.join();

    auto t1 = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double mops = (kPerThread * kThreads) / 1000.0 / ms;

    std::printf("  [ring_buffer_lf MPMC 4p4c] %d ops in %.1f ms = %.1f M ops/sec\n",
                kPerThread * kThreads, ms, mops);

    CHECK(consumed_total.load() == kPerThread * kThreads);
}
