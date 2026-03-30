/// @file fuzz_sign.cpp
/// @brief AFL++/libFuzzer harness for ML-DSA-65 sign/verify.
///
/// Fuzzes:
///   - sign() with variable-length messages
///   - sign_verify() with arbitrary (possibly corrupt) signatures
///   - Round-trip: sign then verify must succeed
///
/// Build: see fuzz_aead.cpp (link pqclean_mldsa65 + pqclean_common).

#include "thetis/crypto/sign.hpp"

#include <cstdint>
#include <cstring>

using namespace thetis::crypto;

// Static keypair (generated once, reused across invocations for speed)
static uint8_t g_pk[kSignPublicKeySize];
static uint8_t g_sk[kSignSecretKeySize];
static bool g_init = false;

static void ensure_keypair() {
    if (!g_init) {
        sign_keypair(g_pk, g_sk);
        g_init = true;
    }
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    ensure_keypair();

    if (size < 1) return 0;
    if (size > 8192) size = 8192;  // cap message size

    // 1. Sign the fuzz input as a message
    uint8_t sig[kSignatureSize]{};
    size_t siglen = 0;
    int rc = sign(sig, &siglen, data, size, g_sk);
    if (rc != 0) return 0;  // sign failure (shouldn't happen but don't trap)

    // 2. Verify must succeed with correct key
    rc = sign_verify(sig, siglen, data, size, g_pk);
    if (rc != 0) __builtin_trap();

    // 3. Tampered message must fail verification
    if (size >= 1) {
        uint8_t tampered[8192];
        std::memcpy(tampered, data, size);
        tampered[0] ^= 0x01;
        rc = sign_verify(sig, siglen, tampered, size, g_pk);
        if (rc == 0) __builtin_trap();
    }

    // 4. Fuzz verify with raw data as signature (garbage)
    if (size >= kSignatureSize) {
        sign_verify(data, kSignatureSize, data, size - kSignatureSize, g_pk);
    }

    return 0;
}
