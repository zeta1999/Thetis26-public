#pragma once

/// @file kdf.hpp
/// @brief Key derivation: Argon2 (memory-hard) + iterated-hash VDF-style stretching.
///
/// Two modes:
///   1. Argon2i (Monocypher): standard memory-hard password hashing.
///      Good for local key derivation. Parameterized by memory and iterations.
///
///   2. VDF-style sequential hash chain: SHA-3-256 iterated N times.
///      Cannot be parallelized — forces wall-clock time even on fast hardware.
///      Use when you want to make brute-force iteration provably slow.
///      Not a true VDF (no proof of computation), but achieves the
///      "cannot iterate too easily" goal from the spec.
///
/// Usage:
///   - For password → key: use argon2_derive() with high memory (64 MB+)
///   - For slow key stretching: use vdf_derive() with high iteration count
///   - For both: chain argon2_derive() → vdf_derive()

#include <cstddef>
#include <cstdint>
#include <cstring>

extern "C" {
#include "monocypher.h"
#include "fips202.h"
}

namespace thetis::crypto {

inline constexpr std::size_t kDerivedKeySize = 32;

/// Argon2i key derivation (memory-hard).
/// work_area must be nb_blocks * 1024 bytes.
/// Recommended: nb_blocks=65536 (64 MB), nb_iterations=3.
inline void argon2_derive(uint8_t key[kDerivedKeySize],
                          const uint8_t* password, std::size_t password_len,
                          const uint8_t salt[16],
                          void* work_area, uint32_t nb_blocks,
                          uint32_t nb_iterations) {
    crypto_argon2_config cfg{};
    cfg.algorithm = CRYPTO_ARGON2_I;
    cfg.nb_blocks = nb_blocks;
    cfg.nb_passes = nb_iterations;
    cfg.nb_lanes  = 1;  // single-threaded for portability

    crypto_argon2_inputs inputs{};
    inputs.pass      = password;
    inputs.pass_size = static_cast<uint32_t>(password_len);
    inputs.salt      = salt;
    inputs.salt_size = 16;

    crypto_argon2_extras extras{};

    crypto_argon2(key, kDerivedKeySize, work_area, cfg, inputs, extras);
}

/// VDF-style sequential hash stretching.
/// Iterates SHA-3-256 for `iterations` rounds:
///   h₀ = SHA3-256(password || salt)
///   hₙ = SHA3-256(hₙ₋₁)
///
/// Cannot be parallelized — each step depends on the previous.
/// At ~1μs per SHA3-256, 1M iterations ≈ 1 second on modern hardware.
/// An attacker with 1000 GPUs still needs 1 second (sequential dependency).
///
/// This is NOT a true VDF (no verifiable proof). It's a deliberately
/// slow sequential computation to prevent brute-force iteration.
inline void vdf_derive(uint8_t key[kDerivedKeySize],
                       const uint8_t* password, std::size_t password_len,
                       const uint8_t salt[16],
                       uint32_t iterations) {
    // h₀ = SHA3-256(password || salt)
    uint8_t hash[32]{};
    sha3_256incctx ctx;
    sha3_256_inc_init(&ctx);
    sha3_256_inc_absorb(&ctx, password, password_len);
    sha3_256_inc_absorb(&ctx, salt, 16);
    sha3_256_inc_finalize(hash, &ctx);

    // hₙ = SHA3-256(hₙ₋₁) for n = 1..iterations
    for (uint32_t i = 1; i < iterations; ++i) {
        ::sha3_256(hash, hash, 32);
    }

    std::memcpy(key, hash, kDerivedKeySize);
    crypto_wipe(hash, sizeof(hash));
}

/// Combined Argon2 + VDF: memory-hard AND time-hard.
/// First Argon2 (memory-hard), then VDF (sequential time-hard).
inline void argon2_vdf_derive(uint8_t key[kDerivedKeySize],
                              const uint8_t* password, std::size_t password_len,
                              const uint8_t salt[16],
                              void* work_area, uint32_t nb_blocks,
                              uint32_t argon2_iterations,
                              uint32_t vdf_iterations) {
    // Phase 1: Argon2
    argon2_derive(key, password, password_len, salt,
                  work_area, nb_blocks, argon2_iterations);

    // Phase 2: VDF on the Argon2 output
    vdf_derive(key, key, kDerivedKeySize, salt, vdf_iterations);
}

} // namespace thetis::crypto
