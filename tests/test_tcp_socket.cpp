#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "thetis/net/tcp_socket.hpp"
#include "thetis/net/dns.hpp"
#include "thetis/net/event_loop.hpp"

#include <cstring>
#include <thread>
#include <atomic>
#include <vector>

using namespace thetis::net;

// ─── tcp_socket RAII ────────────────────────────────────────────────

TEST_CASE("tcp_socket creation") {
    tcp_socket sock;
    CHECK(sock.valid());
    CHECK(sock.fd() >= 0);
}

TEST_CASE("tcp_socket move semantics") {
    tcp_socket a;
    int fd = a.fd();
    CHECK(a.valid());

    tcp_socket b(std::move(a));
    CHECK(!a.valid());
    CHECK(b.valid());
    CHECK(b.fd() == fd);

    tcp_socket c;
    c = std::move(b);
    CHECK(!b.valid());
    CHECK(c.valid());
    CHECK(c.fd() == fd);
}

TEST_CASE("tcp_socket options") {
    tcp_socket sock;
    CHECK(sock.set_nonblocking());
    CHECK(sock.set_reuse_addr());
    CHECK(sock.set_nodelay());
    CHECK(sock.set_keepalive());
}

// ─── DNS resolve ────────────────────────────────────────────────────

TEST_CASE("dns resolve loopback") {
    auto ep = resolve("localhost", 8080);
    if (ep.ip != 0) {
        CHECK(ep.host_port() == 8080);
    }
}

TEST_CASE("dns resolve invalid") {
    auto ep = resolve("this-domain-does-not-exist-xyzzy.invalid", 80);
    CHECK(ep.ip == 0);
}

// ─── TCP loopback echo via event_loop ───────────────────────────────

namespace {

// Simple TCP echo server running in a background thread
struct echo_server {
    std::atomic<uint16_t> port{0};
    std::atomic<bool> ready{false};
    std::thread thread;

    void start() {
        thread = std::thread([this] { run(); });
        while (!ready.load(std::memory_order_acquire))
            std::this_thread::yield();
        // The kernel backlog queues connections after listen(), but under
        // ASAN/TSAN the server thread may not reach accept() in time for
        // the event loop to get a connect completion.  Brief sleep ensures
        // the server is blocked on accept() before the client connects.
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    void run() {
        int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        int on = 1;
        ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));

        struct sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sa.sin_port = 0;
        ::bind(listen_fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa));

        socklen_t slen = sizeof(sa);
        ::getsockname(listen_fd, reinterpret_cast<struct sockaddr*>(&sa), &slen);
        port.store(ntohs(sa.sin_port), std::memory_order_relaxed);

        ::listen(listen_fd, 1);
        // Signal after listen() — kernel backlog queues connections before accept().
        ready.store(true, std::memory_order_release);

        int client_fd = ::accept(listen_fd, nullptr, nullptr);
        if (client_fd >= 0) {
            char buf[4096];
            for (;;) {
                ssize_t n = ::recv(client_fd, buf, sizeof(buf), 0);
                if (n <= 0) break;
                // Echo back
                ssize_t sent = 0;
                while (sent < n) {
                    ssize_t w = ::send(client_fd, buf + sent,
                                       static_cast<std::size_t>(n - sent), 0);
                    if (w <= 0) break;
                    sent += w;
                }
            }
            ::close(client_fd);
        }
        ::close(listen_fd);
    }

    ~echo_server() { if (thread.joinable()) thread.join(); }
};

// Context for the echo test state machine (no capturing lambdas)
struct echo_ctx {
    event_loop* loop;
    tcp_socket* client;
    const char* send_msg;
    char recv_buf[256];
    ssize_t recv_len;
    int state;  // 0=connecting, 1=writing, 2=reading, 3=done
};

void on_echo_read(completion& c) {
    auto* ctx = static_cast<echo_ctx*>(c.user_data);
    ctx->recv_len = c.bytes_transferred;
    ctx->state = 3;
    ctx->loop->stop();
}

void on_echo_write(completion& c) {
    auto* ctx = static_cast<echo_ctx*>(c.user_data);
    ctx->state = 2;
    ctx->loop->async_read(*ctx->client, ctx->recv_buf, sizeof(ctx->recv_buf),
                          on_echo_read, ctx);
}

void on_echo_connect(completion& c) {
    auto* ctx = static_cast<echo_ctx*>(c.user_data);
    if (c.error != 0) {
        ctx->state = 3;  // error — stop
        ctx->loop->stop();
        return;
    }
    ctx->state = 1;
    ctx->loop->async_write(*ctx->client, ctx->send_msg, std::strlen(ctx->send_msg),
                           on_echo_write, ctx);
}

} // anonymous namespace

TEST_CASE("tcp loopback echo") {
    { event_loop probe; if (!probe.valid()) { MESSAGE("backend not available — skipping"); return; } }

    echo_server server;
    server.start();

    event_loop loop;

    tcp_socket client;
    REQUIRE(client.valid());
    client.set_nonblocking();
    client.set_nodelay();
    REQUIRE(loop.add(client));

    echo_ctx ctx{};
    ctx.loop = &loop;
    ctx.client = &client;
    ctx.send_msg = "hello TCP!";
    ctx.recv_len = 0;
    ctx.state = 0;

    auto dest = endpoint::loopback(server.port.load());
    loop.async_connect(client, dest, on_echo_connect, &ctx);

    int iterations = 0;
    while (ctx.state != 3 && iterations < 200) {
        loop.run_once(50);
        ++iterations;
    }

    CHECK(ctx.state == 3);
    CHECK(ctx.recv_len == static_cast<ssize_t>(std::strlen(ctx.send_msg)));
    CHECK(std::memcmp(ctx.recv_buf, ctx.send_msg,
                      static_cast<std::size_t>(ctx.recv_len)) == 0);
}

// ─── Connect refused ────────────────────────────────────────────────

namespace {
struct refused_ctx {
    bool fired;
    int error;
};

void on_refused(completion& c) {
    auto* ctx = static_cast<refused_ctx*>(c.user_data);
    ctx->fired = true;
    ctx->error = c.error;
}
} // anonymous namespace

TEST_CASE("tcp connect refused") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    tcp_socket sock;
    REQUIRE(sock.valid());
    sock.set_nonblocking();
    REQUIRE(loop.add(sock));

    refused_ctx ctx{false, 0};
    auto dest = endpoint::loopback(1);  // port 1 should refuse

    loop.async_connect(sock, dest, on_refused, &ctx);

    int iterations = 0;
    while (!ctx.fired && iterations < 100) {
        loop.run_once(50);
        ++iterations;
    }

    CHECK(ctx.fired);
    CHECK(ctx.error != 0);
}

// ─── Large write (partial send) ─────────────────────────────────────

namespace {

// Server that reads everything and counts bytes
struct sink_server {
    std::atomic<uint16_t> port{0};
    std::atomic<bool> ready{false};
    std::atomic<int> total_received{0};
    std::thread thread;

    void start() {
        thread = std::thread([this] { run(); });
        while (!ready.load(std::memory_order_acquire))
            std::this_thread::yield();
        // The kernel backlog queues connections after listen(), but under
        // ASAN/TSAN the server thread may not reach accept() in time for
        // the event loop to get a connect completion.  Brief sleep ensures
        // the server is blocked on accept() before the client connects.
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    void run() {
        int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        int on = 1;
        ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));

        struct sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sa.sin_port = 0;
        ::bind(listen_fd, reinterpret_cast<struct sockaddr*>(&sa), sizeof(sa));

        socklen_t slen = sizeof(sa);
        ::getsockname(listen_fd, reinterpret_cast<struct sockaddr*>(&sa), &slen);
        port.store(ntohs(sa.sin_port), std::memory_order_relaxed);

        ::listen(listen_fd, 1);
        // Signal after listen() — kernel backlog queues connections before accept().
        ready.store(true, std::memory_order_release);

        int client_fd = ::accept(listen_fd, nullptr, nullptr);
        if (client_fd >= 0) {
            char buf[4096];
            int total = 0;
            for (;;) {
                ssize_t n = ::recv(client_fd, buf, sizeof(buf), 0);
                if (n <= 0) break;
                total += static_cast<int>(n);
            }
            total_received.store(total);
            ::close(client_fd);
        }
        ::close(listen_fd);
    }

    ~sink_server() { if (thread.joinable()) thread.join(); }
};

struct large_write_ctx {
    event_loop* loop;
    tcp_socket* client;
    const char* data;
    std::size_t data_len;
    bool done;
    ssize_t result;
};

void on_large_write(completion& c) {
    auto* ctx = static_cast<large_write_ctx*>(c.user_data);
    ctx->done = true;
    ctx->result = c.bytes_transferred;
    ctx->loop->stop();
}

void on_large_connect(completion& c) {
    auto* ctx = static_cast<large_write_ctx*>(c.user_data);
    if (c.error != 0) {
        ctx->done = true;
        ctx->result = -1;
        ctx->loop->stop();
        return;
    }
    ctx->loop->async_write(*ctx->client, ctx->data, ctx->data_len,
                           on_large_write, ctx);
}

} // anonymous namespace

TEST_CASE("tcp partial write") {
    { event_loop probe; if (!probe.valid()) { MESSAGE("backend not available — skipping"); return; } }

    sink_server server;
    server.start();

    const int LARGE_SIZE = 256 * 1024;
    std::vector<char> large_data(static_cast<std::size_t>(LARGE_SIZE), 'X');

    event_loop loop;

    tcp_socket client;
    REQUIRE(client.valid());
    client.set_nonblocking();
    REQUIRE(loop.add(client));

    large_write_ctx ctx{};
    ctx.loop = &loop;
    ctx.client = &client;
    ctx.data = large_data.data();
    ctx.data_len = static_cast<std::size_t>(LARGE_SIZE);
    ctx.done = false;
    ctx.result = 0;

    auto dest = endpoint::loopback(server.port.load());
    loop.async_connect(client, dest, on_large_connect, &ctx);

    int iterations = 0;
    while (!ctx.done && iterations < 200) {
        loop.run_once(50);
        ++iterations;
    }

    CHECK(ctx.done);
    CHECK(ctx.result == LARGE_SIZE);

    // Close client to signal EOF to server
    loop.remove(client);
}
