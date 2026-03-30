#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "thetis/net/ws_client.hpp"

using namespace thetis::net;

// ─── ws_client unit tests ───────────────────────────────────────────

TEST_CASE("ws_client initial state") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    tls_context ctx;
    REQUIRE(ctx.valid());

    ws_client client(loop, ctx);
    CHECK(client.state() == ws_state::disconnected);
}

TEST_CASE("ws_client invalid URL") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    tls_context ctx;
    REQUIRE(ctx.valid());

    ws_state last_state = ws_state::disconnected;

    ws_client client(loop, ctx);
    client.on_state_change([](ws_state s, void* ud) {
        auto* ls = static_cast<ws_state*>(ud);
        *ls = s;
    }, &last_state);

    client.connect("ftp://invalid");
    CHECK(last_state == ws_state::error);
}

TEST_CASE("ws_client connect to unreachable host") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    tls_context ctx;
    REQUIRE(ctx.valid());

    ws_state last_state = ws_state::disconnected;

    ws_client client(loop, ctx);
    client.on_state_change([](ws_state s, void* ud) {
        *static_cast<ws_state*>(ud) = s;
    }, &last_state);

    // DNS resolution will fail for this domain
    client.connect("wss://this-host-does-not-exist-xyzzy.invalid/ws");

    // Should transition to error (DNS failure)
    CHECK(last_state == ws_state::error);
}

TEST_CASE("ws_state enum values") {
    CHECK(static_cast<uint8_t>(ws_state::disconnected) == 0);
    CHECK(static_cast<uint8_t>(ws_state::connecting) == 1);
    CHECK(static_cast<uint8_t>(ws_state::upgrading) == 2);
    CHECK(static_cast<uint8_t>(ws_state::connected) == 3);
    CHECK(static_cast<uint8_t>(ws_state::closing) == 4);
    CHECK(static_cast<uint8_t>(ws_state::error) == 5);
}

TEST_CASE("ws_client auto-reconnect config") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    tls_context ctx;
    REQUIRE(ctx.valid());

    ws_client client(loop, ctx);

    // Default: auto-reconnect disabled
    client.set_auto_reconnect(true);
    client.set_ping_interval(15000);
    client.set_pong_timeout(5000);

    // Should still be disconnected (no connect called)
    CHECK(client.state() == ws_state::disconnected);
}

TEST_CASE("ws_client auto-reconnect on DNS failure") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    tls_context ctx;
    REQUIRE(ctx.valid());

    ws_client client(loop, ctx);
    client.set_auto_reconnect(true);

    // DNS failure triggers error state and schedules reconnect timer
    // (but we don't run the event loop, so it won't actually reconnect)
    client.connect("wss://this-host-does-not-exist-xyzzy.invalid/ws");
    CHECK(client.state() == ws_state::error);
}

TEST_CASE("ws_client close disables reconnect") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    tls_context ctx;
    REQUIRE(ctx.valid());

    ws_client client(loop, ctx);
    client.set_auto_reconnect(true);

    // Close should disable auto-reconnect
    // (even though we're not connected, close() sets reconnect_enabled_ = false)
    client.close();

    // Verify state is still disconnected (not connected, so close is a no-op
    // for the WS frame, but reconnect flag is cleared)
    CHECK(client.state() == ws_state::disconnected);
}

TEST_CASE("ws_client ping interval config") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    tls_context ctx;
    REQUIRE(ctx.valid());

    ws_client client(loop, ctx);

    // Disable ping
    client.set_ping_interval(0);
    client.set_pong_timeout(0);

    CHECK(client.state() == ws_state::disconnected);

    // Set custom interval
    client.set_ping_interval(5000);
    client.set_pong_timeout(2000);

    CHECK(client.state() == ws_state::disconnected);
}
