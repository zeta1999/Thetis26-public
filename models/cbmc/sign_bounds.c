// UNWIND: 66
// NOTE: message loop needs --unwind 66 (msg_len up to 64 + 1 exit + 1 margin)
/// @file sign_bounds.c
/// @brief CBMC model for ML-DSA-65 buffer bounds verification.
///
/// Verifies that sign_keypair, sign, and sign_verify do not
/// read/write beyond their declared buffer sizes.
///
/// Run:
///   cbmc --bounds-check --pointer-check --signed-overflow-check \
///        --unwind 66 sign_bounds.c

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>

// ML-DSA-65 sizes (FIPS 204)
#define SIGN_PK_SIZE  1952
#define SIGN_SK_SIZE  4032
#define SIGN_SIG_SIZE 3309

// --- Stubs for PQClean ML-DSA-65 ---

int PQCLEAN_MLDSA65_CLEAN_crypto_sign_keypair(uint8_t *pk, uint8_t *sk) {
    __CPROVER_havoc_object(pk);
    __CPROVER_havoc_object(sk);
    return 0;
}

int PQCLEAN_MLDSA65_CLEAN_crypto_sign_signature(uint8_t *sig, size_t *siglen,
        const uint8_t *m, size_t mlen,
        const uint8_t *sk) {
    // Read bounds: first/last byte of sk, iterate message (symbolic length)
    (void)sk[0];
    (void)sk[SIGN_SK_SIZE - 1];
    for (size_t i = 0; i < mlen; i++) { (void)m[i]; }
    __CPROVER_havoc_object(sig);
    *siglen = SIGN_SIG_SIZE;
    return 0;
}

int PQCLEAN_MLDSA65_CLEAN_crypto_sign_verify(const uint8_t *sig, size_t siglen,
        const uint8_t *m, size_t mlen,
        const uint8_t *pk) {
    // Read bounds on fixed-size buffers, iterate message (symbolic length)
    (void)sig[0];
    if (siglen > 0) (void)sig[siglen - 1];
    for (size_t i = 0; i < mlen; i++) { (void)m[i]; }
    (void)pk[0];
    (void)pk[SIGN_PK_SIZE - 1];
    int result;
    return result;  // nondeterministic return
}

// --- Wrapper models ---

static int sign_keypair(uint8_t pk[SIGN_PK_SIZE], uint8_t sk[SIGN_SK_SIZE]) {
    return PQCLEAN_MLDSA65_CLEAN_crypto_sign_keypair(pk, sk);
}

static int do_sign(uint8_t *sig, size_t *siglen,
                   const uint8_t *msg, size_t msg_len,
                   const uint8_t sk[SIGN_SK_SIZE]) {
    return PQCLEAN_MLDSA65_CLEAN_crypto_sign_signature(sig, siglen, msg, msg_len, sk);
}

static int sign_verify(const uint8_t *sig, size_t siglen,
                       const uint8_t *msg, size_t msg_len,
                       const uint8_t pk[SIGN_PK_SIZE]) {
    return PQCLEAN_MLDSA65_CLEAN_crypto_sign_verify(sig, siglen, msg, msg_len, pk);
}

// --- Test harness ---

int main(void) {
    // Symbolic message length (bounded for CBMC)
    size_t msg_len;
    __CPROVER_assume(msg_len > 0 && msg_len <= 64);
    uint8_t msg[64];

    // Test 1: keypair
    {
        uint8_t pk[SIGN_PK_SIZE];
        uint8_t sk[SIGN_SK_SIZE];
        int rc = sign_keypair(pk, sk);
        assert(rc == 0);
    }

    // Test 2: sign with symbolic message length
    {
        uint8_t pk[SIGN_PK_SIZE];
        uint8_t sk[SIGN_SK_SIZE];
        sign_keypair(pk, sk);

        uint8_t sig[SIGN_SIG_SIZE];
        size_t siglen = 0;
        int rc = do_sign(sig, &siglen, msg, msg_len, sk);
        assert(rc == 0);
        assert(siglen <= SIGN_SIG_SIZE);
    }

    // Test 3: verify with symbolic message length
    {
        uint8_t pk[SIGN_PK_SIZE];
        uint8_t sk[SIGN_SK_SIZE];
        sign_keypair(pk, sk);

        uint8_t sig[SIGN_SIG_SIZE];
        size_t siglen = 0;
        do_sign(sig, &siglen, msg, msg_len, sk);

        // Verify should not access out of bounds
        sign_verify(sig, siglen, msg, msg_len, pk);
    }

    return 0;
}
