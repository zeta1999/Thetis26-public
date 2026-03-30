#pragma once

/// @file hex.hpp
/// @brief Hex encode/decode — pure C++, no dependencies.
///
/// Used for CEX API signature encoding.

#include <cstdint>
#include <cstring>
#include <string>

namespace thetis::crypto {

/// Hex-encode binary data (lowercase).
inline std::string hex_encode(const void* data, std::size_t len) {
    static constexpr char hex[] = "0123456789abcdef";
    auto* p = static_cast<const uint8_t*>(data);
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(hex[p[i] >> 4]);
        out.push_back(hex[p[i] & 0x0F]);
    }
    return out;
}

/// Hex-decode string. Returns empty string on invalid input.
inline std::string hex_decode(const char* data, std::size_t len) {
    if (len % 2 != 0) return {};

    auto from_hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };

    std::string out;
    out.reserve(len / 2);
    for (std::size_t i = 0; i < len; i += 2) {
        int hi = from_hex(data[i]);
        int lo = from_hex(data[i + 1]);
        if (hi < 0 || lo < 0) return {};
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return out;
}

} // namespace thetis::crypto
