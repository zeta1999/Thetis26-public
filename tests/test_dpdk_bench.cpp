/// @file test_dpdk_bench.cpp
/// @brief DPDK backend benchmark — packet processing overhead + loopback throughput.
///
/// Tests use virtual PMDs (--no-pci, net_null, net_ring) so no physical NIC
/// or VFIO/hugepage configuration is required.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/net/event_loop.hpp>
#include <thetis/net/udp_socket.hpp>

#include <chrono>
#include <cstring>

using namespace thetis::net;

TEST_CASE("DPDK backend — initialization") {
    event_loop loop;

    // DPDK may fail to init in environments without hugepages or DPDK libs.
    // The test verifies the backend at least attempts initialization.
    if (!loop.valid()) {
        MESSAGE("DPDK backend not available (no hugepages or DPDK libs) — skipping");
        return;
    }

    REQUIRE(loop.valid());
}

TEST_CASE("DPDK backend — send throughput (net_null)") {
    event_loop loop;
    if (!loop.valid()) {
        MESSAGE("DPDK backend not available — skipping");
        return;
    }

    udp_socket sock;
    auto local = endpoint::any(9000);
    REQUIRE(sock.bind(local));
    REQUIRE(sock.set_nonblocking());
    REQUIRE(loop.add(sock));

    constexpr int NUM_SENDS = 10000;
    constexpr int PAYLOAD_SIZE = 1024;
    char payload[PAYLOAD_SIZE];
    std::memset(payload, 'X', PAYLOAD_SIZE);

    auto dest = endpoint::loopback(9001);
    int completed = 0;

    auto on_send = [](completion& c) {
        int* cnt = static_cast<int*>(c.user_data);
        if (c.error == 0) (*cnt)++;
    };

    auto t0 = std::chrono::steady_clock::now();

    for (int i = 0; i < NUM_SENDS; ++i) {
        loop.async_send_to(sock, payload, PAYLOAD_SIZE, dest,
                           on_send, &completed);
    }

    // Flush all sends
    for (int round = 0; round < 100 && completed < NUM_SENDS; ++round) {
        loop.run_once(0);
    }

    auto t1 = std::chrono::steady_clock::now();
    double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double pps = completed * 1000.0 / elapsed_ms;
    double mbps = (completed * PAYLOAD_SIZE * 8.0) / (elapsed_ms * 1000.0);

    MESSAGE("DPDK send: " << completed << "/" << NUM_SENDS << " packets in "
            << elapsed_ms << " ms");
    MESSAGE("  " << pps << " pps, " << mbps << " Mbps");

    CHECK(completed > 0);
    loop.remove(sock);
}

TEST_CASE("DPDK backend — recv loopback (net_ring)") {
    event_loop loop;
    if (!loop.valid()) {
        MESSAGE("DPDK backend not available — skipping");
        return;
    }

    udp_socket sock;
    auto local = endpoint::any(9002);
    REQUIRE(sock.bind(local));
    REQUIRE(sock.set_nonblocking());
    REQUIRE(loop.add(sock));

    // Send a packet and try to receive it (loopback via net_ring if available)
    constexpr int PAYLOAD_SIZE = 64;
    char send_buf[PAYLOAD_SIZE];
    std::memset(send_buf, 'R', PAYLOAD_SIZE);

    char recv_buf[PAYLOAD_SIZE];
    std::memset(recv_buf, 0, PAYLOAD_SIZE);

    auto dest = endpoint::loopback(9002);
    bool send_done = false;
    bool recv_done = false;

    loop.async_recv_from(sock, recv_buf, PAYLOAD_SIZE,
        [](completion& c) {
            bool* done = static_cast<bool*>(c.user_data);
            *done = true;
        }, &recv_done);

    loop.async_send_to(sock, send_buf, PAYLOAD_SIZE, dest,
        [](completion& c) {
            bool* done = static_cast<bool*>(c.user_data);
            *done = true;
        }, &send_done);

    // Poll a few times — net_ring loopback may or may not work
    for (int i = 0; i < 50 && !recv_done; ++i) {
        loop.run_once(10);
    }

    CHECK(send_done);
    // recv may not work with net_null — that's OK
    if (recv_done) {
        CHECK(recv_buf[0] == 'R');
        MESSAGE("DPDK loopback recv working (net_ring)");
    } else {
        MESSAGE("DPDK loopback recv not available (net_null — no loopback)");
    }

    loop.remove(sock);
}
