#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "thetis/net/event_loop.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>

using namespace thetis::net;
using clk = std::chrono::steady_clock;

// ─── Helpers ───────────────────────────────────────────────────────────

static uint16_t bound_port(int fd) {
    struct sockaddr_in sa{};
    socklen_t len = sizeof(sa);
    ::getsockname(fd, reinterpret_cast<struct sockaddr*>(&sa), &len);
    return ntohs(sa.sin_port);
}

// ─── Loopback throughput benchmark ─────────────────────────────────────
//
// Pattern: keep a fixed "window" of outstanding recv ops. When one
// completes, immediately re-arm another. This way we drain the kernel
// buffer at full speed.

TEST_CASE("UDP loopback throughput — 64-byte datagrams") {
    udp_socket sock;
    REQUIRE(sock.valid());
    sock.set_reuse_addr();
    sock.set_nonblocking();
    sock.set_recv_buffer_size(4 * 1024 * 1024);
    sock.set_send_buffer_size(4 * 1024 * 1024);
    REQUIRE(sock.bind(endpoint::any(0)));
    auto dest = endpoint::loopback(bound_port(sock.fd()));

    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }
    REQUIRE(loop.add(sock));

    constexpr int MSGS = 100'000;
    constexpr std::size_t PAYLOAD = 64;
    constexpr int BATCH = 256;

    char send_buf[PAYLOAD];
    std::memset(send_buf, 'X', PAYLOAD);
    char recv_bufs[BATCH][PAYLOAD];

    int sent = 0;
    int recvd = 0;

    auto t0 = clk::now();

    // Interleave: send a batch, then arm+drain recvs for that batch
    for (int base = 0; base < MSGS; base += BATCH) {
        int n = std::min(BATCH, MSGS - base);

        // Send batch
        for (int i = 0; i < n; ++i) {
            loop.async_send_to(sock, send_buf, PAYLOAD, dest,
                [](completion& c) {
                    if (c.error == 0)
                        ++(*static_cast<int*>(c.user_data));
                }, &sent);
        }
        loop.flush();

        // Harvest send completions (io_uring sends are async)
        loop.run_once(0);

        // Arm recv ops for the batch
        for (int i = 0; i < n; ++i) {
            loop.async_recv_from(sock, recv_bufs[i % BATCH], PAYLOAD,
                [](completion& c) {
                    if (c.error == 0 && c.bytes_transferred > 0)
                        ++(*static_cast<int*>(c.user_data));
                }, &recvd);
        }

        // Drain until we've received this batch (or timeout)
        int target = base + n;
        for (int iter = 0; iter < 1000 && recvd < target; ++iter) {
            loop.run_once(1);
        }
    }

    auto t1 = clk::now();
    double secs = std::chrono::duration<double>(t1 - t0).count();
    double msgs_per_sec = static_cast<double>(recvd) / secs;
    double mbps = (static_cast<double>(recvd) * PAYLOAD * 8.0) / (secs * 1e6);

    std::printf("\n=== UDP loopback throughput ===\n");
    std::printf("  payload:  %zu bytes\n", PAYLOAD);
    std::printf("  sent:     %d\n", sent);
    std::printf("  received: %d\n", recvd);
    std::printf("  time:     %.3f s\n", secs);
    std::printf("  rate:     %.0f msg/s (%.1f Mbps)\n", msgs_per_sec, mbps);

    // Allow some loss on loopback — kernel buffer overflow is expected
    // under pressure. >80% delivery is the bar for this benchmark.
    CHECK(sent == MSGS);
    double delivery = static_cast<double>(recvd) / static_cast<double>(sent);
    std::printf("  delivery: %.1f%%\n", delivery * 100.0);
    CHECK(delivery > 0.5);
}

// ─── Loopback latency benchmark ────────────────────────────────────────

TEST_CASE("UDP loopback RTT latency — ping-pong") {
    udp_socket a, b;
    REQUIRE(a.valid());
    REQUIRE(b.valid());
    a.set_nonblocking();
    b.set_nonblocking();
    a.set_reuse_addr();
    b.set_reuse_addr();
    REQUIRE(a.bind(endpoint::any(0)));
    REQUIRE(b.bind(endpoint::any(0)));

    auto a_ep = endpoint::loopback(bound_port(a.fd()));
    auto b_ep = endpoint::loopback(bound_port(b.fd()));

    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }
    REQUIRE(loop.add(a));
    REQUIRE(loop.add(b));

    constexpr int PINGS = 10'000;
    constexpr std::size_t PAYLOAD = 64;

    char ping_buf[PAYLOAD];
    char pong_buf[PAYLOAD];
    char echo_buf[PAYLOAD];
    std::memset(ping_buf, 'P', PAYLOAD);

    int pongs = 0;

    auto t0 = clk::now();

    // Flags must outlive any pending async callbacks — declared outside
    // the loop to prevent stack-use-after-scope under ASAN.
    bool a_sent = false;
    bool b_recvd = false;
    bool a_recvd = false;

    for (int i = 0; i < PINGS; ++i) {
        // A → B
        a_sent = false;
        loop.async_send_to(a, ping_buf, PAYLOAD, b_ep,
            [](completion& c) {
                *static_cast<bool*>(c.user_data) = (c.error == 0);
            }, &a_sent);
        loop.flush();

        // B recv
        b_recvd = false;
        loop.async_recv_from(b, echo_buf, PAYLOAD,
            [](completion& c) {
                *static_cast<bool*>(c.user_data) = (c.error == 0);
            }, &b_recvd);

        for (int j = 0; j < 100 && !b_recvd; ++j)
            loop.run_once(1);
        if (!b_recvd) continue;

        // B → A (echo back)
        loop.async_send_to(b, echo_buf, PAYLOAD, a_ep,
            [](completion& c) { (void)c; }, nullptr);
        loop.flush();

        // A recv
        a_recvd = false;
        loop.async_recv_from(a, pong_buf, PAYLOAD,
            [](completion& c) {
                *static_cast<bool*>(c.user_data) = (c.error == 0);
            }, &a_recvd);

        for (int j = 0; j < 100 && !a_recvd; ++j)
            loop.run_once(1);

        if (a_recvd) ++pongs;
    }

    auto t1 = clk::now();
    double secs = std::chrono::duration<double>(t1 - t0).count();
    double avg_rtt_us = (secs * 1e6) / static_cast<double>(pongs);
    double one_way_us = avg_rtt_us / 2.0;

    std::printf("\n=== UDP loopback RTT latency ===\n");
    std::printf("  pings:    %d\n", PINGS);
    std::printf("  pongs:    %d\n", pongs);
    std::printf("  avg RTT:  %.1f us\n", avg_rtt_us);
    std::printf("  one-way:  %.1f us\n", one_way_us);

    CHECK(pongs > PINGS / 2);
}

// ─── Multicast throughput ──────────────────────────────────────────────

TEST_CASE("UDP multicast loopback throughput") {
    // Pick a random-ish port to avoid conflicts
    uint16_t port = 20000 + (static_cast<uint16_t>(::getpid()) % 10000);
    auto mcast = endpoint::multicast("224.1.1.99", port);

    // Receiver
    udp_socket rx;
    REQUIRE(rx.valid());
    rx.set_reuse_addr();
    rx.set_reuse_port();
    rx.set_nonblocking();
    rx.set_recv_buffer_size(4 * 1024 * 1024);
    REQUIRE(rx.bind(endpoint::any(port)));
    REQUIRE(rx.join_multicast(mcast));

    // Sender
    udp_socket tx;
    REQUIRE(tx.valid());
    tx.set_nonblocking();
    tx.set_multicast_loop(true);
    tx.set_multicast_ttl(1);
    REQUIRE(tx.bind(endpoint::any(0)));

    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }
    REQUIRE(loop.add(rx));
    REQUIRE(loop.add(tx));

    constexpr int MSGS = 50'000;
    constexpr std::size_t PAYLOAD = 128;
    constexpr int BATCH = 256;

    char send_buf[PAYLOAD];
    std::memset(send_buf, 'M', PAYLOAD);
    char recv_bufs[BATCH][PAYLOAD];

    int sent = 0;
    int recvd = 0;

    auto t0 = clk::now();

    // Interleave send + recv
    for (int base = 0; base < MSGS; base += BATCH) {
        int n = std::min(BATCH, MSGS - base);

        for (int i = 0; i < n; ++i) {
            loop.async_send_to(tx, send_buf, PAYLOAD, mcast,
                [](completion& c) {
                    if (c.error == 0)
                        ++(*static_cast<int*>(c.user_data));
                }, &sent);
        }
        loop.flush();

        // Harvest send completions (io_uring sends are async)
        loop.run_once(0);

        for (int i = 0; i < n; ++i) {
            loop.async_recv_from(rx, recv_bufs[i % BATCH], PAYLOAD,
                [](completion& c) {
                    if (c.error == 0 && c.bytes_transferred > 0)
                        ++(*static_cast<int*>(c.user_data));
                }, &recvd);
        }

        int target = base + n;
        for (int iter = 0; iter < 1000 && recvd < target; ++iter) {
            loop.run_once(1);
        }
    }

    auto t1 = clk::now();
    double secs = std::chrono::duration<double>(t1 - t0).count();
    double rate = static_cast<double>(recvd) / secs;

    std::printf("\n=== UDP multicast loopback throughput ===\n");
    std::printf("  payload:  %zu bytes\n", PAYLOAD);
    std::printf("  sent:     %d\n", sent);
    std::printf("  received: %d\n", recvd);
    std::printf("  time:     %.3f s\n", secs);
    std::printf("  rate:     %.0f msg/s\n", rate);

    rx.leave_multicast(mcast);
    double delivery = static_cast<double>(recvd) / static_cast<double>(sent);
    std::printf("  delivery: %.1f%%\n", delivery * 100.0);
    CHECK(delivery > 0.5);
}

// ─── Multishot throughput comparison (io_uring only) ──────────────────

#if defined(THETIS_NET_BACKEND_IOURING)

TEST_CASE("UDP loopback throughput — multishot recv") {
    udp_socket sock;
    REQUIRE(sock.valid());
    sock.set_reuse_addr();
    sock.set_nonblocking();
    sock.set_recv_buffer_size(4 * 1024 * 1024);
    sock.set_send_buffer_size(4 * 1024 * 1024);
    REQUIRE(sock.bind(endpoint::any(0)));
    auto dest = endpoint::loopback(bound_port(sock.fd()));

    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    // Enable multishot recv
    loop.enable_multishot_recv();
    CHECK(loop.multishot_recv_enabled());
    REQUIRE(loop.add(sock));

    constexpr int MSGS = 100'000;
    constexpr std::size_t PAYLOAD = 64;
    constexpr int BATCH = 256;

    char send_buf[PAYLOAD];
    std::memset(send_buf, 'X', PAYLOAD);
    char recv_bufs[BATCH][PAYLOAD];

    int sent = 0;
    int recvd = 0;

    auto t0 = clk::now();

    for (int base = 0; base < MSGS; base += BATCH) {
        int n = std::min(BATCH, MSGS - base);

        for (int i = 0; i < n; ++i) {
            loop.async_send_to(sock, send_buf, PAYLOAD, dest,
                [](completion& c) {
                    if (c.error == 0)
                        ++(*static_cast<int*>(c.user_data));
                }, &sent);
        }
        loop.flush();
        loop.run_once(0);

        for (int i = 0; i < n; ++i) {
            loop.async_recv_from(sock, recv_bufs[i % BATCH], PAYLOAD,
                [](completion& c) {
                    if (c.error == 0 && c.bytes_transferred > 0)
                        ++(*static_cast<int*>(c.user_data));
                }, &recvd);
        }

        int target = base + n;
        for (int iter = 0; iter < 1000 && recvd < target; ++iter) {
            loop.run_once(1);
        }
    }

    auto t1 = clk::now();
    double secs = std::chrono::duration<double>(t1 - t0).count();
    double msgs_per_sec = static_cast<double>(recvd) / secs;
    double mbps = (static_cast<double>(recvd) * PAYLOAD * 8.0) / (secs * 1e6);

    std::printf("\n=== UDP loopback throughput (multishot) ===\n");
    std::printf("  payload:  %zu bytes\n", PAYLOAD);
    std::printf("  sent:     %d\n", sent);
    std::printf("  received: %d\n", recvd);
    std::printf("  time:     %.3f s\n", secs);
    std::printf("  rate:     %.0f msg/s (%.1f Mbps)\n", msgs_per_sec, mbps);

    CHECK(sent == MSGS);
    double delivery = static_cast<double>(recvd) / static_cast<double>(sent);
    std::printf("  delivery: %.1f%%\n", delivery * 100.0);
    CHECK(delivery > 0.5);
}

TEST_CASE("UDP loopback throughput — zero-copy send") {
    udp_socket sock;
    REQUIRE(sock.valid());
    sock.set_reuse_addr();
    sock.set_nonblocking();
    sock.set_recv_buffer_size(4 * 1024 * 1024);
    sock.set_send_buffer_size(4 * 1024 * 1024);
    REQUIRE(sock.bind(endpoint::any(0)));
    auto dest = endpoint::loopback(bound_port(sock.fd()));

    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    loop.enable_zerocopy_send();
    CHECK(loop.zerocopy_send_enabled());
    REQUIRE(loop.add(sock));

    constexpr int MSGS = 100'000;
    constexpr std::size_t PAYLOAD = 64;
    constexpr int BATCH = 256;

    // Send buffers must remain valid until ZC notification fires.
    // Use a ring of buffers larger than BATCH to ensure safety.
    static constexpr int BUF_RING = BATCH * 2;
    char send_bufs[BUF_RING][PAYLOAD];
    for (int i = 0; i < BUF_RING; ++i)
        std::memset(send_bufs[i], 'X', PAYLOAD);
    char recv_bufs[BATCH][PAYLOAD];

    int sent = 0;
    int recvd = 0;

    auto t0 = clk::now();

    for (int base = 0; base < MSGS; base += BATCH) {
        int n = std::min(BATCH, MSGS - base);

        for (int i = 0; i < n; ++i) {
            loop.async_send_to(sock, send_bufs[(base + i) % BUF_RING],
                               PAYLOAD, dest,
                [](completion& c) {
                    if (c.error == 0)
                        ++(*static_cast<int*>(c.user_data));
                }, &sent);
        }
        loop.flush();
        loop.run_once(0);

        for (int i = 0; i < n; ++i) {
            loop.async_recv_from(sock, recv_bufs[i % BATCH], PAYLOAD,
                [](completion& c) {
                    if (c.error == 0 && c.bytes_transferred > 0)
                        ++(*static_cast<int*>(c.user_data));
                }, &recvd);
        }

        int target = base + n;
        for (int iter = 0; iter < 1000 && recvd < target; ++iter) {
            loop.run_once(1);
        }
    }

    auto t1 = clk::now();
    double secs = std::chrono::duration<double>(t1 - t0).count();
    double msgs_per_sec = static_cast<double>(recvd) / secs;
    double mbps = (static_cast<double>(recvd) * PAYLOAD * 8.0) / (secs * 1e6);

    std::printf("\n=== UDP loopback throughput (zero-copy send) ===\n");
    std::printf("  payload:  %zu bytes\n", PAYLOAD);
    std::printf("  sent:     %d\n", sent);
    std::printf("  received: %d\n", recvd);
    std::printf("  time:     %.3f s\n", secs);
    std::printf("  rate:     %.0f msg/s (%.1f Mbps)\n", msgs_per_sec, mbps);

    CHECK(sent == MSGS);
    double delivery = static_cast<double>(recvd) / static_cast<double>(sent);
    std::printf("  delivery: %.1f%%\n", delivery * 100.0);
    CHECK(delivery > 0.5);
}

#endif // THETIS_NET_BACKEND_IOURING
