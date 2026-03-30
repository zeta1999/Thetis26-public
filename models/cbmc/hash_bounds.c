// UNWIND: 130
//
// CBMC model: Verify Blake2b and SHA-3 hash wrapper buffer bounds.
//
// Checks (via --bounds-check --pointer-check):
//   - blake2b_hash output stays within declared hash buffer
//   - blake2b_mac output stays within declared mac buffer
//   - packet_mac / verify_packet_mac use fixed 16-byte output
//   - SHA-3 output stays within 32/64 byte buffers
//   - No underflow when message length is 0
//
// Run:
//   cbmc --bounds-check --pointer-check --signed-overflow-check \
//        --unwind 130 hash_bounds.c

#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

extern size_t nondet_size_t(void);

// Monocypher stubs
void crypto_blake2b(uint8_t *hash, size_t hash_size,
                    const uint8_t *msg, size_t msg_size) {
    for (size_t i = 0; i < hash_size; i++) hash[i] = 0xBB;
}

void crypto_blake2b_keyed(uint8_t *hash, size_t hash_size,
                          const uint8_t *key, size_t key_size,
                          const uint8_t *msg, size_t msg_size) {
    for (size_t i = 0; i < hash_size; i++) hash[i] = 0xCC;
}

int crypto_verify16(const uint8_t a[16], const uint8_t b[16]) {
    int diff = 0;
    for (int i = 0; i < 16; i++) diff |= a[i] ^ b[i];
    return diff == 0 ? 0 : -1;
}

// PQClean SHA-3 stubs
void sha3_256(uint8_t *hash, const uint8_t *msg, size_t msg_len) {
    for (int i = 0; i < 32; i++) hash[i] = 0xDD;
}

void sha3_512(uint8_t *hash, const uint8_t *msg, size_t msg_len) {
    for (int i = 0; i < 64; i++) hash[i] = 0xEE;
}

#define BLAKE2B_SIZE 64
#define MAC_SIZE     16
#define SHA3_256_SIZE 32
#define SHA3_512_SIZE 64

// Mirrors of thetis::crypto wrappers
static void blake2b_hash(uint8_t *hash, size_t hash_len,
                         const uint8_t *msg, size_t msg_len) {
    crypto_blake2b(hash, hash_len, msg, msg_len);
}

static void blake2b_mac(uint8_t *mac, size_t mac_len,
                        const uint8_t *key, size_t key_len,
                        const uint8_t *msg, size_t msg_len) {
    crypto_blake2b_keyed(mac, mac_len, key, key_len, msg, msg_len);
}

static void packet_mac(uint8_t mac[MAC_SIZE],
                       const uint8_t *key, size_t key_len,
                       const uint8_t *msg, size_t msg_len) {
    blake2b_mac(mac, MAC_SIZE, key, key_len, msg, msg_len);
}

static int verify_packet_mac(const uint8_t mac[MAC_SIZE],
                             const uint8_t *key, size_t key_len,
                             const uint8_t *msg, size_t msg_len) {
    uint8_t computed[MAC_SIZE];
    packet_mac(computed, key, key_len, msg, msg_len);
    return crypto_verify16(computed, mac) == 0 ? 0 : -1;
}

int main(void) {
    // --- Test 1: Blake2b with symbolic hash length ---
    size_t hash_len = nondet_size_t();
    __CPROVER_assume(hash_len >= 1 && hash_len <= BLAKE2B_SIZE);

    uint8_t hash_out[BLAKE2B_SIZE];
    uint8_t msg[128];
    size_t msg_len = nondet_size_t();
    __CPROVER_assume(msg_len <= 128);

    blake2b_hash(hash_out, hash_len, msg, msg_len);

    // --- Test 2: Blake2b keyed MAC ---
    uint8_t mac_out[MAC_SIZE];
    uint8_t key[32];
    size_t key_len = nondet_size_t();
    __CPROVER_assume(key_len <= 32);

    blake2b_mac(mac_out, MAC_SIZE, key, key_len, msg, msg_len);

    // --- Test 3: Packet MAC (fixed 16-byte output) ---
    uint8_t pkt_mac[MAC_SIZE];
    packet_mac(pkt_mac, key, key_len, msg, msg_len);

    // --- Test 4: Verify MAC round-trip ---
    int valid = verify_packet_mac(pkt_mac, key, key_len, msg, msg_len);
    assert(valid == 0);  // Should match what we just computed

    // --- Test 5: SHA-3-256 ---
    uint8_t sha3_256_out[SHA3_256_SIZE];
    sha3_256(sha3_256_out, msg, msg_len);

    // --- Test 6: SHA-3-512 ---
    uint8_t sha3_512_out[SHA3_512_SIZE];
    sha3_512(sha3_512_out, msg, msg_len);

    // --- Test 7: Zero-length message ---
    blake2b_hash(hash_out, 32, msg, 0);
    packet_mac(pkt_mac, key, 32, msg, 0);
    sha3_256(sha3_256_out, msg, 0);

    return 0;
}
