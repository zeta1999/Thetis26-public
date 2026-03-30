#pragma once

/// @file message_auth.hpp
/// @brief Per-packet authentication (Blake2b MAC) and optional AEAD encryption.
///
/// MAC layer (always active):
///   [header (16)] [payload (N)] [mac (16)]
///
/// AEAD layer (for camera/audio payloads):
///   [header (16)] [nonce (24)] [encrypted payload (N)] [aead mac (16)] [packet mac (16)]
///   Total overhead: 40 bytes AEAD + 16 bytes packet MAC = 56 bytes
///
/// Build with -DTHETIS_DEMO_KEY="your-secret-key-string" to set a custom key.
/// Default: insecure development key.

#include "protocol.hpp"
#include "thetis/crypto/hash.hpp"
#include "thetis/crypto/aead.hpp"

#include <cstddef>
#include <cstdint>

namespace demo {

inline constexpr std::size_t kMacBytes    = thetis::crypto::kMacSize;  // 16
inline constexpr std::size_t kDemoKeySize = 32;

/// Derive demo key from compiled-in string (or default).
/// Blake2b hashes the key string to produce uniform 32-byte key material.
inline const uint8_t* demo_key() {
    static bool     init = false;
    static uint8_t  key[kDemoKeySize]{};
    if (!init) {
#ifdef THETIS_DEMO_KEY
        // Hash the user-provided key string to get uniform key material
        static const char raw[] = THETIS_DEMO_KEY;
        thetis::crypto::blake2b_hash(key, kDemoKeySize,
            reinterpret_cast<const uint8_t*>(raw), sizeof(raw) - 1);
#else
        // Default insecure development key
        static const uint8_t default_key[kDemoKeySize] = {
            0xDE, 0xAD, 0xBE, 0xEF, 0xCA, 0xFE, 0xBA, 0xBE,
            0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
            0xFE, 0xDC, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x10,
            0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x11
        };
        __builtin_memcpy(key, default_key, kDemoKeySize);
#endif
        init = true;
    }
    return key;
}

/// Append a 16-byte MAC to a serialized message.
/// buf must have room for msg_len + kMacBytes bytes.
/// Returns total length including MAC.
inline std::size_t append_mac(uint8_t* buf, std::size_t msg_len) {
    thetis::crypto::packet_mac(buf + msg_len, demo_key(), kDemoKeySize,
                               buf, msg_len);
    return msg_len + kMacBytes;
}

/// Verify and strip MAC from a received message.
/// Returns payload length (without MAC), or 0 if verification fails.
inline std::size_t verify_mac(const uint8_t* buf, std::size_t total_len) {
    if (total_len < kMacBytes) return 0;
    std::size_t msg_len = total_len - kMacBytes;
    if (thetis::crypto::verify_packet_mac(buf + msg_len, demo_key(), kDemoKeySize,
                                          buf, msg_len)) {
        return msg_len;
    }
    return 0;
}

// ── AEAD encryption for media payloads ───────────────────────────────────────

/// Encrypt the payload portion of a serialized message using XChaCha20-Poly1305.
/// The header (first 16 bytes) is kept in plaintext as associated data,
/// so the receiver can route/dispatch before decrypting.
///
/// buf layout on entry:  [header (16)] [plaintext payload (N)]
/// buf layout on exit:   [header (16)] [nonce (24)] [ciphertext (N)] [aead_mac (16)]
/// Returns new total length, or 0 on error.
/// buf must have room for extra kAeadOverhead (40) bytes.
inline std::size_t encrypt_payload(uint8_t* buf, std::size_t msg_len) {
    if (msg_len <= kHeaderSize) return msg_len;  // nothing to encrypt

    const uint8_t* payload = buf + kHeaderSize;
    std::size_t payload_len = msg_len - kHeaderSize;

    // Generate nonce: counter + key-derived bytes.
    // XChaCha20's 192-bit nonce space makes counter+node-bytes collision-free.
    uint8_t nonce[thetis::crypto::kAeadNonceSize]{};
    static uint64_t nonce_ctr = 0;
    uint64_t ctr = ++nonce_ctr;
    std::memcpy(nonce, &ctr, sizeof(ctr));
    for (int i = 0; i < 8; ++i)
        nonce[8 + i] = demo_key()[i];

    // Encrypt payload into temp buffer, header as associated data
    uint8_t tmp[kMaxDatagram + thetis::crypto::kAeadOverhead];
    auto ct_len = thetis::crypto::aead_encrypt(
        tmp, payload, payload_len,
        buf, kHeaderSize,       // associated data = header
        demo_key(), nonce);

    if (kHeaderSize + ct_len > sizeof(tmp))
        return 0;  // too large
    std::memcpy(buf + kHeaderSize, tmp, ct_len);
    return kHeaderSize + ct_len;
}

/// Decrypt the payload portion of a received message.
/// buf layout on entry:  [header (16)] [nonce (24)] [ciphertext (N)] [aead_mac (16)]
/// buf layout on exit:   [header (16)] [plaintext payload (N)]
/// Returns new total length (header + plaintext), or 0 if decryption fails.
inline std::size_t decrypt_payload(uint8_t* buf, std::size_t msg_len) {
    if (msg_len <= kHeaderSize + thetis::crypto::kAeadOverhead)
        return 0;  // too short

    const uint8_t* ct_with_nonce = buf + kHeaderSize;
    std::size_t ct_total = msg_len - kHeaderSize;

    uint8_t tmp[kMaxDatagram];
    bool ok = thetis::crypto::aead_decrypt(
        tmp, ct_with_nonce, ct_total,
        buf, kHeaderSize,       // associated data = header
        demo_key());
    if (!ok) return 0;

    std::size_t pt_len = ct_total - thetis::crypto::kAeadOverhead;
    std::memcpy(buf + kHeaderSize, tmp, pt_len);
    return kHeaderSize + pt_len;
}

} // namespace demo
