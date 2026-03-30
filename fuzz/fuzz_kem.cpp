/// @file fuzz_kem.cpp
/// @brief AFL++/libFuzzer harness for ML-KEM-768 encaps/decaps.
///
/// Fuzzes:
///   - kem_encapsulate with valid public key
///   - kem_decapsulate with arbitrary (possibly corrupt) ciphertexts
///   - Round-trip: encaps then decaps must produce same shared secret
///
/// Build: see fuzz_aead.cpp (link pqclean_mlkem768 + pqclean_common).

#include "thetis/crypto/kem.hpp"

#include <cstdint>
#include <cstring>

using namespace thetis::crypto;

// Static keypair (generated once)
static uint8_t g_pk[kKemPublicKeySize];
static uint8_t g_sk[kKemSecretKeySize];
static bool g_init = false;

static void ensure_keypair() {
    if (!g_init) {
        kem_keypair(g_pk, g_sk);
        g_init = true;
    }
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    ensure_keypair();

    // 1. Normal encapsulate/decapsulate round-trip
    {
        uint8_t ct[kKemCiphertextSize]{};
        uint8_t ss_enc[kKemSharedSecretSize]{};
        uint8_t ss_dec[kKemSharedSecretSize]{};

        int rc = kem_encapsulate(ct, ss_enc, g_pk);
        if (rc != 0) return 0;

        rc = kem_decapsulate(ss_dec, ct, g_sk);
        if (rc != 0) __builtin_trap();

        if (std::memcmp(ss_enc, ss_dec, kKemSharedSecretSize) != 0)
            __builtin_trap();
    }

    // 2. Fuzz decapsulate with arbitrary ciphertext from fuzz input
    if (size >= kKemCiphertextSize) {
        uint8_t ss[kKemSharedSecretSize]{};
        // This should not crash — decaps with garbage CT produces a
        // pseudorandom shared secret (implicit rejection in ML-KEM)
        kem_decapsulate(ss, data, g_sk);
    }

    // 3. Fuzz encapsulate with fuzz input as public key (if large enough)
    if (size >= kKemPublicKeySize) {
        uint8_t ct[kKemCiphertextSize]{};
        uint8_t ss[kKemSharedSecretSize]{};
        // Should not crash even with malformed public key
        kem_encapsulate(ct, ss, data);
    }

    return 0;
}
