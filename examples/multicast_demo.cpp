/// @file multicast_demo.cpp
/// @brief Multicast sender + receiver demo on loopback.
///
/// Usage: multicast_demo [group] [port]
///   Default: 224.1.1.1 : 5555

#include "thetis/net/event_loop.hpp"
#include "thetis/thetis.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace thetis::net;

int main(int argc, char* argv[]) {
    const char* group = "224.1.1.1";
    uint16_t port = 5555;
    if (argc > 1) group = argv[1];
    if (argc > 2) port = static_cast<uint16_t>(std::atoi(argv[2]));

    std::printf("Thetis %s — multicast demo  group=%s port=%u\n",
                thetis::version(), group, port);

    auto mcast_ep = endpoint::multicast(group, port);

    // --- Receiver socket ---
    udp_socket rx;
    if (!rx.valid()) { std::perror("rx socket"); return 1; }
    rx.set_reuse_addr();
    rx.set_reuse_port();
    rx.set_nonblocking();
    // Bind to the multicast port
    if (!rx.bind(endpoint::any(port))) { std::perror("rx bind"); return 1; }
    if (!rx.join_multicast(mcast_ep)) { std::perror("join"); return 1; }

    // --- Sender socket ---
    udp_socket tx;
    if (!tx.valid()) { std::perror("tx socket"); return 1; }
    tx.set_nonblocking();
    tx.set_multicast_loop(true);   // loopback so rx on same host receives
    tx.set_multicast_ttl(1);
    if (!tx.bind(endpoint::any(0))) { std::perror("tx bind"); return 1; }

    event_loop loop;
    if (!loop.valid()) { std::perror("event_loop"); return 1; }
    loop.add(rx);
    loop.add(tx);

    // Send 5 multicast messages
    constexpr int N = 5;
    char send_bufs[N][64];
    int sent = 0;

    for (int i = 0; i < N; ++i) {
        std::snprintf(send_bufs[i], sizeof(send_bufs[i]),
                      "multicast message #%d", i);
        loop.async_send_to(tx, send_bufs[i],
                           std::strlen(send_bufs[i]) + 1, mcast_ep,
            [](completion& c) {
                auto* cnt = static_cast<int*>(c.user_data);
                if (c.error == 0) {
                    ++(*cnt);
                } else {
                    std::fprintf(stderr, "send error: %d\n", c.error);
                }
            }, &sent);
    }

    loop.flush();
    std::printf("sent %d/%d multicast datagrams\n", sent, N);

    // Receive them
    char recv_bufs[N][256]{};
    int recvd = 0;

    struct rx_ctx {
        int* count;
    } ctx{&recvd};

    for (int i = 0; i < N; ++i) {
        loop.async_recv_from(rx, recv_bufs[i], sizeof(recv_bufs[i]),
            [](completion& c) {
                auto* rctx = static_cast<rx_ctx*>(c.user_data);
                if (c.error == 0 && c.bytes_transferred > 0) {
                    ++(*rctx->count);
                    std::printf("  recv %zd bytes from port %u\n",
                                c.bytes_transferred, c.remote.host_port());
                }
            }, &ctx);
    }

    // Poll for up to 1 second
    for (int i = 0; i < 100 && recvd < N; ++i) {
        loop.run_once(10);
    }

    std::printf("received %d/%d multicast datagrams\n", recvd, N);

    rx.leave_multicast(mcast_ep);

    return (recvd == N) ? 0 : 1;
}
