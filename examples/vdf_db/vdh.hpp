#pragma once

/// @file vdh.hpp
/// @brief Verifiable Delay Hash — sequential SHA-3-256 chain.
///
/// Each tick: hash = SHA3-256(prev_hash || tick_index_le).
/// The chain is inherently sequential — no parallel shortcut exists.
/// This provides a verifiable proof that real time has elapsed.

#include "types.hpp"
#include "thetis/crypto/hash.hpp"

#include <cstring>

namespace vdfdb {

/// Compute one VDH tick: SHA3-256(prev_hash || tick_index little-endian).
inline Hash32 vdh_tick(const Hash32& prev_hash, uint64_t tick_index) {
    // Build input: 32 bytes hash + 8 bytes tick index (LE)
    uint8_t input[40];
    std::memcpy(input, prev_hash.data(), 32);
    for (int i = 0; i < 8; ++i)
        input[32 + i] = static_cast<uint8_t>(tick_index >> (i * 8));

    Hash32 result{};
    thetis::crypto::hash_sha3_256(result.data(), input, sizeof(input));
    return result;
}

/// Compute N ticks starting from a given hash.
inline Hash32 vdh_advance(const Hash32& start, uint64_t from_tick, uint64_t count) {
    Hash32 h = start;
    for (uint64_t i = 0; i < count; ++i)
        h = vdh_tick(h, from_tick + i);
    return h;
}

} // namespace vdfdb
