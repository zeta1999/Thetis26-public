#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "thetis/net/event_loop.hpp"

#include <cstring>
#include <thread>

using namespace thetis::net;

// ─── Event loop basics ─────────────────────────────────────────────────

TEST_CASE("event_loop creates successfully") {
    event_loop loop;
    if (!loop.valid()) {
        MESSAGE("backend not available — skipping");
        return;
    }
    CHECK(loop.valid());
}

TEST_CASE("event_loop add/remove socket") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }
    REQUIRE(loop.valid());

    udp_socket sock;
    REQUIRE(sock.valid());
    REQUIRE(sock.set_nonblocking());

    CHECK(loop.add(sock));
    CHECK(loop.remove(sock));
}

TEST_CASE("event_loop run_once with 0 timeout returns immediately") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }
    REQUIRE(loop.valid());
    // No sockets, no pending ops — should return 0 completions
    int n = loop.run_once(0);
    CHECK(n == 0);
}

// ─── UDP echo loopback ─────────────────────────────────────────────────

TEST_CASE("UDP send and receive on loopback") {
    // Server socket: bind to ephemeral port on loopback
    udp_socket server;
    REQUIRE(server.valid());
    REQUIRE(server.set_reuse_addr());
    REQUIRE(server.set_nonblocking());
    // Bind to a specific port so client knows where to send
    auto server_ep = endpoint::loopback(0);
    REQUIRE(server.bind(server_ep));

    // Get the actual port assigned
    struct sockaddr_in bound_addr{};
    socklen_t addr_len = sizeof(bound_addr);
    REQUIRE(::getsockname(server.fd(),
                          reinterpret_cast<struct sockaddr*>(&bound_addr),
                          &addr_len) == 0);
    auto actual_port = ntohs(bound_addr.sin_port);
    REQUIRE(actual_port > 0);

    auto dest = endpoint::loopback(actual_port);

    // Client socket
    udp_socket client;
    REQUIRE(client.valid());
    REQUIRE(client.set_nonblocking());
    REQUIRE(client.bind(endpoint::any(0)));

    // Event loop
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }
    REQUIRE(loop.add(server));
    REQUIRE(loop.add(client));

    // --- Send from client ---
    const char msg[] = "hello thetis";
    bool send_done = false;

    loop.async_send_to(client, msg, sizeof(msg), dest,
        [](completion& c) {
            auto* done = static_cast<bool*>(c.user_data);
            *done = true;
            CHECK(c.error == 0);
            CHECK(c.bytes_transferred == static_cast<ssize_t>(sizeof("hello thetis")));
        }, &send_done);

    // Flush sends and harvest completions
    // (io_uring: flush submits SQEs, run_once drains CQEs)
    loop.flush();
    loop.run_once(10);
    CHECK(send_done);

    // --- Receive on server ---
    char recv_buf[256]{};
    bool recv_done = false;

    struct recv_ctx {
        bool* done;
        char* buf;
    } ctx{&recv_done, recv_buf};

    loop.async_recv_from(server, recv_buf, sizeof(recv_buf),
        [](completion& c) {
            auto* rx = static_cast<recv_ctx*>(c.user_data);
            *rx->done = true;
            CHECK(c.error == 0);
            CHECK(c.bytes_transferred > 0);
            CHECK(std::strcmp(rx->buf, "hello thetis") == 0);
        }, &ctx);

    // Poll for the recv
    int completions = 0;
    for (int i = 0; i < 100 && !recv_done; ++i) {
        completions += loop.run_once(10);
    }

    CHECK(recv_done);
    CHECK(completions > 0);
}

// ─── Multiple send/recv ────────────────────────────────────────────────

TEST_CASE("UDP multiple messages") {
    udp_socket sock;
    REQUIRE(sock.valid());
    REQUIRE(sock.set_reuse_addr());
    REQUIRE(sock.set_nonblocking());
    REQUIRE(sock.bind(endpoint::any(0)));

    struct sockaddr_in bound_addr{};
    socklen_t addr_len = sizeof(bound_addr);
    REQUIRE(::getsockname(sock.fd(),
                          reinterpret_cast<struct sockaddr*>(&bound_addr),
                          &addr_len) == 0);
    auto port = ntohs(bound_addr.sin_port);
    auto dest = endpoint::loopback(port);

    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }
    REQUIRE(loop.add(sock));

    // Send 5 messages to self
    constexpr int N = 5;
    char send_bufs[N][32];
    int send_count = 0;

    for (int i = 0; i < N; ++i) {
        std::snprintf(send_bufs[i], sizeof(send_bufs[i]), "msg-%d", i);
        loop.async_send_to(sock, send_bufs[i],
                           std::strlen(send_bufs[i]) + 1, dest,
            [](completion& c) {
                auto* cnt = static_cast<int*>(c.user_data);
                if (c.error == 0) ++(*cnt);
            }, &send_count);
    }

    loop.flush();
    loop.run_once(10);
    CHECK(send_count == N);

    // Receive all 5
    char recv_bufs[N][256]{};
    int recv_count = 0;

    struct multi_ctx {
        int* count;
    } mctx{&recv_count};

    for (int i = 0; i < N; ++i) {
        loop.async_recv_from(sock, recv_bufs[i], sizeof(recv_bufs[i]),
            [](completion& c) {
                auto* mx = static_cast<multi_ctx*>(c.user_data);
                if (c.error == 0 && c.bytes_transferred > 0) {
                    ++(*mx->count);
                }
            }, &mctx);
    }

    for (int i = 0; i < 200 && recv_count < N; ++i) {
        loop.run_once(10);
    }

    CHECK(recv_count == N);
}

// ─── Stop ──────────────────────────────────────────────────────────────

TEST_CASE("event_loop stop from callback") {
    event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    udp_socket sock;
    REQUIRE(sock.valid());
    REQUIRE(sock.set_nonblocking());
    REQUIRE(sock.bind(endpoint::any(0)));
    REQUIRE(loop.add(sock));

    struct sockaddr_in bound_addr{};
    socklen_t addr_len = sizeof(bound_addr);
    REQUIRE(::getsockname(sock.fd(),
                          reinterpret_cast<struct sockaddr*>(&bound_addr),
                          &addr_len) == 0);
    auto port = ntohs(bound_addr.sin_port);
    auto dest = endpoint::loopback(port);

    // Send a message, recv callback calls stop()
    const char msg[] = "stop";

    loop.async_send_to(sock, msg, sizeof(msg), dest,
        [](completion&) {}, nullptr);
    loop.flush();
    loop.run_once(10);  // harvest send completion

    char stop_recv_buf[32];
    loop.async_recv_from(sock, stop_recv_buf, sizeof(stop_recv_buf),
        [](completion& c) {
            auto* lp = static_cast<event_loop*>(c.user_data);
            lp->stop();
        }, &loop);

    // run() should return once stop() is called from the recv callback
    std::thread t([&] { loop.run(); });
    t.join();  // Should complete quickly
    CHECK(true);
}

// ─── Multishot recv (io_uring only) ───────────────────────────────────

#if defined(THETIS_NET_BACKEND_IOURING)

TEST_CASE("multishot recv — single message") {
    udp_socket server;
    REQUIRE(server.valid());
    REQUIRE(server.set_reuse_addr());
    REQUIRE(server.set_nonblocking());
    REQUIRE(server.bind(endpoint::loopback(0)));

    struct sockaddr_in bound_addr{};
    socklen_t addr_len = sizeof(bound_addr);
    REQUIRE(::getsockname(server.fd(),
                          reinterpret_cast<struct sockaddr*>(&bound_addr),
                          &addr_len) == 0);
    auto dest = endpoint::loopback(ntohs(bound_addr.sin_port));

    udp_socket client;
    REQUIRE(client.valid());
    REQUIRE(client.set_nonblocking());
    REQUIRE(client.bind(endpoint::any(0)));

    event_loop loop;
    REQUIRE(loop.valid());

    // Enable multishot BEFORE adding sockets
    loop.enable_multishot_recv();
    CHECK(loop.multishot_recv_enabled());

    REQUIRE(loop.add(server));
    REQUIRE(loop.add(client));

    // Send a message
    const char msg[] = "multishot test";
    bool send_done = false;
    loop.async_send_to(client, msg, sizeof(msg), dest,
        [](completion& c) {
            auto* done = static_cast<bool*>(c.user_data);
            *done = true;
            CHECK(c.error == 0);
        }, &send_done);
    loop.flush();
    loop.run_once(10);
    CHECK(send_done);

    // Receive via multishot path
    char recv_buf[256]{};
    bool recv_done = false;
    struct recv_ctx {
        bool* done;
        char* buf;
    } ctx{&recv_done, recv_buf};

    loop.async_recv_from(server, recv_buf, sizeof(recv_buf),
        [](completion& c) {
            auto* rx = static_cast<recv_ctx*>(c.user_data);
            *rx->done = true;
            CHECK(c.error == 0);
            CHECK(c.bytes_transferred > 0);
            CHECK(std::strcmp(rx->buf, "multishot test") == 0);
        }, &ctx);

    for (int i = 0; i < 100 && !recv_done; ++i) {
        loop.run_once(10);
    }
    CHECK(recv_done);
}

TEST_CASE("multishot recv — multiple messages") {
    udp_socket sock;
    REQUIRE(sock.valid());
    REQUIRE(sock.set_reuse_addr());
    REQUIRE(sock.set_nonblocking());
    REQUIRE(sock.bind(endpoint::any(0)));

    struct sockaddr_in bound_addr{};
    socklen_t addr_len = sizeof(bound_addr);
    REQUIRE(::getsockname(sock.fd(),
                          reinterpret_cast<struct sockaddr*>(&bound_addr),
                          &addr_len) == 0);
    auto dest = endpoint::loopback(ntohs(bound_addr.sin_port));

    event_loop loop;
    REQUIRE(loop.valid());
    loop.enable_multishot_recv();
    REQUIRE(loop.add(sock));

    // Send N messages to self
    constexpr int N = 10;
    char send_bufs[N][64];
    int send_count = 0;

    for (int i = 0; i < N; ++i) {
        std::snprintf(send_bufs[i], sizeof(send_bufs[i]), "ms-msg-%d", i);
        loop.async_send_to(sock, send_bufs[i],
                           std::strlen(send_bufs[i]) + 1, dest,
            [](completion& c) {
                auto* cnt = static_cast<int*>(c.user_data);
                if (c.error == 0) ++(*cnt);
            }, &send_count);
    }

    loop.flush();
    for (int i = 0; i < 50 && send_count < N; ++i) {
        loop.run_once(10);
    }
    CHECK(send_count == N);

    // Receive all N via multishot
    char recv_bufs[N][256]{};
    int recv_count = 0;

    struct multi_ctx {
        int* count;
    } mctx{&recv_count};

    for (int i = 0; i < N; ++i) {
        loop.async_recv_from(sock, recv_bufs[i], sizeof(recv_bufs[i]),
            [](completion& c) {
                auto* mx = static_cast<multi_ctx*>(c.user_data);
                if (c.error == 0 && c.bytes_transferred > 0) {
                    ++(*mx->count);
                }
            }, &mctx);
    }

    for (int i = 0; i < 500 && recv_count < N; ++i) {
        loop.run_once(10);
    }
    CHECK(recv_count == N);
}

TEST_CASE("zero-copy send — single message") {
    udp_socket sock;
    REQUIRE(sock.valid());
    REQUIRE(sock.set_reuse_addr());
    REQUIRE(sock.set_nonblocking());
    REQUIRE(sock.bind(endpoint::any(0)));

    struct sockaddr_in bound_addr{};
    socklen_t addr_len = sizeof(bound_addr);
    REQUIRE(::getsockname(sock.fd(),
                          reinterpret_cast<struct sockaddr*>(&bound_addr),
                          &addr_len) == 0);
    auto dest = endpoint::loopback(ntohs(bound_addr.sin_port));

    event_loop loop;
    REQUIRE(loop.valid());
    loop.enable_zerocopy_send();
    CHECK(loop.zerocopy_send_enabled());
    REQUIRE(loop.add(sock));

    // Send via zero-copy path
    const char msg[] = "zerocopy test";
    int send_done = 0;

    loop.async_send_to(sock, msg, sizeof(msg), dest,
        [](completion& c) {
            auto* done = static_cast<int*>(c.user_data);
            if (c.error == 0 && c.bytes_transferred > 0) *done = 1;
        }, &send_done);

    for (int i = 0; i < 100 && !send_done; ++i) {
        loop.run_once(10);
    }
    CHECK(send_done == 1);

    // Receive it back
    char rx_buf[256]{};
    int recv_done = 0;

    loop.async_recv_from(sock, rx_buf, sizeof(rx_buf),
        [](completion& c) {
            auto* done = static_cast<int*>(c.user_data);
            if (c.error == 0 && c.bytes_transferred > 0) *done = 1;
        }, &recv_done);

    for (int i = 0; i < 100 && !recv_done; ++i) {
        loop.run_once(10);
    }
    CHECK(recv_done == 1);
    CHECK(std::strcmp(rx_buf, "zerocopy test") == 0);
}

TEST_CASE("zero-copy send — multiple messages") {
    udp_socket sock;
    REQUIRE(sock.valid());
    REQUIRE(sock.set_reuse_addr());
    REQUIRE(sock.set_nonblocking());
    REQUIRE(sock.bind(endpoint::any(0)));

    struct sockaddr_in bound_addr{};
    socklen_t addr_len = sizeof(bound_addr);
    REQUIRE(::getsockname(sock.fd(),
                          reinterpret_cast<struct sockaddr*>(&bound_addr),
                          &addr_len) == 0);
    auto dest = endpoint::loopback(ntohs(bound_addr.sin_port));

    event_loop loop;
    REQUIRE(loop.valid());
    loop.enable_zerocopy_send();
    REQUIRE(loop.add(sock));

    constexpr int N = 20;
    // Buffers must remain valid until ZC notification fires
    char send_bufs[N][64];
    int send_count = 0;

    for (int i = 0; i < N; ++i) {
        std::snprintf(send_bufs[i], sizeof(send_bufs[i]), "zc-msg-%d", i);
        loop.async_send_to(sock, send_bufs[i],
                           std::strlen(send_bufs[i]) + 1, dest,
            [](completion& c) {
                auto* cnt = static_cast<int*>(c.user_data);
                if (c.error == 0) ++(*cnt);
            }, &send_count);
    }

    for (int i = 0; i < 200 && send_count < N; ++i) {
        loop.run_once(10);
    }
    CHECK(send_count == N);

    // Receive all
    char recv_bufs[N][256]{};
    int recv_count = 0;

    struct multi_ctx { int* count; } mctx{&recv_count};

    for (int i = 0; i < N; ++i) {
        loop.async_recv_from(sock, recv_bufs[i], sizeof(recv_bufs[i]),
            [](completion& c) {
                auto* mx = static_cast<multi_ctx*>(c.user_data);
                if (c.error == 0 && c.bytes_transferred > 0) ++(*mx->count);
            }, &mctx);
    }

    for (int i = 0; i < 500 && recv_count < N; ++i) {
        loop.run_once(10);
    }
    CHECK(recv_count == N);
}

#endif // THETIS_NET_BACKEND_IOURING
