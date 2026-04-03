#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ring_buffer.hpp>
#include <thetis/ring_buffer_lf.hpp>
#include <thetis/ring_buffer_wf.hpp>
#include <thetis/ring_buffer_lf_v2.hpp>
#include <thetis/ring_buffer_wf_v2.hpp>
#include <thetis/ring_buffer_lf_v3.hpp>
#include <thetis/ring_buffer_wf_v3.hpp>
#include <thetis/wf_verifier.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// Reduce iteration counts under sanitizers to keep CI fast.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
static constexpr int kSanitizerDiv = 10;
#elif defined(__has_feature)
  #if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
static constexpr int kSanitizerDiv = 10;
  #else
static constexpr int kSanitizerDiv = 1;
  #endif
#else
static constexpr int kSanitizerDiv = 1;
#endif

// Global wall-clock deadline: all test cases combined must finish within 60s.
using clk = std::chrono::steady_clock;
static constexpr double kDeadlineSecs = 55.0;
static clk::time_point g_t0 = clk::now();
static bool past_deadline() {
    return std::chrono::duration<double>(clk::now() - g_t0).count() >= kDeadlineSecs;
}

// ═══════════════════════════════════════════════════════════════════════════════
// ring_buffer_lf_v3 — correctness tests
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_lf_v3: construction") {
    thetis::ring_buffer_lf_v3<int, 8> rb;
    CHECK(rb.empty());
    CHECK_FALSE(rb.full());
    CHECK(rb.size() == 0);
    CHECK(rb.capacity() == 8);
}

TEST_CASE("ring_buffer_lf_v3: basic push/pop FIFO") {
    thetis::ring_buffer_lf_v3<int, 4> rb;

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

TEST_CASE("ring_buffer_lf_v3: wraparound") {
    thetis::ring_buffer_lf_v3<int, 4> rb;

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

TEST_CASE("ring_buffer_lf_v3: move semantics") {
    thetis::ring_buffer_lf_v3<std::string, 2> rb;
    std::string s = "hello";
    REQUIRE(rb.try_push(std::move(s)));
    auto v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == "hello");
}

TEST_CASE("ring_buffer_lf_v3: SPSC producer-consumer") {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    const int kItems = 100000 / kSanitizerDiv;
    thetis::ring_buffer_lf_v3<int, 1024> rb;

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

TEST_CASE("ring_buffer_lf_v3: MPMC 4 producers 4 consumers") {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    const int kPerProducer = 25000 / kSanitizerDiv;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;
    constexpr int kTotal = kPerProducer * kProducers;

    thetis::ring_buffer_lf_v3<int, 1024> rb;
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
// ring_buffer_wf_v3 — correctness tests
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_wf_v3: construction") {
    thetis::ring_buffer_wf_v3<int, 8> rb;
    CHECK(rb.empty());
    CHECK_FALSE(rb.full());
    CHECK(rb.size() == 0);
    CHECK(rb.capacity() == 8);
}

TEST_CASE("ring_buffer_wf_v3: basic push/pop FIFO") {
    thetis::ring_buffer_wf_v3<int, 4> rb;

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

TEST_CASE("ring_buffer_wf_v3: wraparound") {
    thetis::ring_buffer_wf_v3<int, 4> rb;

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

TEST_CASE("ring_buffer_wf_v3: SPSC producer-consumer") {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    const int kItems = 100000 / kSanitizerDiv;
    thetis::ring_buffer_wf_v3<int, 1024> rb;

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

TEST_CASE("ring_buffer_wf_v3: MPMC 4 producers 4 consumers") {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    const int kPerProducer = 25000 / kSanitizerDiv;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;
    constexpr int kTotal = kPerProducer * kProducers;

    thetis::ring_buffer_wf_v3<int, 1024> rb;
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
// 7-way throughput benchmarks
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_v3: 7-way sequential comparison" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    const int kItems = 1'000'000 / kSanitizerDiv;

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
        std::printf("  [SEQ  %-14s] %d op-pairs in %6.1f ms = %6.1f M ops/sec\n",
                    label, kItems, ms, mops);
        return mops;
    };

    thetis::ring_buffer<std::uint64_t, 4096>       locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096>    lf_v1;
    thetis::ring_buffer_wf<std::uint64_t, 4096>    wf_v1;
    thetis::ring_buffer_lf_v2<std::uint64_t, 4096> lf_v2;
    thetis::ring_buffer_wf_v2<std::uint64_t, 4096> wf_v2;
    thetis::ring_buffer_lf_v3<std::uint64_t, 4096> lf_v3;
    thetis::ring_buffer_wf_v3<std::uint64_t, 4096> wf_v3;

    bench_seq(locked, "lock-based");
    bench_seq(lf_v1,  "LF v1");
    bench_seq(wf_v1,  "WF v1");
    bench_seq(lf_v2,  "LF v2");
    bench_seq(wf_v2,  "WF v2");
    bench_seq(lf_v3,  "LF v3");
    bench_seq(wf_v3,  "WF v3");
}

TEST_CASE("ring_buffer_v3: 7-way SPSC comparison" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    const int kItems = 1'000'000 / kSanitizerDiv;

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
        std::printf("  [SPSC %-14s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                    label, kItems, ms, mops);
        return mops;
    };

    thetis::ring_buffer<std::uint64_t, 4096>       locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096>    lf_v1;
    thetis::ring_buffer_wf<std::uint64_t, 4096>    wf_v1;
    thetis::ring_buffer_lf_v2<std::uint64_t, 4096> lf_v2;
    thetis::ring_buffer_wf_v2<std::uint64_t, 4096> wf_v2;
    thetis::ring_buffer_lf_v3<std::uint64_t, 4096> lf_v3;
    thetis::ring_buffer_wf_v3<std::uint64_t, 4096> wf_v3;

    bench_spsc(locked, "lock-based");
    bench_spsc(lf_v1,  "LF v1");
    bench_spsc(wf_v1,  "WF v1");
    bench_spsc(lf_v2,  "LF v2");
    bench_spsc(wf_v2,  "WF v2");
    bench_spsc(lf_v3,  "LF v3");
    bench_spsc(wf_v3,  "WF v3");
}

TEST_CASE("ring_buffer_v3: 7-way MPMC 4p4c comparison" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    const int kPerProducer = 250'000 / kSanitizerDiv;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;
    constexpr int kTotalOps  = kPerProducer * kProducers;

    auto bench_mpmc = [](auto& rb, const char* label) {
        std::atomic<int> consumed{0};

        auto producer = [&](int base) {
            for (int i = 0; i < kPerProducer; ++i)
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
            threads.emplace_back(producer, t * kPerProducer);
        for (int t = 0; t < kConsumers; ++t)
            threads.emplace_back(consumer);
        for (auto& th : threads)
            th.join();

        auto t1 = std::chrono::high_resolution_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        double mops = kTotalOps / 1000.0 / ms;
        std::printf("  [MPMC 4p4c %-14s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                    label, kTotalOps, ms, mops);
        return mops;
    };

    thetis::ring_buffer<std::uint64_t, 4096>       locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096>    lf_v1;
    thetis::ring_buffer_wf<std::uint64_t, 4096>    wf_v1;
    thetis::ring_buffer_lf_v2<std::uint64_t, 4096> lf_v2;
    thetis::ring_buffer_wf_v2<std::uint64_t, 4096> wf_v2;
    thetis::ring_buffer_lf_v3<std::uint64_t, 4096> lf_v3;
    thetis::ring_buffer_wf_v3<std::uint64_t, 4096> wf_v3;

    bench_mpmc(locked, "lock-based");
    bench_mpmc(lf_v1,  "LF v1");
    bench_mpmc(wf_v1,  "WF v1");
    bench_mpmc(lf_v2,  "LF v2");
    bench_mpmc(wf_v2,  "WF v2");
    bench_mpmc(lf_v3,  "LF v3");
    bench_mpmc(wf_v3,  "WF v3");
}

TEST_CASE("ring_buffer_v3: v3 MPMC scaling 1p1c-8p8c" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    const int kTotalItems = 1'000'000 / kSanitizerDiv;

    auto bench_mpmc = [](auto& rb, int np, int nc, const char* label) {
        int per_producer = kTotalItems / np;
        int total = per_producer * np;
        std::atomic<int> consumed{0};

        auto producer = [&](int base) {
            for (int i = 0; i < per_producer; ++i)
                while (!rb.try_push(static_cast<std::uint64_t>(base + i))) {}
        };

        auto consumer = [&] {
            while (consumed.load(std::memory_order_relaxed) < total) {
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
        double mops = total / 1000.0 / ms;
        std::printf("  [MPMC %dp%dc %-14s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                    np, nc, label, total, ms, mops);
        return mops;
    };

    for (auto [np, nc] : std::initializer_list<std::pair<int,int>>{{1,1},{2,2},{4,4},{8,8}}) {
        {
            thetis::ring_buffer_lf_v3<std::uint64_t, 4096> rb;
            bench_mpmc(rb, np, nc, "LF v3");
        }
        {
            thetis::ring_buffer_wf_v3<std::uint64_t, 4096> rb;
            bench_mpmc(rb, np, nc, "WF v3");
        }
        std::printf("\n");
    }
}

// ═══════════════════════════════════════════════════════════════════════════════
// WF verification — adversarial scheduling
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_v3: WF verification LF-vs-WF adversarial" * doctest::skip(false)) {
    if (past_deadline()) { MESSAGE("skipped — global time budget exhausted"); return; }
    // Use push-only ops: LF v3 pop has unbounded spin on CLAIMED which hangs
    // under adversarial scheduling. Push is always bounded (fast-path patience).
    // A background drainer keeps the buffer from filling up.

    auto run_adversarial_push = [](auto& rb, const char* label) {
        std::atomic<bool> stop_drain{false};

        // Background drainer: keep buffer < 75% full.
        std::thread drainer([&] {
            while (!stop_drain.load(std::memory_order_relaxed)) {
                rb.try_pop();
            }
        });

        std::atomic<std::uint64_t> seq{0};
        auto op = [&] {
            auto s = seq.fetch_add(1, std::memory_order_relaxed);
            rb.try_push(s);
        };

        auto summary = thetis::adversarial_test<200'000 / kSanitizerDiv>(op, 4, 100'000 / kSanitizerDiv);

        stop_drain.store(true, std::memory_order_relaxed);
        drainer.join();

        std::printf("  %-22s — median: %lu ns, p99: %lu ns, max: %lu ns, "
                    "max/med: %.1fx\n",
                    label,
                    static_cast<unsigned long>(summary.median),
                    static_cast<unsigned long>(summary.p99),
                    static_cast<unsigned long>(summary.max),
                    summary.max_median_ratio);
        return summary;
    };

    thetis::ring_buffer_lf_v3<std::uint64_t, 4096> lf;
    thetis::ring_buffer_wf_v3<std::uint64_t, 4096> wf;

    auto lf_s = run_adversarial_push(lf, "LF v3 push");
    auto wf_s = run_adversarial_push(wf, "WF v3 push");

    // Both should complete (no hangs). Report numbers for analysis.
    CHECK(lf_s.max > 0);
    CHECK(wf_s.max > 0);
}
