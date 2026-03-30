#pragma once

/// @file http_client.hpp
/// @brief Minimal HTTP/1.1 client — WebSocket upgrade handshake only.
///
/// Builds a GET request with Upgrade: websocket headers, parses the
/// 101 Switching Protocols response and validates Sec-WebSocket-Accept.

#include "thetis/crypto/sha256.hpp"
#include "thetis/crypto/base64.hpp"

#include <mbedtls/sha1.h>

#include <cstdint>
#include <cstring>
#include <string>

namespace thetis::net {

/// WebSocket upgrade handshake result.
struct ws_handshake_result {
    bool success{false};
    int status_code{0};
    std::size_t headers_len{0};  // Total bytes consumed by HTTP headers (including \r\n\r\n)
    std::string error;
};

/// Build an HTTP/1.1 GET request for WebSocket upgrade.
/// Returns the full request string and the generated Sec-WebSocket-Key.
inline std::pair<std::string, std::string>
build_ws_upgrade_request(const char* host, const char* path,
                         const uint8_t random_key[16]) {
    // Sec-WebSocket-Key is base64-encoded 16 random bytes
    auto ws_key = crypto::base64_encode(random_key, 16);

    std::string req;
    req.reserve(512);
    req += "GET ";
    req += path;
    req += " HTTP/1.1\r\n";
    req += "Host: ";
    req += host;
    req += "\r\n";
    req += "Upgrade: websocket\r\n";
    req += "Connection: Upgrade\r\n";
    req += "Sec-WebSocket-Key: ";
    req += ws_key;
    req += "\r\n";
    req += "Sec-WebSocket-Version: 13\r\n";
    req += "\r\n";

    return {req, ws_key};
}

/// Validate the server's 101 Switching Protocols response.
/// Checks status line and Sec-WebSocket-Accept header.
inline ws_handshake_result
validate_ws_upgrade_response(const char* response, std::size_t len,
                              const std::string& ws_key) {
    ws_handshake_result result;

    // Find end of headers
    std::string resp(response, len);
    auto header_end = resp.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        result.error = "incomplete response";
        return result;
    }

    // Parse status line: "HTTP/1.1 101 ..."
    if (resp.compare(0, 7, "HTTP/1.") != 0) {
        result.error = "not HTTP response";
        return result;
    }

    auto sp1 = resp.find(' ');
    if (sp1 == std::string::npos) {
        result.error = "malformed status line";
        return result;
    }
    result.status_code = std::atoi(resp.c_str() + sp1 + 1);

    if (result.status_code != 101) {
        result.error = "expected 101, got " + std::to_string(result.status_code);
        return result;
    }

    // Compute expected Sec-WebSocket-Accept
    // SHA-1(ws_key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11")
    static const char* magic = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    std::string concat = ws_key + magic;

    unsigned char sha1_hash[20];
    mbedtls_sha1(reinterpret_cast<const unsigned char*>(concat.c_str()),
                 concat.size(), sha1_hash);
    auto expected_accept = crypto::base64_encode(sha1_hash, 20);

    // Find Sec-WebSocket-Accept header (case-insensitive search)
    auto find_header = [&](const char* name) -> std::string {
        std::string lower_resp = resp;
        std::string lower_name = name;
        // Simple lowercase conversion for ASCII headers
        for (auto& c : lower_resp) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (auto& c : lower_name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        auto pos = lower_resp.find("\r\n" + lower_name + ": ");
        if (pos == std::string::npos) return {};
        pos += 2 + lower_name.size() + 2;
        auto end = resp.find("\r\n", pos);
        if (end == std::string::npos) return {};
        return resp.substr(pos, end - pos);
    };

    auto actual_accept = find_header("sec-websocket-accept");
    if (actual_accept.empty()) {
        result.error = "missing Sec-WebSocket-Accept header";
        return result;
    }

    if (actual_accept != expected_accept) {
        result.error = "Sec-WebSocket-Accept mismatch";
        return result;
    }

    result.success = true;
    result.headers_len = header_end + 4;  // Include the \r\n\r\n
    return result;
}

/// Check if a response buffer contains complete HTTP headers
/// (ends with \r\n\r\n).
inline bool has_complete_headers(const char* buf, std::size_t len) {
    if (len < 4) return false;
    for (std::size_t i = 0; i <= len - 4; ++i) {
        if (buf[i] == '\r' && buf[i+1] == '\n' &&
            buf[i+2] == '\r' && buf[i+3] == '\n') {
            return true;
        }
    }
    return false;
}

} // namespace thetis::net
