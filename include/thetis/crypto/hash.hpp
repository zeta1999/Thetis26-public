#pragma once

/// @file hash.hpp
/// @brief Hashing: Blake2b (fast, via Monocypher) + SHA-3 (PQC-safe, via FIPS 202).

#include <cstddef>
#include <cstdint>
#include <cstring>

extern "C" {
#include "monocypher.h"
#include "fips202.h"
}

namespace thetis::crypto {

// ── Blake2b (Monocypher v4) ─────────────────────────────────────────────────

inline constexpr std::size_t kBlake2bSize = 64;  // max output
inline constexpr std::size_t kMacSize     = 16;  // truncated MAC for per-packet auth

/// Blake2b hash (variable output length, up to 64 bytes).
inline void blake2b_hash(uint8_t* hash, std::size_t hash_len,
                         const uint8_t* msg, std::size_t msg_len) {
    crypto_blake2b(hash, hash_len, msg, msg_len);
}

/// Blake2b keyed MAC (variable output length).
inline void blake2b_mac(uint8_t* mac, std::size_t mac_len,
                        const uint8_t* key, std::size_t key_len,
                        const uint8_t* msg, std::size_t msg_len) {
    crypto_blake2b_keyed(mac, mac_len, key, key_len, msg, msg_len);
}

/// 16-byte (128-bit) keyed MAC for per-packet authentication.
inline void packet_mac(uint8_t mac[kMacSize],
                       const uint8_t* key, std::size_t key_len,
                       const uint8_t* msg, std::size_t msg_len) {
    blake2b_mac(mac, kMacSize, key, key_len, msg, msg_len);
}

/// Verify a 16-byte packet MAC. Returns true if valid.
inline bool verify_packet_mac(const uint8_t mac[kMacSize],
                              const uint8_t* key, std::size_t key_len,
                              const uint8_t* msg, std::size_t msg_len) {
    uint8_t computed[kMacSize];
    packet_mac(computed, key, key_len, msg, msg_len);
    return crypto_verify16(computed, mac) == 0;
}

// ── SHA-3 (FIPS 202 via PQClean) ────────────────────────────────────────────
// Wrapped to avoid name clashes with PQClean C functions.

inline constexpr std::size_t kSha3_256Size = 32;
inline constexpr std::size_t kSha3_512Size = 64;

/// SHA-3-256 hash.
inline void hash_sha3_256(uint8_t hash[kSha3_256Size],
                          const uint8_t* msg, std::size_t msg_len) {
    // Use PQClean's direct sha3_256 function (C linkage)
    ::sha3_256(hash, msg, msg_len);
}

/// SHA-3-512 hash.
inline void hash_sha3_512(uint8_t hash[kSha3_512Size],
                          const uint8_t* msg, std::size_t msg_len) {
    ::sha3_512(hash, msg, msg_len);
}

} // namespace thetis::crypto
