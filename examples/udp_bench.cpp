/// @file udp_bench.cpp
/// @brief Machine-to-machine UDP benchmark tool.
///
/// Usage:
///   udp_bench server [port]              — receive and measure
///   udp_bench client <host> [port] [N] [payload]  — send N datagrams
///   udp_bench ping   <host> [port] [N]   — RTT latency (ping-pong)
///
/// Defaults: port=9999, N=100000, payload=64

#include "thetis/net/event_loop.hpp"
#include "thetis/thetis.hpp"

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

using namespace thetis::net;
using clk = std::chrono::steady_clock;

static volatile sig_atomic_t g_stop = 0;
static void on_signal(int) { g_stop = 1; }

// ─── Server mode ───────────────────────────────────────────────────────

static void run_server(uint16_t port) {
    udp_socket sock;
    if (!sock.valid()) { std::perror("socket"); return; }
    sock.set_reuse_addr();
    sock.set_reuse_port();
    sock.set_nonblocking();
    sock.set_recv_buffer_size(16 * 1024 * 1024);
    if (!sock.bind(endpoint::any(port))) { std::perror("bind"); return; }

    event_loop loop;
    if (!loop.valid()) { std::perror("event_loop"); return; }
    loop.add(sock);

    std::printf("server listening on port %u (ctrl-c to stop)\n", port);

    constexpr int WINDOW = 256;
    constexpr std::size_t BUF_SZ = 2048;  // max UDP payload in practice

    // Heap-allocated receive buffers
    auto bufs = std::make_unique<char[][2048]>(WINDOW);

    int recvd = 0;
    int64_t bytes = 0;
    auto t0 = clk::now();
    bool started = false;

    struct slot_ctx {
        int* recvd;
        int64_t* bytes;
        bool* started;
        clk::time_point* t0;
        event_loop* loop;
        udp_socket* sock;
        char* buf;   // points to this slot's receive buffer
        int* rearm_count;  // how many slots need re-arming
    };
    int rearm_count = 0;
    auto slot_ctxs = std::make_unique<slot_ctx[]>(WINDOW);
    for (int i = 0; i < WINDOW; ++i) {
        slot_ctxs[i] = {&recvd, &bytes, &started, &t0, &loop, &sock, bufs[i], &rearm_count};
    }

    auto recv_cb = [](completion& comp) {
        auto* x = static_cast<slot_ctx*>(comp.user_data);
        if (comp.error == 0 && comp.bytes_transferred > 0) {
            if (!*x->started) {
                *x->started = true;
                *x->t0 = clk::now();
            }
            ++(*x->recvd);
            *x->bytes += comp.bytes_transferred;
            // Echo back for ping mode support
            x->loop->async_send_to(*x->sock, x->buf,
                                    static_cast<std::size_t>(comp.bytes_transferred),
                                    comp.remote, [](completion&) {}, nullptr);
        }
        // Mark this slot for re-arming (done in main loop to avoid
        // re-arming inside the completion callback which can confuse
        // some backends).
        ++(*x->rearm_count);
    };

    // Initial arm
    for (int i = 0; i < WINDOW; ++i)
        loop.async_recv_from(sock, bufs[i], BUF_SZ, recv_cb, &slot_ctxs[i % WINDOW]);

    auto last_report = clk::now();
    int last_recvd = 0;

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    int next_slot = 0;  // round-robin slot assignment for re-arms
    while (!g_stop) {
        rearm_count = 0;
        loop.run_once(100);

        // Re-arm completed slots (round-robin buffer assignment)
        for (int i = 0; i < rearm_count; ++i) {
            int slot = next_slot % WINDOW;
            loop.async_recv_from(sock, bufs[slot], BUF_SZ, recv_cb, &slot_ctxs[slot]);
            next_slot++;
        }

        // Periodic reporting
        auto now = clk::now();
        double interval = std::chrono::duration<double>(now - last_report).count();
        if (interval >= 1.0 && started) {
            int delta = recvd - last_recvd;
            double rate = static_cast<double>(delta) / interval;
            double total_secs = std::chrono::duration<double>(now - t0).count();
            double mbps = (static_cast<double>(bytes) * 8.0) / (total_secs * 1e6);
            std::printf("  [%.1fs] %d msgs (%.0f msg/s, cumul %.1f Mbps)\n",
                        total_secs, recvd, rate, mbps);
            last_report = now;
            last_recvd = recvd;
        }
    }

    double secs = std::chrono::duration<double>(clk::now() - t0).count();
    double rate = (secs > 0) ? static_cast<double>(recvd) / secs : 0;
    double mbps = (secs > 0) ? (static_cast<double>(bytes) * 8.0) / (secs * 1e6) : 0;

    std::printf("\n=== Server results ===\n");
    std::printf("  received: %d msgs\n", recvd);
    std::printf("  bytes:    %lld\n", static_cast<long long>(bytes));
    std::printf("  time:     %.3f s\n", secs);
    std::printf("  rate:     %.0f msg/s\n", rate);
    std::printf("  bw:       %.1f Mbps\n", mbps);
}

// ─── Client mode ───────────────────────────────────────────────────────

static void run_client(const char* host, uint16_t port, int msgs, int payload) {
    auto dest = endpoint::from(host, port);

    udp_socket sock;
    if (!sock.valid()) { std::perror("socket"); return; }
    sock.set_nonblocking();
    sock.set_send_buffer_size(16 * 1024 * 1024);
    if (!sock.bind(endpoint::any(0))) { std::perror("bind"); return; }

    event_loop loop;
    if (!loop.valid()) { std::perror("event_loop"); return; }
    loop.add(sock);

    std::vector<char> buf(static_cast<std::size_t>(payload), 'X');
    int sent = 0;

    std::printf("sending %d × %d-byte datagrams to %s:%u\n",
                msgs, payload, host, port);

    auto t0 = clk::now();

    constexpr int BATCH = 256;
    for (int base = 0; base < msgs; base += BATCH) {
        int n = std::min(BATCH, msgs - base);
        for (int i = 0; i < n; ++i) {
            loop.async_send_to(sock, buf.data(),
                               static_cast<std::size_t>(payload), dest,
                [](completion& c) {
                    if (c.error == 0)
                        ++(*static_cast<int*>(c.user_data));
                }, &sent);
        }
        loop.flush();

        // Brief yield to avoid overwhelming send buffer
        if (base % (BATCH * 4) == 0 && base > 0) {
            loop.run_once(0);
        }
    }

    auto t1 = clk::now();
    double secs = std::chrono::duration<double>(t1 - t0).count();
    double rate = static_cast<double>(sent) / secs;
    double mbps = (static_cast<double>(sent) * payload * 8.0) / (secs * 1e6);

    std::printf("\n=== Client results ===\n");
    std::printf("  sent:     %d / %d msgs\n", sent, msgs);
    std::printf("  payload:  %d bytes\n", payload);
    std::printf("  time:     %.3f s\n", secs);
    std::printf("  rate:     %.0f msg/s\n", rate);
    std::printf("  bw:       %.1f Mbps\n", mbps);
}

// ─── Ping mode (RTT latency) ──────────────────────────────────────────

static void run_ping(const char* host, uint16_t port, int pings) {
    auto dest = endpoint::from(host, port);

    udp_socket sock;
    if (!sock.valid()) { std::perror("socket"); return; }
    sock.set_nonblocking();
    sock.set_reuse_addr();
    if (!sock.bind(endpoint::any(0))) { std::perror("bind"); return; }

    event_loop loop;
    if (!loop.valid()) { std::perror("event_loop"); return; }
    loop.add(sock);

    constexpr std::size_t PAYLOAD = 64;
    char send_buf[PAYLOAD];
    char recv_buf[PAYLOAD];
    std::memset(send_buf, 'P', PAYLOAD);

    std::printf("ping %s:%u — %d pings, %zu-byte payload\n",
                host, port, pings, PAYLOAD);

    std::vector<double> rtts;
    rtts.reserve(static_cast<std::size_t>(pings));

    for (int i = 0; i < pings; ++i) {
        auto t0 = clk::now();

        // Send — submit and wait for send completion
        bool sent = false;
        loop.async_send_to(sock, send_buf, PAYLOAD, dest,
            [](completion& c) {
                *static_cast<bool*>(c.user_data) = (c.error == 0);
            }, &sent);

        // Also arm the recv before polling, so we can catch the
        // echo reply in the same run_once batch as the send completion.
        bool recvd = false;
        loop.async_recv_from(sock, recv_buf, PAYLOAD,
            [](completion& c) {
                *static_cast<bool*>(c.user_data) =
                    (c.error == 0 && c.bytes_transferred > 0);
            }, &recvd);

        // Poll until send completes and echo reply arrives (or timeout)
        for (int j = 0; j < 1000 && !recvd; ++j)
            loop.run_once(1);

        if (!sent) {
            if (i < 5) std::printf("  ping %d: send failed\n", i + 1);
            continue;
        }
        if (!recvd) {
            if (i < 5) std::printf("  ping %d: no reply (timeout)\n", i + 1);
            continue;
        }

        if (recvd) {
            auto t1 = clk::now();
            double rtt_us = std::chrono::duration<double, std::micro>(t1 - t0).count();
            rtts.push_back(rtt_us);

            if (i < 5 || (i + 1) % 1000 == 0) {
                std::printf("  ping %d: %.1f us\n", i + 1, rtt_us);
            }
        }
    }

    if (rtts.empty()) {
        std::printf("no replies received\n");
        return;
    }

    std::sort(rtts.begin(), rtts.end());
    auto percentile = [&](double p) -> double {
        auto idx = static_cast<std::size_t>(p * static_cast<double>(rtts.size() - 1));
        return rtts[idx];
    };

    std::printf("\n=== Ping results ===\n");
    std::printf("  sent:     %d\n", pings);
    std::printf("  received: %zu\n", rtts.size());
    std::printf("  min RTT:  %.1f us\n", rtts.front());
    std::printf("  avg RTT:  %.1f us\n",
                [&]{ double s=0; for(auto v:rtts) s+=v; return s/static_cast<double>(rtts.size()); }());
    std::printf("  p50 RTT:  %.1f us\n", percentile(0.50));
    std::printf("  p99 RTT:  %.1f us\n", percentile(0.99));
    std::printf("  p999 RTT: %.1f us\n", percentile(0.999));
    std::printf("  max RTT:  %.1f us\n", rtts.back());
}

// ─── Main ──────────────────────────────────────────────────────────────

static void usage(const char* prog) {
    std::fprintf(stderr,
        "Usage:\n"
        "  %s server [port]                      — receive and measure\n"
        "  %s client <host> [port] [N] [payload] — send N datagrams\n"
        "  %s ping   <host> [port] [N]           — RTT latency\n"
        "\n"
        "Defaults: port=9999, N=100000, payload=64\n",
        prog, prog, prog);
}

int main(int argc, char* argv[]) {
    if (argc < 2) { usage(argv[0]); return 1; }

    std::printf("Thetis %s — udp_bench"
#if defined(THETIS_NET_BACKEND_IOURING)
                " (io_uring)"
#elif defined(THETIS_NET_BACKEND_EPOLL)
                " (epoll)"
#elif defined(THETIS_NET_BACKEND_KQUEUE)
                " (kqueue)"
#endif
                "\n", thetis::version());

    const char* mode = argv[1];

    if (std::strcmp(mode, "server") == 0) {
        uint16_t port = 9999;
        if (argc > 2) port = static_cast<uint16_t>(std::atoi(argv[2]));
        run_server(port);
    } else if (std::strcmp(mode, "client") == 0) {
        if (argc < 3) { usage(argv[0]); return 1; }
        const char* host = argv[2];
        uint16_t port = 9999;
        int msgs = 100000;
        int payload = 64;
        if (argc > 3) port = static_cast<uint16_t>(std::atoi(argv[3]));
        if (argc > 4) msgs = std::atoi(argv[4]);
        if (argc > 5) payload = std::atoi(argv[5]);
        run_client(host, port, msgs, payload);
    } else if (std::strcmp(mode, "ping") == 0) {
        if (argc < 3) { usage(argv[0]); return 1; }
        const char* host = argv[2];
        uint16_t port = 9999;
        int pings = 10000;
        if (argc > 3) port = static_cast<uint16_t>(std::atoi(argv[3]));
        if (argc > 4) pings = std::atoi(argv[4]);
        run_ping(host, port, pings);
    } else {
        usage(argv[0]);
        return 1;
    }

    return 0;
}
