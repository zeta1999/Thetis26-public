#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ring_buffer.hpp>
#include <thetis/ring_buffer_lf.hpp>
#include <thetis/ring_buffer_wf.hpp>
#include <thetis/ring_buffer_lf_v2.hpp>
#include <thetis/ring_buffer_wf_v2.hpp>
#include <thetis/ring_buffer_spsc.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// ═══════════════════════════════════════════════════════════════════════════════
// ring_buffer_lf_v2 — correctness tests
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_lf_v2: construction") {
    thetis::ring_buffer_lf_v2<int, 8> rb;
    CHECK(rb.empty());
    CHECK_FALSE(rb.full());
    CHECK(rb.size() == 0);
    CHECK(rb.capacity() == 8);
}

TEST_CASE("ring_buffer_lf_v2: basic push/pop FIFO") {
    thetis::ring_buffer_lf_v2<int, 4> rb;

    REQUIRE(rb.try_push(10));
    REQUIRE(rb.try_push(20));
    REQUIRE(rb.try_push(30));
    REQUIRE(rb.try_push(40));

    // Full — push should fail
    CHECK_FALSE(rb.try_push(50));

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

    CHECK_FALSE(rb.try_pop().has_value());
}

TEST_CASE("ring_buffer_lf_v2: wraparound") {
    thetis::ring_buffer_lf_v2<int, 4> rb;

    for (int round = 0; round < 4; ++round) {
        for (int i = 0; i < 4; ++i)
            REQUIRE(rb.try_push(round * 100 + i));
        for (int i = 0; i < 4; ++i) {
            auto v = rb.try_pop();
            REQUIRE(v.has_value());
            CHECK(*v == round * 100 + i);
        }
        CHECK(rb.empty());
    }
}

TEST_CASE("ring_buffer_lf_v2: move semantics") {
    thetis::ring_buffer_lf_v2<std::string, 2> rb;
    std::string s = "hello";
    REQUIRE(rb.try_push(std::move(s)));
    auto v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == "hello");
}

TEST_CASE("ring_buffer_lf_v2: SPSC producer-consumer") {
    constexpr int kItems = 100000;
    thetis::ring_buffer_lf_v2<int, 1024> rb;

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

TEST_CASE("ring_buffer_lf_v2: MPMC 4 producers 4 consumers") {
    constexpr int kPerProducer = 25000;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;
    constexpr int kTotal = kPerProducer * kProducers;

    thetis::ring_buffer_lf_v2<int, 1024> rb;
    std::atomic<int> consumed_count{0};
    std::vector<std::atomic<int>> seen(static_cast<std::size_t>(kTotal));

    auto producer = [&](int base) {
        for (int i = 0; i < kPerProducer; ++i) {
            int val = base + i;
            while (!rb.try_push(val)) {}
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

// ═══════════════════════════════════════════════════════════════════════════════
// ring_buffer_wf_v2 — correctness tests
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_wf_v2: construction") {
    thetis::ring_buffer_wf_v2<int, 8> rb;
    CHECK(rb.empty());
    CHECK_FALSE(rb.full());
    CHECK(rb.size() == 0);
    CHECK(rb.capacity() == 8);
}

TEST_CASE("ring_buffer_wf_v2: basic push/pop FIFO") {
    thetis::ring_buffer_wf_v2<int, 4> rb;

    REQUIRE(rb.try_push(10));
    REQUIRE(rb.try_push(20));
    REQUIRE(rb.try_push(30));
    REQUIRE(rb.try_push(40));

    CHECK_FALSE(rb.try_push(50));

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

    CHECK_FALSE(rb.try_pop().has_value());
}

TEST_CASE("ring_buffer_wf_v2: wraparound") {
    thetis::ring_buffer_wf_v2<int, 4> rb;

    for (int round = 0; round < 4; ++round) {
        for (int i = 0; i < 4; ++i)
            REQUIRE(rb.try_push(round * 100 + i));
        for (int i = 0; i < 4; ++i) {
            auto v = rb.try_pop();
            REQUIRE(v.has_value());
            CHECK(*v == round * 100 + i);
        }
        CHECK(rb.empty());
    }
}

TEST_CASE("ring_buffer_wf_v2: SPSC producer-consumer") {
    constexpr int kItems = 100000;
    thetis::ring_buffer_wf_v2<int, 1024> rb;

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

TEST_CASE("ring_buffer_wf_v2: MPMC 4 producers 4 consumers") {
    constexpr int kPerProducer = 25000;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;
    constexpr int kTotal = kPerProducer * kProducers;

    thetis::ring_buffer_wf_v2<int, 1024> rb;
    std::atomic<int> consumed_count{0};
    std::vector<std::atomic<int>> seen(static_cast<std::size_t>(kTotal));

    auto producer = [&](int base) {
        for (int i = 0; i < kPerProducer; ++i) {
            int val = base + i;
            while (!rb.try_push(val)) {}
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

// ═══════════════════════════════════════════════════════════════════════════════
// N-way comparison benchmarks
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_v2: SPSC comparison" * doctest::skip(false)) {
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

    thetis::ring_buffer<std::uint64_t, 4096>       locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096>    lf_v1;
    thetis::ring_buffer_wf<std::uint64_t, 4096>    wf_v1;
    thetis::ring_buffer_lf_v2<std::uint64_t, 4096> lf_v2;
    thetis::ring_buffer_wf_v2<std::uint64_t, 4096> wf_v2;
    thetis::ring_buffer_spsc<std::uint64_t, 4096>  spsc;

    double m_locked = bench_spsc(locked, "lock-based");
    double m_lf_v1  = bench_spsc(lf_v1,  "LF-v1 (Vyukov)");
    double m_wf_v1  = bench_spsc(wf_v1,  "WF-v1 (CAS)");
    double m_lf_v2  = bench_spsc(lf_v2,  "LF-v2 (aligned)");
    double m_wf_v2  = bench_spsc(wf_v2,  "WF-v2 (aligned)");
    double m_spsc   = bench_spsc(spsc,   "SPSC-cached");

    CHECK(m_locked > 0);
    CHECK(m_lf_v1 > 0);
    CHECK(m_wf_v1 > 0);
    CHECK(m_lf_v2 > 0);
    CHECK(m_wf_v2 > 0);
    CHECK(m_spsc > 0);
}

TEST_CASE("ring_buffer_v2: MPMC 4p4c comparison" * doctest::skip(false)) {
    constexpr int kPerThread = 250'000;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;
    constexpr int kTotalOps  = kPerThread * kProducers;

    auto bench_mpmc = [](auto& rb, const char* label) {
        std::atomic<int> consumed{0};

        auto producer = [&](int base) {
            for (int i = 0; i < kPerThread; ++i)
                while (!rb.try_push(static_cast<std::uint64_t>(base + i))) {}
        };

        auto consumer = [&] {
            while (consumed.load(std::memory_order_relaxed) < kTotalOps) {
                if (rb.try_pop().has_value())
                    consumed.fetch_add(1, std::memory_order_relaxed);
            }
        };

        auto t0 = std::chrono::high_resolution_clock::now();

        std::vector<std::thread> threads;
        for (int t = 0; t < kProducers; ++t)
            threads.emplace_back(producer, t * kPerThread);
        for (int t = 0; t < kConsumers; ++t)
            threads.emplace_back(consumer);
        for (auto& th : threads)
            th.join();

        auto t1 = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        double mops = kTotalOps / 1000.0 / ms;
        std::printf("  [MPMC 4p4c %-16s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                    label, kTotalOps, ms, mops);
        return mops;
    };

    thetis::ring_buffer<std::uint64_t, 4096>       locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096>    lf_v1;
    thetis::ring_buffer_wf<std::uint64_t, 4096>    wf_v1;
    thetis::ring_buffer_lf_v2<std::uint64_t, 4096> lf_v2;
    thetis::ring_buffer_wf_v2<std::uint64_t, 4096> wf_v2;

    double m_locked = bench_mpmc(locked, "lock-based");
    double m_lf_v1  = bench_mpmc(lf_v1,  "LF-v1 (Vyukov)");
    double m_wf_v1  = bench_mpmc(wf_v1,  "WF-v1 (CAS)");
    double m_lf_v2  = bench_mpmc(lf_v2,  "LF-v2 (aligned)");
    double m_wf_v2  = bench_mpmc(wf_v2,  "WF-v2 (aligned)");

    CHECK(m_locked > 0);
    CHECK(m_lf_v1 > 0);
    CHECK(m_wf_v1 > 0);
    CHECK(m_lf_v2 > 0);
    CHECK(m_wf_v2 > 0);
}

TEST_CASE("ring_buffer_v2: MPMC scaling 1p1c-2p2c-4p4c" * doctest::skip(false)) {
    constexpr int kTotalItems = 1'000'000;

    auto bench_mpmc = [](auto& rb, int np, int nc, const char* label) {
        int per_producer = kTotalItems / np;
        std::atomic<int> consumed{0};

        auto producer = [&](int base) {
            for (int i = 0; i < per_producer; ++i)
                while (!rb.try_push(static_cast<std::uint64_t>(base + i))) {}
        };

        auto consumer = [&] {
            while (consumed.load(std::memory_order_relaxed) < kTotalItems) {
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
        double mops = kTotalItems / 1000.0 / ms;
        std::printf("  [MPMC %dp%dc %-16s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                    np, nc, label, kTotalItems, ms, mops);
        return mops;
    };

    for (auto [np, nc] : std::initializer_list<std::pair<int,int>>{{1,1},{2,2},{4,4}}) {
        {
            thetis::ring_buffer<std::uint64_t, 4096> rb;
            bench_mpmc(rb, np, nc, "lock-based");
        }
        {
            thetis::ring_buffer_lf<std::uint64_t, 4096> rb;
            bench_mpmc(rb, np, nc, "LF-v1 (Vyukov)");
        }
        {
            thetis::ring_buffer_wf<std::uint64_t, 4096> rb;
            bench_mpmc(rb, np, nc, "WF-v1 (CAS)");
        }
        {
            thetis::ring_buffer_lf_v2<std::uint64_t, 4096> rb;
            bench_mpmc(rb, np, nc, "LF-v2 (aligned)");
        }
        {
            thetis::ring_buffer_wf_v2<std::uint64_t, 4096> rb;
            bench_mpmc(rb, np, nc, "WF-v2 (aligned)");
        }
        std::printf("\n");
    }
}
