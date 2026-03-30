#pragma once

/// @file kem.hpp
/// @brief ML-KEM-768 (FIPS 203) post-quantum key encapsulation via PQClean.
///
/// Key sizes:
///   Public key:   1184 bytes
///   Secret key:   2400 bytes
///   Ciphertext:   1088 bytes
///   Shared secret: 32 bytes
///
/// Use to establish a shared symmetric key between two nodes
/// (replaces X25519 for PQC safety, or use hybrid X25519 + ML-KEM).

#include <cstddef>
#include <cstdint>

// ML-KEM-768 api.h uses a different prefix path — include from ml-kem-768/
extern "C" {
// Forward declarations to avoid path conflicts with ML-DSA api.h
int PQCLEAN_MLKEM768_CLEAN_crypto_kem_keypair(uint8_t *pk, uint8_t *sk);
int PQCLEAN_MLKEM768_CLEAN_crypto_kem_enc(uint8_t *ct, uint8_t *ss, const uint8_t *pk);
int PQCLEAN_MLKEM768_CLEAN_crypto_kem_dec(uint8_t *ss, const uint8_t *ct, const uint8_t *sk);
}

namespace thetis::crypto {

inline constexpr std::size_t kKemPublicKeySize  = 1184;
inline constexpr std::size_t kKemSecretKeySize  = 2400;
inline constexpr std::size_t kKemCiphertextSize = 1088;
inline constexpr std::size_t kKemSharedSecretSize = 32;

/// Generate an ML-KEM-768 keypair. Returns 0 on success.
inline int kem_keypair(uint8_t pk[kKemPublicKeySize],
                       uint8_t sk[kKemSecretKeySize]) {
    return PQCLEAN_MLKEM768_CLEAN_crypto_kem_keypair(pk, sk);
}

/// Encapsulate: generate shared secret + ciphertext from public key.
/// ct receives kKemCiphertextSize bytes, ss receives kKemSharedSecretSize bytes.
/// Returns 0 on success.
inline int kem_encapsulate(uint8_t ct[kKemCiphertextSize],
                           uint8_t ss[kKemSharedSecretSize],
                           const uint8_t pk[kKemPublicKeySize]) {
    return PQCLEAN_MLKEM768_CLEAN_crypto_kem_enc(ct, ss, pk);
}

/// Decapsulate: recover shared secret from ciphertext + secret key.
/// ss receives kKemSharedSecretSize bytes.
/// Returns 0 on success.
inline int kem_decapsulate(uint8_t ss[kKemSharedSecretSize],
                           const uint8_t ct[kKemCiphertextSize],
                           const uint8_t sk[kKemSecretKeySize]) {
    return PQCLEAN_MLKEM768_CLEAN_crypto_kem_dec(ss, ct, sk);
}

} // namespace thetis::crypto
