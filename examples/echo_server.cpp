/// @file echo_server.cpp
/// @brief UDP echo server — receives datagrams and sends them back.
///
/// Usage: echo_server [port]   (default: 7777)

#include "thetis/net/event_loop.hpp"
#include "thetis/thetis.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>

using namespace thetis::net;

static event_loop* g_loop = nullptr;

static void on_signal(int) {
    if (g_loop) g_loop->stop();
}

struct echo_state {
    event_loop* loop;
    udp_socket* sock;
    char buf[2048];
};

static void on_recv(completion& c);

static void rearm_recv(echo_state* state) {
    state->loop->async_recv_from(*state->sock, state->buf, sizeof(state->buf),
                                  on_recv, state);
}

static void on_send(completion& c) {
    auto* state = static_cast<echo_state*>(c.user_data);
    if (c.error != 0) {
        std::fprintf(stderr, "send error: %d\n", c.error);
    }
    // Re-arm receive after send completes
    rearm_recv(state);
}

static void on_recv(completion& c) {
    auto* state = static_cast<echo_state*>(c.user_data);

    if (c.error != 0) {
        std::fprintf(stderr, "recv error: %d\n", c.error);
        rearm_recv(state);
        return;
    }

    std::printf("echo %zd bytes from port %u\n",
                c.bytes_transferred, c.remote.host_port());

    // Echo back
    state->loop->async_send_to(*state->sock, state->buf,
                                static_cast<std::size_t>(c.bytes_transferred),
                                c.remote, on_send, state);
    state->loop->flush();
}

int main(int argc, char* argv[]) {
    uint16_t port = 7777;
    if (argc > 1) port = static_cast<uint16_t>(std::atoi(argv[1]));

    std::printf("Thetis %s — UDP echo server on port %u\n",
                thetis::version(), port);

    udp_socket sock;
    if (!sock.valid()) { std::perror("socket"); return 1; }
    if (!sock.set_reuse_addr()) { std::perror("reuse_addr"); return 1; }
    if (!sock.set_nonblocking()) { std::perror("nonblocking"); return 1; }
    if (!sock.bind(endpoint::any(port))) { std::perror("bind"); return 1; }

    event_loop loop;
    if (!loop.valid()) { std::perror("event_loop"); return 1; }
    if (!loop.add(sock)) { std::perror("add"); return 1; }

    g_loop = &loop;
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    echo_state state{&loop, &sock, {}};
    rearm_recv(&state);

    std::printf("listening... (ctrl-c to stop)\n");
    loop.run();
    std::printf("stopped.\n");

    return 0;
}
