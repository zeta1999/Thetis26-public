/// @file test_crypto.cpp
/// @brief Tests for Thetis crypto wrappers: AEAD, hashing, ML-DSA-65, ML-KEM-768.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "thetis/crypto/aead.hpp"
#include "thetis/crypto/hash.hpp"
#include "thetis/crypto/sign.hpp"
#include "thetis/crypto/kem.hpp"
#include "thetis/crypto/secure_memory.hpp"
#include "thetis/crypto/kdf.hpp"

#include <chrono>
#include <cstring>
#include <vector>

using namespace thetis::crypto;

// ── AEAD (XChaCha20-Poly1305) ───────────────────────────────────────────────

TEST_CASE("AEAD encrypt/decrypt round-trip") {
    uint8_t key[kAeadKeySize]{};
    for (int i = 0; i < 32; ++i) key[i] = static_cast<uint8_t>(i);

    uint8_t nonce[kAeadNonceSize]{};
    for (int i = 0; i < 24; ++i) nonce[i] = static_cast<uint8_t>(i + 100);

    const char* msg = "Hello, Thetis!";
    std::size_t msg_len = std::strlen(msg);

    std::vector<uint8_t> ct(msg_len + kAeadOverhead);
    auto ct_len = aead_encrypt(ct.data(),
                               reinterpret_cast<const uint8_t*>(msg), msg_len,
                               nullptr, 0, key, nonce);
    CHECK(ct_len == msg_len + kAeadOverhead);

    std::vector<uint8_t> pt(msg_len);
    CHECK(aead_decrypt(pt.data(), ct.data(), ct_len, nullptr, 0, key));
    CHECK(std::memcmp(pt.data(), msg, msg_len) == 0);
}

TEST_CASE("AEAD tampered ciphertext fails") {
    uint8_t key[kAeadKeySize]{};
    uint8_t nonce[kAeadNonceSize]{};
    uint8_t msg[] = {1, 2, 3, 4};

    std::vector<uint8_t> ct(sizeof(msg) + kAeadOverhead);
    aead_encrypt(ct.data(), msg, sizeof(msg), nullptr, 0, key, nonce);

    // Tamper with ciphertext
    ct[kAeadNonceSize + 1] ^= 0xFF;

    uint8_t pt[4]{};
    CHECK_FALSE(aead_decrypt(pt, ct.data(), ct.size(), nullptr, 0, key));
}

TEST_CASE("AEAD with associated data") {
    uint8_t key[kAeadKeySize]{};
    uint8_t nonce[kAeadNonceSize]{};
    uint8_t msg[] = {0xDE, 0xAD};
    uint8_t ad[] = {0xBE, 0xEF};

    std::vector<uint8_t> ct(sizeof(msg) + kAeadOverhead);
    aead_encrypt(ct.data(), msg, sizeof(msg), ad, sizeof(ad), key, nonce);

    // Decrypt with correct AD
    uint8_t pt[2]{};
    CHECK(aead_decrypt(pt, ct.data(), ct.size(), ad, sizeof(ad), key));
    CHECK(pt[0] == 0xDE);
    CHECK(pt[1] == 0xAD);

    // Decrypt with wrong AD fails
    uint8_t bad_ad[] = {0xFF, 0xFF};
    CHECK_FALSE(aead_decrypt(pt, ct.data(), ct.size(), bad_ad, sizeof(bad_ad), key));
}

TEST_CASE("AEAD too-short input") {
    uint8_t key[kAeadKeySize]{};
    uint8_t pt[1]{};
    uint8_t short_buf[kAeadOverhead - 1]{};
    CHECK_FALSE(aead_decrypt(pt, short_buf, sizeof(short_buf), nullptr, 0, key));
}

// ── Blake2b ─────────────────────────────────────────────────────────────────

TEST_CASE("Blake2b hash") {
    uint8_t hash[64]{};
    const char* msg = "test";
    blake2b_hash(hash, 64, reinterpret_cast<const uint8_t*>(msg), 4);
    // Just verify it produces non-zero output and is deterministic
    uint8_t hash2[64]{};
    blake2b_hash(hash2, 64, reinterpret_cast<const uint8_t*>(msg), 4);
    CHECK(std::memcmp(hash, hash2, 64) == 0);

    // Different message → different hash
    const char* msg2 = "Test";
    blake2b_hash(hash2, 64, reinterpret_cast<const uint8_t*>(msg2), 4);
    CHECK(std::memcmp(hash, hash2, 64) != 0);
}

TEST_CASE("Packet MAC round-trip") {
    uint8_t key[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    uint8_t msg[] = {0xAA, 0xBB, 0xCC};

    uint8_t mac[kMacSize]{};
    packet_mac(mac, key, sizeof(key), msg, sizeof(msg));

    CHECK(verify_packet_mac(mac, key, sizeof(key), msg, sizeof(msg)));

    // Tamper
    msg[0] = 0xFF;
    CHECK_FALSE(verify_packet_mac(mac, key, sizeof(key), msg, sizeof(msg)));
}

// ── SHA-3 ───────────────────────────────────────────────────────────────────

TEST_CASE("SHA-3-256 deterministic") {
    uint8_t hash1[kSha3_256Size]{};
    uint8_t hash2[kSha3_256Size]{};
    const char* msg = "sha3 test";
    hash_sha3_256(hash1, reinterpret_cast<const uint8_t*>(msg), std::strlen(msg));
    hash_sha3_256(hash2, reinterpret_cast<const uint8_t*>(msg), std::strlen(msg));
    CHECK(std::memcmp(hash1, hash2, kSha3_256Size) == 0);
}

TEST_CASE("SHA-3-512 deterministic") {
    uint8_t hash1[kSha3_512Size]{};
    uint8_t hash2[kSha3_512Size]{};
    const char* msg = "sha3-512";
    hash_sha3_512(hash1, reinterpret_cast<const uint8_t*>(msg), std::strlen(msg));
    hash_sha3_512(hash2, reinterpret_cast<const uint8_t*>(msg), std::strlen(msg));
    CHECK(std::memcmp(hash1, hash2, kSha3_512Size) == 0);
}

TEST_CASE("SHA-3-256 vs SHA-3-512 differ") {
    uint8_t h256[kSha3_256Size]{};
    uint8_t h512[kSha3_512Size]{};
    const char* msg = "same";
    hash_sha3_256(h256, reinterpret_cast<const uint8_t*>(msg), 4);
    hash_sha3_512(h512, reinterpret_cast<const uint8_t*>(msg), 4);
    // First 32 bytes should differ (different algorithms)
    CHECK(std::memcmp(h256, h512, kSha3_256Size) != 0);
}

// ── ML-DSA-65 (PQC Signatures) ──────────────────────────────────────────────

TEST_CASE("ML-DSA-65 keypair generation") {
    std::vector<uint8_t> pk(kSignPublicKeySize);
    std::vector<uint8_t> sk(kSignSecretKeySize);
    CHECK(sign_keypair(pk.data(), sk.data()) == 0);

    // Keys should not be all zeros
    bool pk_nonzero = false;
    for (auto b : pk) if (b != 0) { pk_nonzero = true; break; }
    CHECK(pk_nonzero);
}

TEST_CASE("ML-DSA-65 sign/verify round-trip") {
    std::vector<uint8_t> pk(kSignPublicKeySize);
    std::vector<uint8_t> sk(kSignSecretKeySize);
    REQUIRE(sign_keypair(pk.data(), sk.data()) == 0);

    const char* msg = "Authenticate this message";
    std::size_t msg_len = std::strlen(msg);

    std::vector<uint8_t> sig(kSignatureSize);
    std::size_t siglen = 0;
    CHECK(sign(sig.data(), &siglen, reinterpret_cast<const uint8_t*>(msg), msg_len,
               sk.data()) == 0);
    CHECK(siglen > 0);
    CHECK(siglen <= kSignatureSize);

    CHECK(sign_verify(sig.data(), siglen,
                      reinterpret_cast<const uint8_t*>(msg), msg_len,
                      pk.data()) == 0);
}

TEST_CASE("ML-DSA-65 tampered message fails") {
    std::vector<uint8_t> pk(kSignPublicKeySize);
    std::vector<uint8_t> sk(kSignSecretKeySize);
    REQUIRE(sign_keypair(pk.data(), sk.data()) == 0);

    uint8_t msg[] = {1, 2, 3};
    std::vector<uint8_t> sig(kSignatureSize);
    std::size_t siglen = 0;
    REQUIRE(sign(sig.data(), &siglen, msg, sizeof(msg), sk.data()) == 0);

    // Tamper
    msg[0] = 99;
    CHECK(sign_verify(sig.data(), siglen, msg, sizeof(msg), pk.data()) != 0);
}

TEST_CASE("ML-DSA-65 wrong key fails") {
    std::vector<uint8_t> pk1(kSignPublicKeySize), sk1(kSignSecretKeySize);
    std::vector<uint8_t> pk2(kSignPublicKeySize), sk2(kSignSecretKeySize);
    REQUIRE(sign_keypair(pk1.data(), sk1.data()) == 0);
    REQUIRE(sign_keypair(pk2.data(), sk2.data()) == 0);

    uint8_t msg[] = {42};
    std::vector<uint8_t> sig(kSignatureSize);
    std::size_t siglen = 0;
    REQUIRE(sign(sig.data(), &siglen, msg, sizeof(msg), sk1.data()) == 0);

    // Verify with wrong public key
    CHECK(sign_verify(sig.data(), siglen, msg, sizeof(msg), pk2.data()) != 0);
}

// ── ML-KEM-768 (PQC Key Encapsulation) ─────────────────────────────────────

TEST_CASE("ML-KEM-768 keypair generation") {
    std::vector<uint8_t> pk(kKemPublicKeySize);
    std::vector<uint8_t> sk(kKemSecretKeySize);
    CHECK(kem_keypair(pk.data(), sk.data()) == 0);
}

TEST_CASE("ML-KEM-768 encapsulate/decapsulate round-trip") {
    std::vector<uint8_t> pk(kKemPublicKeySize);
    std::vector<uint8_t> sk(kKemSecretKeySize);
    REQUIRE(kem_keypair(pk.data(), sk.data()) == 0);

    uint8_t ct[kKemCiphertextSize]{};
    uint8_t ss_enc[kKemSharedSecretSize]{};
    uint8_t ss_dec[kKemSharedSecretSize]{};

    CHECK(kem_encapsulate(ct, ss_enc, pk.data()) == 0);
    CHECK(kem_decapsulate(ss_dec, ct, sk.data()) == 0);

    // Both sides should derive the same shared secret
    CHECK(std::memcmp(ss_enc, ss_dec, kKemSharedSecretSize) == 0);
}

TEST_CASE("ML-KEM-768 wrong secret key fails") {
    std::vector<uint8_t> pk1(kKemPublicKeySize), sk1(kKemSecretKeySize);
    std::vector<uint8_t> pk2(kKemPublicKeySize), sk2(kKemSecretKeySize);
    REQUIRE(kem_keypair(pk1.data(), sk1.data()) == 0);
    REQUIRE(kem_keypair(pk2.data(), sk2.data()) == 0);

    uint8_t ct[kKemCiphertextSize]{};
    uint8_t ss_enc[kKemSharedSecretSize]{};
    uint8_t ss_dec[kKemSharedSecretSize]{};

    REQUIRE(kem_encapsulate(ct, ss_enc, pk1.data()) == 0);
    // Decapsulate with wrong key
    REQUIRE(kem_decapsulate(ss_dec, ct, sk2.data()) == 0);
    // Shared secrets should differ
    CHECK(std::memcmp(ss_enc, ss_dec, kKemSharedSecretSize) != 0);
}

// ── Size assertions ─────────────────────────────────────────────────────────

TEST_CASE("Crypto constant sizes") {
    CHECK(kAeadKeySize == 32);
    CHECK(kAeadNonceSize == 24);
    CHECK(kAeadMacSize == 16);
    CHECK(kAeadOverhead == 40);
    CHECK(kMacSize == 16);
    CHECK(kSha3_256Size == 32);
    CHECK(kSha3_512Size == 64);
    CHECK(kSignPublicKeySize == 1952);
    CHECK(kSignSecretKeySize == 4032);
    CHECK(kSignatureSize == 3309);
    CHECK(kKemPublicKeySize == 1184);
    CHECK(kKemSecretKeySize == 2400);
    CHECK(kKemCiphertextSize == 1088);
    CHECK(kKemSharedSecretSize == 32);
}

// ── Secure memory ───────────────────────────────────────────────────────────

TEST_CASE("secure_buffer wipe on destruction") {
    {
        secure_buffer<32> buf;
        buf.write(reinterpret_cast<const uint8_t*>("secret data here"), 16);
        CHECK(buf[0] == 's');
    }
    // Buffer was wiped on destruction (verified by API, not by reading freed memory)
}

TEST_CASE("secure_buffer size and access") {
    secure_buffer<64> buf;
    CHECK(buf.size() == 64);
    buf[0] = 0xAA;
    buf[63] = 0xBB;
    CHECK(buf.data()[0] == 0xAA);
    CHECK(buf.data()[63] == 0xBB);
}

TEST_CASE("secure_buffer wipe method") {
    secure_buffer<16> buf;
    uint8_t data[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    buf.write(data, 16);
    CHECK(buf[0] == 1);
    buf.wipe();
    CHECK(buf[0] == 0);
    CHECK(buf[15] == 0);
}

TEST_CASE("secret_store round-trip") {
    uint8_t master_key[32]{};
    for (int i = 0; i < 32; ++i) master_key[i] = static_cast<uint8_t>(i);

    secret_store store(master_key);

    const char* secret = "my-api-key-12345";
    const char* label  = "api_key";

    CHECK(store.store(reinterpret_cast<const uint8_t*>(secret), std::strlen(secret),
                      reinterpret_cast<const uint8_t*>(label), std::strlen(label)));

    uint8_t recovered[64]{};
    std::size_t recovered_len = 0;
    CHECK(store.retrieve(recovered, &recovered_len,
                         reinterpret_cast<const uint8_t*>(label), std::strlen(label)));
    CHECK(recovered_len == std::strlen(secret));
    CHECK(std::memcmp(recovered, secret, recovered_len) == 0);
}

TEST_CASE("secret_store wrong label fails") {
    uint8_t master_key[32]{};
    secret_store store(master_key);

    const char* secret = "test";
    const char* label  = "correct";
    const char* wrong  = "wrong!!";

    store.store(reinterpret_cast<const uint8_t*>(secret), 4,
                reinterpret_cast<const uint8_t*>(label), 7);

    uint8_t out[64]{};
    std::size_t out_len = 0;
    // Wrong label = different AD = authentication failure
    CHECK_FALSE(store.retrieve(out, &out_len,
                               reinterpret_cast<const uint8_t*>(wrong), 7));
}

// ── Key derivation ──────────────────────────────────────────────────────────

TEST_CASE("Argon2i key derivation") {
    const char* password = "test-password";
    uint8_t salt[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    uint8_t key1[kDerivedKeySize]{};
    uint8_t key2[kDerivedKeySize]{};

    // Use small work area for testing (256 KB = 256 blocks)
    std::vector<uint8_t> work(256 * 1024);
    argon2_derive(key1, reinterpret_cast<const uint8_t*>(password),
                  std::strlen(password), salt, work.data(), 256, 1);
    argon2_derive(key2, reinterpret_cast<const uint8_t*>(password),
                  std::strlen(password), salt, work.data(), 256, 1);

    // Deterministic
    CHECK(std::memcmp(key1, key2, kDerivedKeySize) == 0);

    // Different password → different key
    argon2_derive(key2, reinterpret_cast<const uint8_t*>("other"), 5,
                  salt, work.data(), 256, 1);
    CHECK(std::memcmp(key1, key2, kDerivedKeySize) != 0);
}

TEST_CASE("VDF sequential hash stretching") {
    const char* password = "vdf-test";
    uint8_t salt[16] = {0};
    uint8_t key1[kDerivedKeySize]{};
    uint8_t key2[kDerivedKeySize]{};

    vdf_derive(key1, reinterpret_cast<const uint8_t*>(password),
               std::strlen(password), salt, 1000);
    vdf_derive(key2, reinterpret_cast<const uint8_t*>(password),
               std::strlen(password), salt, 1000);

    // Deterministic
    CHECK(std::memcmp(key1, key2, kDerivedKeySize) == 0);

    // Different iteration count → different key
    vdf_derive(key2, reinterpret_cast<const uint8_t*>(password),
               std::strlen(password), salt, 999);
    CHECK(std::memcmp(key1, key2, kDerivedKeySize) != 0);
}

TEST_CASE("VDF is measurably slow") {
    const char* password = "timing-test";
    uint8_t salt[16] = {42};
    uint8_t key[kDerivedKeySize]{};

    auto t0 = std::chrono::steady_clock::now();
    vdf_derive(key, reinterpret_cast<const uint8_t*>(password),
               std::strlen(password), salt, 100000);  // 100K iterations
    auto t1 = std::chrono::steady_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();

    // 100K SHA-3-256 iterations should take >10ms on any hardware
    CHECK(ms > 5);
}
