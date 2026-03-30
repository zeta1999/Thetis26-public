#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "thetis/perf_counters.hpp"

#include <thread>

using namespace thetis;

TEST_CASE("perf_counter_registry: add_sample and snapshot") {
    auto& reg = perf_counter_registry::instance();
    reg.reset();

    reg.add_sample("test_op", 1000);
    reg.add_sample("test_op", 3000);
    reg.add_sample("test_op", 2000);

    auto snap = reg.snapshot();
    REQUIRE(snap.size() == 1);
    CHECK(snap[0].name == "test_op");
    CHECK(snap[0].count == 3);
    CHECK(snap[0].total_ns == 6000);
    CHECK(snap[0].max_ns == 3000);
}

TEST_CASE("perf_counter_registry: multiple counters sorted by total") {
    auto& reg = perf_counter_registry::instance();
    reg.reset();

    reg.add_sample("slow", 10000);
    reg.add_sample("fast", 100);

    auto snap = reg.snapshot();
    REQUIRE(snap.size() == 2);
    CHECK(snap[0].name == "slow");   // highest total first
    CHECK(snap[1].name == "fast");
}

TEST_CASE("perf_counter_registry: reset clears all") {
    auto& reg = perf_counter_registry::instance();
    reg.reset();

    reg.add_sample("counter", 500);
    reg.reset();

    auto snap = reg.snapshot();
    CHECK(snap.empty());
}

TEST_CASE("scoped_perf_timer: records elapsed time") {
    auto& reg = perf_counter_registry::instance();
    reg.reset();

    {
        scoped_perf_timer timer("scoped_test");
        // do a small amount of work
        volatile int x = 0;
        for (int i = 0; i < 1000; ++i) x = x + i;
        (void)x;
    }

    auto snap = reg.snapshot();
    REQUIRE(snap.size() == 1);
    CHECK(snap[0].name == "scoped_test");
    CHECK(snap[0].count == 1);
    CHECK(snap[0].total_ns > 0);
}

TEST_CASE("perf_counter_registry: thread safety") {
    auto& reg = perf_counter_registry::instance();
    reg.reset();

    constexpr int kThreads = 4;
    constexpr int kSamples = 1000;

    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&reg]() {
            for (int i = 0; i < kSamples; ++i) {
                reg.add_sample("concurrent", 100);
            }
        });
    }
    for (auto& th : threads) th.join();

    auto snap = reg.snapshot();
    REQUIRE(snap.size() == 1);
    CHECK(snap[0].name == "concurrent");
    CHECK(snap[0].count == kThreads * kSamples);
    CHECK(snap[0].total_ns == static_cast<uint64_t>(kThreads * kSamples * 100));
}

TEST_CASE("perf_counter_registry: log_summary does not crash") {
    auto& reg = perf_counter_registry::instance();
    reg.reset();

    // Empty summary
    reg.log_summary();

    // Non-empty summary
    reg.add_sample("log_test", 42000);
    reg.log_summary();
}
