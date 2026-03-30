#pragma once

/// @file dns.hpp
/// @brief Synchronous DNS resolution — hostname to endpoint.
///
/// Uses getaddrinfo(). Blocks the calling thread. Suitable for startup
/// and reconnection paths (not hot path). Returns first IPv4 result.

#include "endpoint.hpp"

#include <netdb.h>
#include <cstring>

namespace thetis::net {

/// Resolve hostname to IPv4 endpoint. Port is in host byte order.
/// Returns endpoint with ip=0 on failure.
inline endpoint resolve(const char* hostname, uint16_t port) {
    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo* result = nullptr;
    int ret = ::getaddrinfo(hostname, nullptr, &hints, &result);
    if (ret != 0 || !result) {
        if (result) ::freeaddrinfo(result);
        return {};
    }

    endpoint ep{};
    auto* sa = reinterpret_cast<struct sockaddr_in*>(result->ai_addr);
    ep.ip = sa->sin_addr.s_addr;
    ep.port = htons(port);

    ::freeaddrinfo(result);
    return ep;
}

} // namespace thetis::net
