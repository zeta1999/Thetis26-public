#pragma once

/// @file url.hpp
/// @brief Parse wss://host:port/path URLs.

#include <cstdint>
#include <cstring>
#include <string>

namespace thetis::net {

struct parsed_url {
    std::string scheme;     // "wss" or "ws"
    std::string host;       // hostname
    uint16_t port{0};       // 0 = use default (443 for wss, 80 for ws)
    std::string path;       // "/ws/btcusdt@depth" etc.
    bool tls{false};        // true if wss://

    uint16_t effective_port() const {
        if (port != 0) return port;
        return tls ? 443 : 80;
    }
};

/// Parse a URL string. Returns empty scheme on failure.
inline parsed_url parse_url(const char* url) {
    parsed_url result{};

    // Scheme
    const char* p = url;
    if (std::strncmp(p, "wss://", 6) == 0) {
        result.scheme = "wss";
        result.tls = true;
        p += 6;
    } else if (std::strncmp(p, "ws://", 5) == 0) {
        result.scheme = "ws";
        result.tls = false;
        p += 5;
    } else if (std::strncmp(p, "https://", 8) == 0) {
        result.scheme = "https";
        result.tls = true;
        p += 8;
    } else if (std::strncmp(p, "http://", 7) == 0) {
        result.scheme = "http";
        result.tls = false;
        p += 7;
    } else {
        return result;  // Unknown scheme
    }

    // Host (up to ':', '/', or end)
    const char* host_start = p;
    while (*p && *p != ':' && *p != '/') ++p;
    result.host.assign(host_start, p);

    // Port (optional)
    if (*p == ':') {
        ++p;
        const char* port_start = p;
        while (*p >= '0' && *p <= '9') ++p;
        if (p > port_start) {
            result.port = static_cast<uint16_t>(std::atoi(
                std::string(port_start, p).c_str()));
        }
    }

    // Path (optional, default "/")
    if (*p == '/') {
        result.path = p;
    } else {
        result.path = "/";
    }

    return result;
}

} // namespace thetis::net
