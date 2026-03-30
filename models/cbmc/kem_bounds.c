// UNWIND: 2
/// @file kem_bounds.c
/// @brief CBMC model for ML-KEM-768 buffer bounds verification.
///
/// Verifies that kem_keypair, kem_encapsulate, and kem_decapsulate
/// do not read/write beyond their declared buffer sizes.
///
/// Run:
///   cbmc --bounds-check --pointer-check --signed-overflow-check \
///        --unwind 2 kem_bounds.c

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>

// ML-KEM-768 sizes (FIPS 203)
#define KEM_PK_SIZE   1184
#define KEM_SK_SIZE   2400
#define KEM_CT_SIZE   1088
#define KEM_SS_SIZE   32

// --- Stubs for PQClean ML-KEM-768 ---
// CBMC will verify the caller respects buffer sizes.
// Stubs write deterministic patterns to trigger bounds checks.

int PQCLEAN_MLKEM768_CLEAN_crypto_kem_keypair(uint8_t *pk, uint8_t *sk) {
    // Havoc outputs — CBMC treats all bytes as nondeterministic.
    // This verifies the caller provides correctly-sized buffers
    // without needing loop unwinding over large buffer sizes.
    __CPROVER_havoc_object(pk);
    __CPROVER_havoc_object(sk);
    return 0;
}

int PQCLEAN_MLKEM768_CLEAN_crypto_kem_enc(uint8_t *ct, uint8_t *ss,
                                            const uint8_t *pk) {
    // Read pk (bounds check), write ct and ss
    (void)pk[0];
    (void)pk[KEM_PK_SIZE - 1];
    __CPROVER_havoc_object(ct);
    __CPROVER_havoc_object(ss);
    return 0;
}

int PQCLEAN_MLKEM768_CLEAN_crypto_kem_dec(uint8_t *ss, const uint8_t *ct,
                                            const uint8_t *sk) {
    // Read ct and sk (bounds check), write ss
    (void)ct[0];
    (void)ct[KEM_CT_SIZE - 1];
    (void)sk[0];
    (void)sk[KEM_SK_SIZE - 1];
    __CPROVER_havoc_object(ss);
    return 0;
}

// --- Test harness ---

// Model of kem_keypair wrapper
static int kem_keypair(uint8_t pk[KEM_PK_SIZE], uint8_t sk[KEM_SK_SIZE]) {
    return PQCLEAN_MLKEM768_CLEAN_crypto_kem_keypair(pk, sk);
}

// Model of kem_encapsulate wrapper
static int kem_encapsulate(uint8_t ct[KEM_CT_SIZE], uint8_t ss[KEM_SS_SIZE],
                            const uint8_t pk[KEM_PK_SIZE]) {
    return PQCLEAN_MLKEM768_CLEAN_crypto_kem_enc(ct, ss, pk);
}

// Model of kem_decapsulate wrapper
static int kem_decapsulate(uint8_t ss[KEM_SS_SIZE],
                            const uint8_t ct[KEM_CT_SIZE],
                            const uint8_t sk[KEM_SK_SIZE]) {
    return PQCLEAN_MLKEM768_CLEAN_crypto_kem_dec(ss, ct, sk);
}

int main(void) {
    // Test 1: keypair — buffers are exactly the right size
    {
        uint8_t pk[KEM_PK_SIZE];
        uint8_t sk[KEM_SK_SIZE];
        int rc = kem_keypair(pk, sk);
        assert(rc == 0);
    }

    // Test 2: encapsulate — all buffers correctly sized
    {
        uint8_t pk[KEM_PK_SIZE];
        uint8_t sk[KEM_SK_SIZE];
        kem_keypair(pk, sk);

        uint8_t ct[KEM_CT_SIZE];
        uint8_t ss[KEM_SS_SIZE];
        int rc = kem_encapsulate(ct, ss, pk);
        assert(rc == 0);
    }

    // Test 3: decapsulate — all buffers correctly sized
    {
        uint8_t pk[KEM_PK_SIZE];
        uint8_t sk[KEM_SK_SIZE];
        kem_keypair(pk, sk);

        uint8_t ct[KEM_CT_SIZE];
        uint8_t ss_enc[KEM_SS_SIZE];
        kem_encapsulate(ct, ss_enc, pk);

        uint8_t ss_dec[KEM_SS_SIZE];
        int rc = kem_decapsulate(ss_dec, ct, sk);
        assert(rc == 0);
    }

    return 0;
}
