#pragma once

/// @file endpoint.hpp
/// @brief IP:port value type for UDP endpoints (IPv4).

#include <sys/socket.h>
#include <arpa/inet.h>
#include <cstdint>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>    // struct sockaddr_in (lwIP needs this explicitly)

namespace thetis::net {

struct endpoint {
    uint32_t ip{0};     // network byte order
    uint16_t port{0};   // network byte order

    static endpoint from(const char* ip_str, uint16_t host_port) {
        endpoint ep;
        ::inet_pton(AF_INET, ip_str, &ep.ip);
        ep.port = htons(host_port);
        return ep;
    }

    static endpoint any(uint16_t host_port) {
        return {INADDR_ANY, htons(host_port)};
    }

    static endpoint loopback(uint16_t host_port) {
        return {htonl(INADDR_LOOPBACK), htons(host_port)};
    }

    static endpoint multicast(const char* group, uint16_t host_port) {
        return from(group, host_port);
    }

    bool is_multicast() const {
        // 224.0.0.0/4: first nibble is 0xE in network byte order
        auto first_byte = static_cast<uint8_t>(ip & 0xFF);
        return (first_byte & 0xF0) == 0xE0;
    }

    struct sockaddr_in to_sockaddr() const {
        struct sockaddr_in sa{};
        sa.sin_family = AF_INET;
        sa.sin_addr.s_addr = ip;
        sa.sin_port = port;
        return sa;
    }

    static endpoint from_sockaddr(const struct sockaddr_in& sa) {
        return {sa.sin_addr.s_addr, sa.sin_port};
    }

    uint16_t host_port() const { return ntohs(port); }

    bool operator==(const endpoint& o) const {
        return ip == o.ip && port == o.port;
    }
    bool operator!=(const endpoint& o) const { return !(*this == o); }
};

} // namespace thetis::net
