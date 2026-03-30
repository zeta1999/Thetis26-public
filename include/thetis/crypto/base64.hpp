#pragma once

/// @file base64.hpp
/// @brief Base64 encode/decode — wrapping mbedTLS.
///
/// Used for WebSocket handshake (Sec-WebSocket-Key) and CEX auth.

#include <mbedtls/base64.h>

#include <cstdint>
#include <cstring>
#include <string>

namespace thetis::crypto {

/// Base64-encode binary data. Returns encoded string.
inline std::string base64_encode(const void* data, std::size_t len) {
    // Output size: 4 * ceil(len/3) + 1 (null terminator)
    std::size_t out_len = 0;
    mbedtls_base64_encode(nullptr, 0, &out_len,
                          static_cast<const unsigned char*>(data), len);

    std::string out(out_len, '\0');
    mbedtls_base64_encode(reinterpret_cast<unsigned char*>(out.data()),
                          out.size(), &out_len,
                          static_cast<const unsigned char*>(data), len);
    // Remove trailing null
    if (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
}

/// Base64-decode string. Returns decoded bytes.
inline std::string base64_decode(const char* data, std::size_t len) {
    std::size_t out_len = 0;
    mbedtls_base64_decode(nullptr, 0, &out_len,
                          reinterpret_cast<const unsigned char*>(data), len);

    std::string out(out_len, '\0');
    mbedtls_base64_decode(reinterpret_cast<unsigned char*>(out.data()),
                          out.size(), &out_len,
                          reinterpret_cast<const unsigned char*>(data), len);
    out.resize(out_len);
    return out;
}

} // namespace thetis::crypto
