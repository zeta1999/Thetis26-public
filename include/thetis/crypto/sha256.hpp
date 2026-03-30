#pragma once

/// @file sha256.hpp
/// @brief SHA-256 hash and HMAC-SHA-256 — wrapping mbedTLS.
///
/// Used for CEX API authentication (signing requests).

#include <mbedtls/sha256.h>
#include <mbedtls/md.h>

#include <cstdint>
#include <cstring>
#include <array>

namespace thetis::crypto {

static constexpr std::size_t SHA256_SIZE = 32;

using sha256_hash = std::array<uint8_t, SHA256_SIZE>;

/// Compute SHA-256 hash of input data.
inline sha256_hash sha256(const void* data, std::size_t len) {
    sha256_hash out{};
    mbedtls_sha256(static_cast<const unsigned char*>(data), len,
                   out.data(), 0 /* not SHA-224 */);
    return out;
}

/// Compute HMAC-SHA-256 of data with given key.
/// Used for CEX API request signing.
inline sha256_hash hmac_sha256(const void* key, std::size_t key_len,
                                const void* data, std::size_t data_len) {
    sha256_hash out{};
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    mbedtls_md_hmac(md,
                    static_cast<const unsigned char*>(key), key_len,
                    static_cast<const unsigned char*>(data), data_len,
                    out.data());
    return out;
}

} // namespace thetis::crypto
