/// @file test_timecop.cpp
/// @brief TIMECOP constant-time verification using Valgrind memcheck.
///
/// Uses Valgrind's VALGRIND_MAKE_MEM_UNDEFINED to mark secret data as
/// "uninitialized". If any crypto operation branches on or indexes by
/// secret data, Valgrind reports "Conditional jump or move depends on
/// uninitialised value(s)" — indicating a timing side-channel.
///
/// Run with:
///   valgrind --tool=memcheck --track-origins=yes build/tests/test_timecop
///
/// A clean run (0 errors) means all tested operations are constant-time
/// at the source level (no secret-dependent branches or memory accesses).
///
/// Reference: "TIMECOP" (Schwabe & Bleichenbacher, 2016) — the idea of
/// repurposing Valgrind's taint tracking for constant-time verification.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "thetis/crypto/aead.hpp"
#include "thetis/crypto/hash.hpp"
#include "thetis/crypto/secure_memory.hpp"

#include <cstdint>
#include <cstring>

using namespace thetis::crypto;

// --- TIMECOP annotation macros ---
// When running under Valgrind, TIMECOP_POISON marks memory as "undefined"
// (tainted). Any branch or indexed access depending on tainted data will
// trigger a Valgrind error. Without Valgrind, these are no-ops.

#ifdef THETIS_TIMECOP
#include <valgrind/memcheck.h>
#define TIMECOP_POISON(ptr, len)   VALGRIND_MAKE_MEM_UNDEFINED(ptr, len)
#define TIMECOP_UNPOISON(ptr, len) VALGRIND_MAKE_MEM_DEFINED(ptr, len)
#else
#define TIMECOP_POISON(ptr, len)   ((void)0)
#define TIMECOP_UNPOISON(ptr, len) ((void)0)
#endif

// --- Test cases ---
// Each test marks the SECRET input as undefined, performs the crypto
// operation, then un-poisons the output so doctest CHECKs work.

TEST_CASE("TIMECOP: AEAD encrypt (key is secret)") {
    uint8_t key[kAeadKeySize]{};
    uint8_t nonce[kAeadNonceSize]{};
    uint8_t pt[64]{};
    uint8_t ct[64 + kAeadOverhead]{};

    // Fill with known data first
    std::memset(key, 0x42, kAeadKeySize);
    std::memset(pt, 0xAA, 64);

    // Mark key as secret (tainted)
    TIMECOP_POISON(key, kAeadKeySize);

    size_t out_len = aead_encrypt(ct, pt, 64, nullptr, 0, key, nonce);

    // Un-poison output for assertions
    TIMECOP_UNPOISON(ct, sizeof(ct));
    TIMECOP_UNPOISON(&out_len, sizeof(out_len));

    CHECK(out_len == 64 + kAeadOverhead);
}

TEST_CASE("TIMECOP: AEAD decrypt (key is secret)") {
    uint8_t key[kAeadKeySize]{};
    uint8_t nonce[kAeadNonceSize]{};
    uint8_t pt[64]{};
    uint8_t ct[64 + kAeadOverhead]{};
    uint8_t dec[64]{};

    std::memset(key, 0x42, kAeadKeySize);
    std::memset(pt, 0xAA, 64);

    // Encrypt first (un-tainted, to get valid ciphertext)
    aead_encrypt(ct, pt, 64, nullptr, 0, key, nonce);

    // Now mark key as secret and decrypt
    TIMECOP_POISON(key, kAeadKeySize);

    bool ok = aead_decrypt(dec, ct, sizeof(ct), nullptr, 0, key);

    TIMECOP_UNPOISON(&ok, sizeof(ok));
    TIMECOP_UNPOISON(dec, sizeof(dec));

    CHECK(ok);
    CHECK(std::memcmp(dec, pt, 64) == 0);
}

TEST_CASE("TIMECOP: Blake2b MAC (key is secret)") {
    uint8_t key[32]{};
    uint8_t msg[64]{};
    uint8_t mac[kMacSize]{};

    std::memset(key, 0x42, 32);
    std::memset(msg, 0xBB, 64);

    // Mark key as secret
    TIMECOP_POISON(key, 32);

    blake2b_mac(mac, kMacSize, key, 32, msg, 64);

    TIMECOP_UNPOISON(mac, kMacSize);
    // Just check it produced output (non-zero)
    uint8_t zero[kMacSize]{};
    CHECK(std::memcmp(mac, zero, kMacSize) != 0);
}

TEST_CASE("TIMECOP: verify_packet_mac (MAC comparison is secret)") {
    uint8_t key[32]{};
    uint8_t msg[64]{};
    uint8_t mac[kMacSize]{};

    std::memset(key, 0x42, 32);
    std::memset(msg, 0xBB, 64);

    // Compute MAC first (un-tainted)
    packet_mac(mac, key, 32, msg, 64);

    // Mark MAC as secret (simulates attacker-controlled input)
    TIMECOP_POISON(mac, kMacSize);

    bool ok = verify_packet_mac(mac, key, 32, msg, 64);

    TIMECOP_UNPOISON(&ok, sizeof(ok));
    CHECK(ok);
}

TEST_CASE("TIMECOP: crypto_verify16 (both inputs secret)") {
    uint8_t a[16]{};
    uint8_t b[16]{};

    std::memset(a, 0x42, 16);
    std::memcpy(b, a, 16);

    // Mark both sides as secret
    TIMECOP_POISON(a, 16);
    TIMECOP_POISON(b, 16);

    volatile int r = crypto_verify16(a, b);

    int result = r;
    TIMECOP_UNPOISON(&result, sizeof(result));
    CHECK(result == 0);
}

TEST_CASE("TIMECOP: SHA-3-256 (input is secret)") {
    uint8_t msg[64]{};
    uint8_t hash[kSha3_256Size]{};

    std::memset(msg, 0xCC, 64);

    // Mark input as secret
    TIMECOP_POISON(msg, 64);

    hash_sha3_256(hash, msg, 64);

    TIMECOP_UNPOISON(hash, kSha3_256Size);
    uint8_t zero[kSha3_256Size]{};
    CHECK(std::memcmp(hash, zero, kSha3_256Size) != 0);
}
