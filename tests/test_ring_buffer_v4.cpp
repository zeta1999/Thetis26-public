#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ring_buffer.hpp>
#include <thetis/ring_buffer_lf.hpp>
#include <thetis/ring_buffer_wf.hpp>
#include <thetis/ring_buffer_lf_v2.hpp>
#include <thetis/ring_buffer_wf_v2.hpp>
#include <thetis/ring_buffer_lf_v3.hpp>
#include <thetis/ring_buffer_wf_v3.hpp>
#include <thetis/ring_buffer_spsc.hpp>
#include <thetis/ring_buffer_v4.hpp>
#include <thetis/ring_buffer_wf_v4.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <thread>
#include <vector>

// Sanitizers and coverage builds are ~5-10x slower; scale workloads down.
#if !defined(__has_feature)
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || \
    (__has_feature(address_sanitizer) || __has_feature(thread_sanitizer)) || \
    !defined(NDEBUG)
static constexpr int kSanitizerDiv = 10;
#elif defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
// BSD CI runs under QEMU emulation — ~5-10x slower than native.
static constexpr int kSanitizerDiv = 10;
#else
static constexpr int kSanitizerDiv = 1;
#endif

// Scale factor for benchmarks: full 1M for bare-metal, 100K for CI/VMs.
// Override with -DTHETIS_BENCH_SCALE=... at compile time.
#ifndef THETIS_BENCH_SCALE
#define THETIS_BENCH_SCALE (100'000 / kSanitizerDiv)
#endif

// ═══════════════════════════════════════════════════════════════════════════════
// Step 1.1 — Mode detection tests
// ═══════════════════════════════════════════════════════════════════════════════

using rb_mode = thetis::rb_mode;

TEST_CASE("ring_buffer_v4: initial mode is unknown") {
    thetis::ring_buffer_v4<int, 64> rb;
    CHECK(rb.mode() == rb_mode::unknown);
}

TEST_CASE("ring_buffer_v4: single thread push+pop → SPSC") {
    thetis::ring_buffer_v4<int, 64> rb;

    // Push registers push_owner, but pop_owner not yet set → stays unknown
    REQUIRE(rb.try_push(1));
    // After push only, pop_owner is still 0, so mode is still unknown
    // (SPSC requires both sides registered)

    auto v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == 1);

    // Now both push_owner and pop_owner are registered by the same thread
    // → mode should be SPSC
    CHECK(rb.mode() == rb_mode::spsc);
}

TEST_CASE("ring_buffer_v4: push-only stays unknown") {
    thetis::ring_buffer_v4<int, 64> rb;

    REQUIRE(rb.try_push(1));
    REQUIRE(rb.try_push(2));

    // Only push_owner set, no pop → stays unknown
    CHECK(rb.mode() == rb_mode::unknown);
}

TEST_CASE("ring_buffer_v4: two push threads → MPMC") {
    thetis::ring_buffer_v4<int, 1024> rb;

    std::atomic<bool> ready{false};
    std::atomic<int> pushed{0};

    auto pusher = [&] {
        while (!ready.load(std::memory_order_relaxed)) {}
        for (int i = 0; i < 100; ++i) {
            if (rb.try_push(i))
                pushed.fetch_add(1, std::memory_order_relaxed);
        }
    };

    std::thread t1(pusher);
    std::thread t2(pusher);
    ready.store(true, std::memory_order_release);
    t1.join();
    t2.join();

    CHECK(rb.mode() == rb_mode::mpmc);
    CHECK(pushed.load() > 0);
}

TEST_CASE("ring_buffer_v4: two pop threads → MPMC") {
    thetis::ring_buffer_v4<int, 1024> rb;

    // Pre-fill
    for (int i = 0; i < 200; ++i)
        rb.try_push(i);

    std::atomic<bool> ready{false};
    std::atomic<int> popped{0};

    auto popper = [&] {
        while (!ready.load(std::memory_order_relaxed)) {}
        for (int i = 0; i < 100; ++i) {
            if (rb.try_pop().has_value())
                popped.fetch_add(1, std::memory_order_relaxed);
        }
    };

    // Push was done by this (main) thread, but two pop threads:
    std::thread t1(popper);
    std::thread t2(popper);
    ready.store(true, std::memory_order_release);
    t1.join();
    t2.join();

    CHECK(rb.mode() == rb_mode::mpmc);
    CHECK(popped.load() > 0);
}

TEST_CASE("ring_buffer_v4: 1 push thread + 1 pop thread → SPSC") {
    thetis::ring_buffer_v4<int, 1024> rb;

    constexpr int kItems = 10000;

    std::thread producer([&] {
        for (int i = 0; i < kItems; ++i)
            while (!rb.try_push(i))
                std::this_thread::yield();
    });

    std::vector<int> consumed;
    consumed.reserve(kItems);

    std::thread consumer([&] {
        while (static_cast<int>(consumed.size()) < kItems) {
            auto v = rb.try_pop();
            if (v.has_value())
                consumed.push_back(*v);
            else
                std::this_thread::yield();
        }
    });

    producer.join();
    consumer.join();

    CHECK(rb.mode() == rb_mode::spsc);
    REQUIRE(static_cast<int>(consumed.size()) == kItems);
    for (int i = 0; i < kItems; ++i)
        CHECK(consumed[static_cast<std::size_t>(i)] == i);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Step 1.2 — SPSC fast path correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_v4: SPSC FIFO after mode transition") {
    // Single thread: first push+pop triggers unknown→SPSC transition,
    // then subsequent ops use the SPSC cached-index path.
    thetis::ring_buffer_v4<int, 8> rb;

    // First push+pop → transition to SPSC (via MPMC for the first op)
    REQUIRE(rb.try_push(99));
    auto v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == 99);
    CHECK(rb.mode() == rb_mode::spsc);

    // Now in SPSC mode — verify FIFO correctness
    for (int round = 0; round < 10; ++round) {
        for (int i = 0; i < 8; ++i)
            REQUIRE(rb.try_push(round * 100 + i));
        CHECK_FALSE(rb.try_push(999));  // full
        for (int i = 0; i < 8; ++i) {
            auto val = rb.try_pop();
            REQUIRE(val.has_value());
            CHECK(*val == round * 100 + i);
        }
        CHECK_FALSE(rb.try_pop().has_value());  // empty
    }
}

TEST_CASE("ring_buffer_v4: SPSC 100K ops (1p1c threads)") {
    const int kItems = 100'000 / kSanitizerDiv;
    thetis::ring_buffer_v4<int, 1024> rb;

    std::thread producer([&] {
        for (int i = 0; i < kItems; ++i)
            while (!rb.try_push(i))
                std::this_thread::yield();
    });

    std::vector<int> consumed;
    consumed.reserve(kItems);

    std::thread consumer([&] {
        while (static_cast<int>(consumed.size()) < kItems) {
            auto v = rb.try_pop();
            if (v.has_value())
                consumed.push_back(*v);
            else
                std::this_thread::yield();
        }
    });

    producer.join();
    consumer.join();

    CHECK(rb.mode() == rb_mode::spsc);
    REQUIRE(static_cast<int>(consumed.size()) == kItems);
    for (int i = 0; i < kItems; ++i)
        CHECK(consumed[static_cast<std::size_t>(i)] == i);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Step 1.1 — Basic correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_v4: construction") {
    thetis::ring_buffer_v4<int, 8> rb;
    CHECK(rb.empty());
    CHECK_FALSE(rb.full());
    CHECK(rb.size() == 0);
    CHECK(rb.capacity() == 8);
}

TEST_CASE("ring_buffer_v4: basic push/pop FIFO") {
    thetis::ring_buffer_v4<int, 4> rb;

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

TEST_CASE("ring_buffer_v4: wraparound") {
    thetis::ring_buffer_v4<int, 4> rb;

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

TEST_CASE("ring_buffer_v4: MPMC 4p4c correctness") {
    constexpr int kPerProducer = 25000;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;
    constexpr int kTotal = kPerProducer * kProducers;

    thetis::ring_buffer_v4<int, 1024> rb;
    std::atomic<int> consumed_count{0};
    std::vector<std::atomic<int>> seen(static_cast<std::size_t>(kTotal));

    auto producer = [&](int base) {
        for (int i = 0; i < kPerProducer; ++i) {
            int val = base + i;
            while (!rb.try_push(val))
                std::this_thread::yield();
        }
    };

    auto consumer = [&] {
        while (consumed_count.load(std::memory_order_relaxed) < kTotal) {
            auto v = rb.try_pop();
            if (v.has_value()) {
                seen[static_cast<std::size_t>(*v)].fetch_add(
                    1, std::memory_order_relaxed);
                consumed_count.fetch_add(1, std::memory_order_relaxed);
            } else {
                std::this_thread::yield();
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

    CHECK(rb.mode() == rb_mode::mpmc);
    CHECK(consumed_count.load() == kTotal);
    for (int i = 0; i < kTotal; ++i)
        CHECK(seen[static_cast<std::size_t>(i)].load() == 1);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Step 1.6 — WF variant correctness
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_wf_v4: basic push/pop FIFO") {
    thetis::ring_buffer_wf_v4<int, 4> rb;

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

TEST_CASE("ring_buffer_wf_v4: SPSC 100K ops (1p1c)") {
    const int kItems = 100'000 / kSanitizerDiv;
    thetis::ring_buffer_wf_v4<int, 1024> rb;

    std::thread producer([&] {
        for (int i = 0; i < kItems; ++i)
            while (!rb.try_push(i))
                std::this_thread::yield();
    });

    std::vector<int> consumed;
    consumed.reserve(kItems);

    std::thread consumer([&] {
        while (static_cast<int>(consumed.size()) < kItems) {
            auto v = rb.try_pop();
            if (v.has_value())
                consumed.push_back(*v);
            else
                std::this_thread::yield();
        }
    });

    producer.join();
    consumer.join();

    CHECK(rb.mode() == rb_mode::spsc);
    REQUIRE(static_cast<int>(consumed.size()) == kItems);
    for (int i = 0; i < kItems; ++i)
        CHECK(consumed[static_cast<std::size_t>(i)] == i);
}

TEST_CASE("ring_buffer_wf_v4: MPMC 4p4c correctness") {
    constexpr int kPerProducer = 25000;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;
    constexpr int kTotal = kPerProducer * kProducers;

    thetis::ring_buffer_wf_v4<int, 1024> rb;
    std::atomic<int> consumed_count{0};
    std::vector<std::atomic<int>> seen(static_cast<std::size_t>(kTotal));

    auto producer = [&](int base) {
        for (int i = 0; i < kPerProducer; ++i) {
            int val = base + i;
            while (!rb.try_push(val))
                std::this_thread::yield();
        }
    };

    auto consumer = [&] {
        while (consumed_count.load(std::memory_order_relaxed) < kTotal) {
            auto v = rb.try_pop();
            if (v.has_value()) {
                seen[static_cast<std::size_t>(*v)].fetch_add(
                    1, std::memory_order_relaxed);
                consumed_count.fetch_add(1, std::memory_order_relaxed);
            } else {
                std::this_thread::yield();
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

    CHECK(rb.mode() == rb_mode::mpmc);
    CHECK(consumed_count.load() == kTotal);
    for (int i = 0; i < kTotal; ++i)
        CHECK(seen[static_cast<std::size_t>(i)].load() == 1);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Step 1.7 — 9-way throughput benchmarks
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ring_buffer_v4: 9-way sequential comparison" * doctest::skip(false)) {
    constexpr int kItems = THETIS_BENCH_SCALE;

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
    };

    thetis::ring_buffer<std::uint64_t, 4096>       locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096>    lf_v1;
    thetis::ring_buffer_wf<std::uint64_t, 4096>    wf_v1;
    thetis::ring_buffer_lf_v2<std::uint64_t, 4096> lf_v2;
    thetis::ring_buffer_wf_v2<std::uint64_t, 4096> wf_v2;
    thetis::ring_buffer_lf_v3<std::uint64_t, 4096> lf_v3;
    thetis::ring_buffer_wf_v3<std::uint64_t, 4096> wf_v3;
    thetis::ring_buffer_v4<std::uint64_t, 4096>    lf_v4;
    thetis::ring_buffer_wf_v4<std::uint64_t, 4096> wf_v4;

    bench_seq(locked, "lock-based");
    bench_seq(lf_v1,  "LF v1");
    bench_seq(wf_v1,  "WF v1");
    bench_seq(lf_v2,  "LF v2");
    bench_seq(wf_v2,  "WF v2");
    bench_seq(lf_v3,  "LF v3");
    bench_seq(wf_v3,  "WF v3");
    bench_seq(lf_v4,  "LF v4");
    bench_seq(wf_v4,  "WF v4");
}

TEST_CASE("ring_buffer_v4: 10-way SPSC comparison" * doctest::skip(false)) {
    constexpr int kItems = THETIS_BENCH_SCALE;

    auto bench_spsc = [](auto& rb, const char* label) {
        auto t0 = std::chrono::high_resolution_clock::now();

        std::thread producer([&] {
            for (int i = 0; i < kItems; ++i)
                while (!rb.try_push(static_cast<std::uint64_t>(i)))
                    std::this_thread::yield();
        });

        std::uint64_t sum = 0;
        std::thread consumer([&] {
            for (int i = 0; i < kItems; ++i) {
                std::optional<std::uint64_t> v;
                while (!(v = rb.try_pop()))
                    std::this_thread::yield();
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
    };

    thetis::ring_buffer<std::uint64_t, 4096>       locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096>    lf_v1;
    thetis::ring_buffer_wf<std::uint64_t, 4096>    wf_v1;
    thetis::ring_buffer_lf_v2<std::uint64_t, 4096> lf_v2;
    thetis::ring_buffer_wf_v2<std::uint64_t, 4096> wf_v2;
    thetis::ring_buffer_lf_v3<std::uint64_t, 4096> lf_v3;
    thetis::ring_buffer_wf_v3<std::uint64_t, 4096> wf_v3;
    thetis::ring_buffer_spsc<std::uint64_t, 4096>  spsc;
    thetis::ring_buffer_v4<std::uint64_t, 4096>    lf_v4;
    thetis::ring_buffer_wf_v4<std::uint64_t, 4096> wf_v4;

    bench_spsc(locked, "lock-based");
    bench_spsc(lf_v1,  "LF v1");
    bench_spsc(wf_v1,  "WF v1");
    bench_spsc(lf_v2,  "LF v2");
    bench_spsc(wf_v2,  "WF v2");
    bench_spsc(lf_v3,  "LF v3");
    bench_spsc(wf_v3,  "WF v3");
    bench_spsc(spsc,   "SPSC dedicated");
    bench_spsc(lf_v4,  "LF v4");
    bench_spsc(wf_v4,  "WF v4");
}

TEST_CASE("ring_buffer_v4: 9-way MPMC 4p4c comparison" * doctest::skip(false)) {
    constexpr int kPerProducer = THETIS_BENCH_SCALE / 4;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;
    constexpr int kTotalOps  = kPerProducer * kProducers;

    auto bench_mpmc = [](auto& rb, const char* label) {
        std::atomic<int> consumed{0};

        auto producer = [&](int base) {
            for (int i = 0; i < kPerProducer; ++i)
                while (!rb.try_push(static_cast<std::uint64_t>(base + i)))
                    std::this_thread::yield();
        };

        auto consumer = [&] {
            while (consumed.load(std::memory_order_relaxed) < kTotalOps) {
                if (rb.try_pop().has_value())
                    consumed.fetch_add(1, std::memory_order_relaxed);
                else
                    std::this_thread::yield();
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
    };

    thetis::ring_buffer<std::uint64_t, 4096>       locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096>    lf_v1;
    thetis::ring_buffer_wf<std::uint64_t, 4096>    wf_v1;
    thetis::ring_buffer_lf_v2<std::uint64_t, 4096> lf_v2;
    thetis::ring_buffer_wf_v2<std::uint64_t, 4096> wf_v2;
    thetis::ring_buffer_lf_v3<std::uint64_t, 4096> lf_v3;
    thetis::ring_buffer_wf_v3<std::uint64_t, 4096> wf_v3;
    thetis::ring_buffer_v4<std::uint64_t, 4096>    lf_v4;
    thetis::ring_buffer_wf_v4<std::uint64_t, 4096> wf_v4;

    bench_mpmc(locked, "lock-based");
    bench_mpmc(lf_v1,  "LF v1");
    bench_mpmc(wf_v1,  "WF v1");
    bench_mpmc(lf_v2,  "LF v2");
    bench_mpmc(wf_v2,  "WF v2");
    bench_mpmc(lf_v3,  "LF v3");
    bench_mpmc(wf_v3,  "WF v3");
    bench_mpmc(lf_v4,  "LF v4");
    bench_mpmc(wf_v4,  "WF v4");
}
