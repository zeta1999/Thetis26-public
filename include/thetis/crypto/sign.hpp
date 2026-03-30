#pragma once

/// @file sign.hpp
/// @brief ML-DSA-65 (FIPS 204) post-quantum digital signatures via PQClean.
///
/// Key sizes:
///   Public key:  1952 bytes
///   Secret key:  4032 bytes
///   Signature:   3309 bytes (max)

#include <cstddef>
#include <cstdint>

extern "C" {
int PQCLEAN_MLDSA65_CLEAN_crypto_sign_keypair(uint8_t *pk, uint8_t *sk);
int PQCLEAN_MLDSA65_CLEAN_crypto_sign_signature(uint8_t *sig, size_t *siglen,
        const uint8_t *m, size_t mlen, const uint8_t *sk);
int PQCLEAN_MLDSA65_CLEAN_crypto_sign_verify(const uint8_t *sig, size_t siglen,
        const uint8_t *m, size_t mlen, const uint8_t *pk);
}

namespace thetis::crypto {

inline constexpr std::size_t kSignPublicKeySize = 1952;
inline constexpr std::size_t kSignSecretKeySize = 4032;
inline constexpr std::size_t kSignatureSize     = 3309;

/// Generate an ML-DSA-65 keypair. Returns 0 on success.
inline int sign_keypair(uint8_t pk[kSignPublicKeySize],
                        uint8_t sk[kSignSecretKeySize]) {
    return PQCLEAN_MLDSA65_CLEAN_crypto_sign_keypair(pk, sk);
}

/// Sign a message. Returns 0 on success.
inline int sign(uint8_t* sig, std::size_t* siglen,
                const uint8_t* msg, std::size_t msg_len,
                const uint8_t sk[kSignSecretKeySize]) {
    return PQCLEAN_MLDSA65_CLEAN_crypto_sign_signature(sig, siglen, msg, msg_len, sk);
}

/// Verify a signature. Returns 0 if valid.
inline int sign_verify(const uint8_t* sig, std::size_t siglen,
                       const uint8_t* msg, std::size_t msg_len,
                       const uint8_t pk[kSignPublicKeySize]) {
    return PQCLEAN_MLDSA65_CLEAN_crypto_sign_verify(sig, siglen, msg, msg_len, pk);
}

} // namespace thetis::crypto