#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ring_buffer.hpp>
#include <thetis/ring_buffer_lf.hpp>
#include <thetis/ring_buffer_wf.hpp>
#include <thetis/ring_buffer_spsc.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// ── Single-threaded tests ────────────────────────────────────────────────────

TEST_CASE("ring_buffer_spsc: construction") {
    thetis::ring_buffer_spsc<int, 8> rb;
    CHECK(rb.empty());
    CHECK_FALSE(rb.full());
    CHECK(rb.size() == 0);
    CHECK(rb.capacity() == 8);
}

TEST_CASE("ring_buffer_spsc: basic push/pop FIFO") {
    thetis::ring_buffer_spsc<int, 4> rb;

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

TEST_CASE("ring_buffer_spsc: wraparound") {
    thetis::ring_buffer_spsc<int, 4> rb;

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

TEST_CASE("ring_buffer_spsc: move semantics") {
    thetis::ring_buffer_spsc<std::string, 2> rb;
    std::string s = "hello";
    REQUIRE(rb.try_push(std::move(s)));
    auto v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == "hello");
}

// ── Multi-threaded (SPSC) tests ──────────────────────────────────────────────

TEST_CASE("ring_buffer_spsc: SPSC producer-consumer correctness") {
    constexpr int kItems = 100000;
    thetis::ring_buffer_spsc<int, 1024> rb;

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

TEST_CASE("ring_buffer_spsc: SPSC high-volume correctness") {
    constexpr int kItems = 1'000'000;
    thetis::ring_buffer_spsc<std::uint64_t, 4096> rb;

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

    CHECK(sum == static_cast<std::uint64_t>(kItems) * (kItems - 1) / 2);
}

// ── Performance benchmarks ───────────────────────────────────────────────────

TEST_CASE("ring_buffer_spsc: throughput benchmark") {
    constexpr int kItems = 1'000'000;
    thetis::ring_buffer_spsc<std::uint64_t, 4096> rb;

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

    std::printf("  [ring_buffer_spsc SPSC] %d ops in %.1f ms = %.1f M ops/sec\n",
                kItems, ms, mops);

    CHECK(sum == static_cast<std::uint64_t>(kItems) * (kItems - 1) / 2);
}

// ── SPSC comparison: all ring buffer variants ────────────────────────────────

TEST_CASE("ring_buffer_spsc: SPSC comparison all variants" * doctest::skip(false)) {
    constexpr int kItems = 1'000'000;

    auto bench_spsc = [](auto& rb, const char* label) {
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
        (void)sum;

        auto t1 = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        double mops = kItems / 1000.0 / ms;
        std::printf("  [SPSC %-16s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                    label, kItems, ms, mops);
        return mops;
    };

    thetis::ring_buffer<std::uint64_t, 4096>      locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096>   lf;
    thetis::ring_buffer_wf<std::uint64_t, 4096>   wf;
    thetis::ring_buffer_spsc<std::uint64_t, 4096>  spsc;

    double m_locked = bench_spsc(locked, "lock-based");
    double m_lf     = bench_spsc(lf,     "lock-free");
    double m_wf     = bench_spsc(wf,     "wait-free");
    double m_spsc   = bench_spsc(spsc,   "spsc-cached");

    CHECK(m_locked > 0);
    CHECK(m_lf > 0);
    CHECK(m_wf > 0);
    CHECK(m_spsc > 0);
}

// ── Sequential throughput comparison ─────────────────────────────────────────

TEST_CASE("ring_buffer_spsc: sequential throughput comparison" * doctest::skip(false)) {
    constexpr int kItems = 1'000'000;

    auto bench_seq = [](auto& rb, const char* label) {
        auto t0 = std::chrono::high_resolution_clock::now();

        for (int i = 0; i < kItems; ++i) {
            while (!rb.try_push(static_cast<std::uint64_t>(i))) {}
            auto v = rb.try_pop();
            (void)v;
        }

        auto t1 = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        double mops = (kItems * 2) / 1000.0 / ms;
        std::printf("  [SEQ  %-16s] %d op-pairs in %6.1f ms = %6.1f M ops/sec\n",
                    label, kItems, ms, mops);
        return mops;
    };

    thetis::ring_buffer<std::uint64_t, 4096>      locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096>   lf;
    thetis::ring_buffer_wf<std::uint64_t, 4096>   wf;
    thetis::ring_buffer_spsc<std::uint64_t, 4096>  spsc;

    double m_locked = bench_seq(locked, "lock-based");
    double m_lf     = bench_seq(lf,     "lock-free");
    double m_wf     = bench_seq(wf,     "wait-free");
    double m_spsc   = bench_seq(spsc,   "spsc-cached");

    CHECK(m_locked > 0);
    CHECK(m_lf > 0);
    CHECK(m_wf > 0);
    CHECK(m_spsc > 0);
}
