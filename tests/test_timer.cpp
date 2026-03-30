#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "thetis/net/timer.hpp"
#include "thetis/net/event_loop.hpp"

#include <chrono>

using namespace thetis::net;

// ─── Timer RAII ─────────────────────────────────────────────────────

TEST_CASE("timer creation") {
    timer t;
    // On Linux, timerfd should be valid
#if defined(__linux__)
    CHECK(t.valid());
    CHECK(t.fd() >= 0);
#endif
}

TEST_CASE("timer move semantics") {
    timer a;
#if defined(__linux__)
    int fd = a.fd();
    CHECK(a.valid());

    timer b(std::move(a));
    CHECK(!a.valid());
    CHECK(b.valid());
    CHECK(b.fd() == fd);
#endif
}

TEST_CASE("timer arm and disarm") {
    timer t;
    CHECK(t.arm(100));    // 100ms one-shot
    CHECK(t.disarm());
    CHECK(t.arm(50, 50)); // 50ms initial, 50ms repeat
    CHECK(t.disarm());
}

// ─── Timer via event_loop ───────────────────────────────────────────

namespace {
struct timer_ctx {
    event_loop* loop;
    bool fired;
    int count;
};

void on_timer(completion& c) {
    auto* ctx = static_cast<timer_ctx*>(c.user_data);
    ctx->fired = true;
    ctx->count++;
    ctx->loop->stop();
}

void on_timer_repeat(completion& c) {
    auto* ctx = static_cast<timer_ctx*>(c.user_data);
    ctx->count++;
    // Don't stop yet — let multiple expirations fire
}
} // anonymous namespace

TEST_CASE("timer one-shot via event_loop") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    timer t;
    REQUIRE(t.valid());
    REQUIRE(t.arm(10));  // 10ms one-shot
    REQUIRE(loop.add(t));

    timer_ctx ctx{&loop, false, 0};
    loop.async_wait(t, on_timer, &ctx);

    auto start = std::chrono::steady_clock::now();
    int iterations = 0;
    while (!ctx.fired && iterations < 100) {
        loop.run_once(50);
        ++iterations;
    }
    auto elapsed = std::chrono::steady_clock::now() - start;
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();

    CHECK(ctx.fired);
    CHECK(ctx.count == 1);
    CHECK(ms >= 5);    // Should fire after ~10ms (allow some slack)
    CHECK(ms < 500);   // Shouldn't take too long
}

TEST_CASE("timer repeating via event_loop") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    timer t;
    REQUIRE(t.valid());
    REQUIRE(t.arm(10, 10));  // 10ms initial, 10ms repeat
    REQUIRE(loop.add(t));

    timer_ctx ctx{&loop, false, 0};

    // Submit 3 waits
    loop.async_wait(t, on_timer_repeat, &ctx);
    loop.async_wait(t, on_timer_repeat, &ctx);
    loop.async_wait(t, on_timer_repeat, &ctx);

    int iterations = 0;
    while (ctx.count < 3 && iterations < 100) {
        loop.run_once(50);
        ++iterations;
    }

    CHECK(ctx.count >= 3);
}
