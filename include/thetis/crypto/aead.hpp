#pragma once

/// @file aead.hpp
/// @brief XChaCha20-Poly1305 AEAD encryption (via Monocypher).
///
/// Symmetric authenticated encryption with associated data.
/// 24-byte nonce, 16-byte MAC, 32-byte key.
/// Use for encrypting media (camera, audio) in the demo protocol.

#include <cstddef>
#include <cstdint>
#include <cstring>

extern "C" {
#include "monocypher.h"
}

namespace thetis::crypto {

inline constexpr std::size_t kAeadKeySize   = 32;
inline constexpr std::size_t kAeadNonceSize = 24;
inline constexpr std::size_t kAeadMacSize   = 16;
inline constexpr std::size_t kAeadOverhead  = kAeadNonceSize + kAeadMacSize; // 40 bytes

/// Encrypt plaintext in-place (or to separate buffer).
/// out must have room for plaintext_len + kAeadOverhead bytes.
/// Layout: [nonce (24)] [ciphertext (plaintext_len)] [mac (16)]
/// Returns total output length.
inline std::size_t aead_encrypt(uint8_t* out,
                                 const uint8_t* plaintext, std::size_t plaintext_len,
                                 const uint8_t* ad, std::size_t ad_len,
                                 const uint8_t key[kAeadKeySize],
                                 const uint8_t nonce[kAeadNonceSize]) {
    // Write nonce
    std::memcpy(out, nonce, kAeadNonceSize);
    uint8_t* ct  = out + kAeadNonceSize;
    uint8_t* mac = ct + plaintext_len;

    crypto_aead_lock(ct, mac, key, nonce, ad, ad_len, plaintext, plaintext_len);
    return kAeadNonceSize + plaintext_len + kAeadMacSize;
}

/// Decrypt ciphertext.
/// in layout: [nonce (24)] [ciphertext (ct_len)] [mac (16)]
/// Returns true on success, false if authentication fails.
inline bool aead_decrypt(uint8_t* plaintext_out,
                          const uint8_t* in, std::size_t in_len,
                          const uint8_t* ad, std::size_t ad_len,
                          const uint8_t key[kAeadKeySize]) {
    if (in_len < kAeadOverhead) return false;

    const uint8_t* nonce = in;
    std::size_t ct_len   = in_len - kAeadOverhead;
    const uint8_t* ct    = in + kAeadNonceSize;
    const uint8_t* mac   = ct + ct_len;

    return crypto_aead_unlock(plaintext_out, mac, key, nonce,
                              ad, ad_len, ct, ct_len) == 0;
}

} // namespace thetis::crypto
