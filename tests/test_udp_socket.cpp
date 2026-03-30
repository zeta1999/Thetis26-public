#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "thetis/net/endpoint.hpp"
#include "thetis/net/udp_socket.hpp"
#include "thetis/net/buffer_pool.hpp"

using namespace thetis::net;

// ─── Endpoint ──────────────────────────────────────────────────────────

TEST_CASE("endpoint::from parses IP and port") {
    auto ep = endpoint::from("192.168.1.1", 8080);
    CHECK(ep.host_port() == 8080);
    CHECK(ep.port == htons(8080));
}

TEST_CASE("endpoint::any binds to 0.0.0.0") {
    auto ep = endpoint::any(0);
    CHECK(ep.ip == INADDR_ANY);
}

TEST_CASE("endpoint::loopback is 127.0.0.1") {
    auto ep = endpoint::loopback(1234);
    CHECK(ep.ip == htonl(INADDR_LOOPBACK));
    CHECK(ep.host_port() == 1234);
}

TEST_CASE("endpoint::is_multicast") {
    CHECK(endpoint::from("224.0.0.1", 5000).is_multicast());
    CHECK(endpoint::from("239.255.255.250", 1900).is_multicast());
    CHECK_FALSE(endpoint::from("192.168.1.1", 80).is_multicast());
    CHECK_FALSE(endpoint::from("127.0.0.1", 80).is_multicast());
}

TEST_CASE("endpoint round-trip through sockaddr_in") {
    auto ep = endpoint::from("10.0.0.5", 9999);
    auto sa = ep.to_sockaddr();
    auto ep2 = endpoint::from_sockaddr(sa);
    CHECK(ep == ep2);
}

// ─── UdpSocket ─────────────────────────────────────────────────────────

TEST_CASE("udp_socket creates a valid fd") {
    udp_socket sock;
    CHECK(sock.valid());
    CHECK(sock.fd() >= 0);
}

TEST_CASE("udp_socket bind to ephemeral port") {
    udp_socket sock;
    REQUIRE(sock.valid());
    CHECK(sock.set_reuse_addr());
    CHECK(sock.bind(endpoint::any(0)));
}

TEST_CASE("udp_socket set nonblocking") {
    udp_socket sock;
    REQUIRE(sock.valid());
    CHECK(sock.set_nonblocking());
}

TEST_CASE("udp_socket move constructor") {
    udp_socket a;
    REQUIRE(a.valid());
    int fd = a.fd();

    udp_socket b(std::move(a));
    CHECK_FALSE(a.valid());
    CHECK(b.valid());
    CHECK(b.fd() == fd);
}

TEST_CASE("udp_socket set multicast options") {
    udp_socket sock;
    REQUIRE(sock.valid());
    CHECK(sock.set_multicast_ttl(4));
    CHECK(sock.set_multicast_loop(true));
    CHECK(sock.set_multicast_loop(false));
}

TEST_CASE("udp_socket set buffer sizes") {
    udp_socket sock;
    REQUIRE(sock.valid());
    CHECK(sock.set_recv_buffer_size(65536));
    CHECK(sock.set_send_buffer_size(65536));
}

// ─── BufferPool ────────────────────────────────────────────────────────

TEST_CASE("buffer_pool acquire and release") {
    buffer_pool<1024, 4> pool;
    CHECK(pool.available() == 4);

    auto* b1 = pool.acquire();
    REQUIRE(b1 != nullptr);
    CHECK(pool.available() == 3);

    auto* b2 = pool.acquire();
    auto* b3 = pool.acquire();
    auto* b4 = pool.acquire();
    REQUIRE(b4 != nullptr);
    CHECK(pool.available() == 0);

    // Pool exhausted
    CHECK(pool.acquire() == nullptr);

    pool.release(b1);
    CHECK(pool.available() == 1);

    auto* b5 = pool.acquire();
    CHECK(b5 != nullptr);
    CHECK(pool.available() == 0);

    pool.release(b2);
    pool.release(b3);
    pool.release(b4);
    pool.release(b5);
    CHECK(pool.available() == 4);
}

TEST_CASE("buffer_pool buffer has correct size") {
    buffer_pool<2048, 8> pool;
    CHECK(pool.buf_size() == 2048);
    CHECK(pool.pool_size() == 8);

    auto* buf = pool.acquire();
    REQUIRE(buf != nullptr);
    CHECK(buf->len == 0);

    // Write to buffer
    std::memset(buf->data, 0xAB, 2048);
    buf->len = 2048;
    CHECK(buf->len == 2048);

    pool.release(buf);
}
