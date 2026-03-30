#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ring_buffer.hpp>
#include <thetis/ring_buffer_lf.hpp>
#include <thetis/ring_buffer_wf.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

// ── Single-threaded tests ────────────────────────────────────────────────────

TEST_CASE("ring_buffer_wf: construction") {
    thetis::ring_buffer_wf<int, 8> rb;
    CHECK(rb.empty());
    CHECK_FALSE(rb.full());
    CHECK(rb.size() == 0);
    CHECK(rb.capacity() == 8);
}

TEST_CASE("ring_buffer_wf: basic push/pop FIFO") {
    thetis::ring_buffer_wf<int, 4> rb;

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

TEST_CASE("ring_buffer_wf: wraparound") {
    thetis::ring_buffer_wf<int, 4> rb;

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

TEST_CASE("ring_buffer_wf: move semantics") {
    thetis::ring_buffer_wf<std::string, 2> rb;
    std::string s = "hello";
    REQUIRE(rb.try_push(std::move(s)));
    auto v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == "hello");
}

// ── Multi-threaded tests ─────────────────────────────────────────────────────

TEST_CASE("ring_buffer_wf: SPSC producer-consumer") {
    constexpr int kItems = 100000;
    thetis::ring_buffer_wf<int, 1024> rb;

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

TEST_CASE("ring_buffer_wf: MPMC 4 producers 4 consumers") {
    constexpr int kPerProducer = 25000;
    constexpr int kProducers = 4;
    constexpr int kConsumers = 4;
    constexpr int kTotal = kPerProducer * kProducers;

    thetis::ring_buffer_wf<int, 1024> rb;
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

// ── Performance benchmarks ───────────────────────────────────────────────────

TEST_CASE("ring_buffer_wf: throughput benchmark SPSC") {
    constexpr int kItems = 1000000;
    thetis::ring_buffer_wf<std::uint64_t, 4096> rb;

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

    std::printf("  [ring_buffer_wf SPSC] %d ops in %.1f ms = %.1f M ops/sec\n",
                kItems, ms, mops);

    CHECK(sum == static_cast<std::uint64_t>(kItems) * (kItems - 1) / 2);
}

TEST_CASE("ring_buffer_wf: throughput benchmark MPMC") {
    constexpr int kPerThread = 250000;
    constexpr int kThreads = 4;
    thetis::ring_buffer_wf<std::uint64_t, 4096> rb;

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

    std::printf("  [ring_buffer_wf MPMC 4p4c] %d ops in %.1f ms = %.1f M ops/sec\n",
                kPerThread * kThreads, ms, mops);

    CHECK(consumed_total.load() == kPerThread * kThreads);
}

// ── 3-way comparison ────────────────────────────────────────────────────────
//
// When does each variant win?
//
// LOCK-BASED (mutex):
//   Wins at low thread counts (1-4T) on modern kernels with optimistic-spin
//   mutexes. The critical section is tiny (one push/pop), so threads rarely
//   block. Zero CAS retries = zero wasted work. On Apple M4 with 4p4c, mutex
//   can beat CAS-based designs by 2x because pthread_mutex uses an efficient
//   spin + kernel handoff.
//   Collapses at higher thread counts: mutex serializes all access, throughput
//   flatlines at ~12-20 M ops/sec regardless of cores.
//
// LOCK-FREE (CAS):
//   Wins at medium contention (4-16T) where the mutex bottleneck starts to
//   bite but CAS collision rate is still manageable. Scales with core count.
//   Vulnerable to CAS retry storms: N threads CAS-ing the same head/tail
//   means N-1 retries per successful operation in the worst case.
//   SPSC is where LF shines brightest — zero contention on the hot CAS.
//
// WAIT-FREE (bounded helping / FAA):
//   Wins at high contention (8-32T) and under adversarial scheduling.
//   Guarantees every operation completes in bounded steps — no starvation.
//   Critical for real-time / latency-sensitive systems where tail latency
//   matters more than median throughput.
//   Overhead: helping protocol adds per-op cost (~10-30%) vs lock-free.
//   For MPMC at scale, see the v3 (FAA-based) and LRQ (linked segments)
//   variants which avoid head/tail CAS entirely.
//
// Run the full scaling benchmarks to see the crossover points:
//   build/tests/test_ring_buffer_scaling
//   build/tests/test_ring_buffer_lrq  -tc="*scaling*"
//   build/tests/test_ring_buffer_v3   -tc="*7-way*"

TEST_CASE("ring_buffer_wf: 3-way SPSC comparison" * doctest::skip(false)) {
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
        std::printf("  [SPSC %-14s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                    label, kItems, ms, mops);
        return mops;
    };

    thetis::ring_buffer<std::uint64_t, 4096>    locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096> lf;
    thetis::ring_buffer_wf<std::uint64_t, 4096> wf;

    double m_locked = bench_spsc(locked, "lock-based");
    double m_lf     = bench_spsc(lf,     "lock-free");
    double m_wf     = bench_spsc(wf,     "wait-free");

    CHECK(m_locked > 0);
    CHECK(m_lf > 0);
    CHECK(m_wf > 0);
}

TEST_CASE("ring_buffer_wf: 3-way MPMC comparison" * doctest::skip(false)) {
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
        std::printf("  [MPMC 4p4c %-14s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
                    label, kTotalOps, ms, mops);
        return mops;
    };

    thetis::ring_buffer<std::uint64_t, 4096>    locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096> lf;
    thetis::ring_buffer_wf<std::uint64_t, 4096> wf;

    double m_locked = bench_mpmc(locked, "lock-based");
    double m_lf     = bench_mpmc(lf,     "lock-free");
    double m_wf     = bench_mpmc(wf,     "wait-free");

    CHECK(m_locked > 0);
    CHECK(m_lf > 0);
    CHECK(m_wf > 0);
}

TEST_CASE("ring_buffer_wf: sequential throughput" * doctest::skip(false)) {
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
        double mops = (kItems * 2) / 1000.0 / ms;  // count both push+pop
        std::printf("  [SEQ  %-14s] %d op-pairs in %6.1f ms = %6.1f M ops/sec\n",
                    label, kItems, ms, mops);
        return mops;
    };

    thetis::ring_buffer<std::uint64_t, 4096>    locked;
    thetis::ring_buffer_lf<std::uint64_t, 4096> lf;
    thetis::ring_buffer_wf<std::uint64_t, 4096> wf;

    double m_locked = bench_seq(locked, "lock-based");
    double m_lf     = bench_seq(lf,     "lock-free");
    double m_wf     = bench_seq(wf,     "wait-free");

    CHECK(m_locked > 0);
    CHECK(m_lf > 0);
    CHECK(m_wf > 0);
}

TEST_CASE("ring_buffer_wf: MPMC scaling 1p1c-2p2c-4p4c" * doctest::skip(false)) {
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
        std::printf("  [MPMC %dp%dc %-14s] %d ops in %6.1f ms = %6.1f M ops/sec\n",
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
            bench_mpmc(rb, np, nc, "lock-free");
        }
        {
            thetis::ring_buffer_wf<std::uint64_t, 4096> rb;
            bench_mpmc(rb, np, nc, "wait-free");
        }
        std::printf("\n");
    }
}
