/// @file bench_crypto.cpp
/// @brief Quick crypto benchmarks — actual measurements on this hardware.

#include <cstdio>
#include <cstdint>
#include <chrono>
#include <cstring>

#include "thetis/crypto/aead.hpp"
#include "thetis/crypto/hash.hpp"
#include "thetis/crypto/sign.hpp"
#include "thetis/crypto/kem.hpp"
#include "thetis/crypto/kdf.hpp"

using clk = std::chrono::high_resolution_clock;

static double elapsed_us(clk::time_point t0, clk::time_point t1) {
    return std::chrono::duration<double, std::micro>(t1 - t0).count();
}

static void bench_blake2b_mac() {
    constexpr int N = 100000;
    uint8_t key[32] = {};
    uint8_t msg[100] = {};
    uint8_t mac[16]  = {};

    auto t0 = clk::now();
    for (int i = 0; i < N; ++i) {
        msg[0] = static_cast<uint8_t>(i);
        thetis::crypto::blake2b_mac(mac, thetis::crypto::kMacSize,
                                    key, sizeof(key), msg, sizeof(msg));
    }
    auto t1 = clk::now();
    double per_op = elapsed_us(t0, t1) / N;
    std::printf("Blake2b-128 MAC (100B msg):  %.3f us/op  (%.0f ops/sec)\n",
                per_op, 1e6 / per_op);

    // Also bench 1KB message
    uint8_t msg1k[1024] = {};
    t0 = clk::now();
    for (int i = 0; i < N; ++i) {
        msg1k[0] = static_cast<uint8_t>(i);
        thetis::crypto::blake2b_mac(mac, thetis::crypto::kMacSize,
                                    key, sizeof(key), msg1k, sizeof(msg1k));
    }
    t1 = clk::now();
    per_op = elapsed_us(t0, t1) / N;
    std::printf("Blake2b-128 MAC (1KB msg):   %.3f us/op  (%.0f ops/sec)\n",
                per_op, 1e6 / per_op);
}

static void bench_sha3() {
    constexpr int N = 100000;
    uint8_t msg[100] = {};
    uint8_t out[32]  = {};

    auto t0 = clk::now();
    for (int i = 0; i < N; ++i) {
        msg[0] = static_cast<uint8_t>(i);
        thetis::crypto::hash_sha3_256(out, msg, sizeof(msg));
    }
    auto t1 = clk::now();
    double per_op = elapsed_us(t0, t1) / N;
    std::printf("SHA-3-256 (100B msg):        %.3f us/op  (%.0f ops/sec)\n",
                per_op, 1e6 / per_op);
}

static void bench_aead() {
    constexpr int N = 50000;
    uint8_t key[32] = {};
    uint8_t nonce[24] = {};
    uint8_t pt[100]  = {};
    uint8_t ct[100 + thetis::crypto::kAeadOverhead] = {};
    uint8_t dec[100] = {};

    auto t0 = clk::now();
    for (int i = 0; i < N; ++i) {
        pt[0] = static_cast<uint8_t>(i);
        nonce[0] = static_cast<uint8_t>(i);
        thetis::crypto::aead_encrypt(ct, pt, sizeof(pt), nullptr, 0, key, nonce);
    }
    auto t1 = clk::now();
    double per_enc = elapsed_us(t0, t1) / N;

    t0 = clk::now();
    for (int i = 0; i < N; ++i) {
        thetis::crypto::aead_decrypt(dec, ct, sizeof(ct), nullptr, 0, key);
    }
    t1 = clk::now();
    double per_dec = elapsed_us(t0, t1) / N;

    std::printf("AEAD encrypt (100B):         %.3f us/op  (%.0f ops/sec)\n",
                per_enc, 1e6 / per_enc);
    std::printf("AEAD decrypt (100B):         %.3f us/op  (%.0f ops/sec)\n",
                per_dec, 1e6 / per_dec);

    // 1KB
    uint8_t pt1k[1024] = {};
    uint8_t ct1k[1024 + thetis::crypto::kAeadOverhead] = {};
    uint8_t dec1k[1024] = {};

    t0 = clk::now();
    for (int i = 0; i < N; ++i) {
        pt1k[0] = static_cast<uint8_t>(i);
        nonce[0] = static_cast<uint8_t>(i);
        thetis::crypto::aead_encrypt(ct1k, pt1k, sizeof(pt1k), nullptr, 0, key, nonce);
    }
    t1 = clk::now();
    per_enc = elapsed_us(t0, t1) / N;

    t0 = clk::now();
    for (int i = 0; i < N; ++i) {
        thetis::crypto::aead_decrypt(dec1k, ct1k, sizeof(ct1k), nullptr, 0, key);
    }
    t1 = clk::now();
    per_dec = elapsed_us(t0, t1) / N;

    std::printf("AEAD encrypt (1KB):          %.3f us/op  (%.0f ops/sec)\n",
                per_enc, 1e6 / per_enc);
    std::printf("AEAD decrypt (1KB):          %.3f us/op  (%.0f ops/sec)\n",
                per_dec, 1e6 / per_dec);
}

static void bench_mldsa65() {
    constexpr int N_SIGN = 500;
    uint8_t pk[1952] = {};
    uint8_t sk[4032] = {};
    thetis::crypto::sign_keypair(pk, sk);

    uint8_t msg[100] = {};
    uint8_t sig[3309] = {};
    std::size_t sig_len = 0;

    auto t0 = clk::now();
    for (int i = 0; i < N_SIGN; ++i) {
        msg[0] = static_cast<uint8_t>(i);
        thetis::crypto::sign(sig, &sig_len, msg, sizeof(msg), sk);
    }
    auto t1 = clk::now();
    double per_sign = elapsed_us(t0, t1) / N_SIGN;

    t0 = clk::now();
    for (int i = 0; i < N_SIGN; ++i) {
        thetis::crypto::sign_verify(sig, sig_len, msg, sizeof(msg), pk);
    }
    t1 = clk::now();
    double per_verify = elapsed_us(t0, t1) / N_SIGN;

    std::printf("ML-DSA-65 sign:              %.1f us/op  (%.0f ops/sec)\n",
                per_sign, 1e6 / per_sign);
    std::printf("ML-DSA-65 verify:            %.1f us/op  (%.0f ops/sec)\n",
                per_verify, 1e6 / per_verify);

    // Keypair gen
    t0 = clk::now();
    for (int i = 0; i < N_SIGN; ++i) {
        thetis::crypto::sign_keypair(pk, sk);
    }
    t1 = clk::now();
    double per_keygen = elapsed_us(t0, t1) / N_SIGN;
    std::printf("ML-DSA-65 keygen:            %.1f us/op  (%.0f ops/sec)\n",
                per_keygen, 1e6 / per_keygen);
}

static void bench_mlkem768() {
    constexpr int N = 1000;
    uint8_t pk[1184] = {};
    uint8_t sk[2400] = {};
    thetis::crypto::kem_keypair(pk, sk);

    uint8_t ct[1088] = {};
    uint8_t ss_enc[32] = {};
    uint8_t ss_dec[32] = {};

    auto t0 = clk::now();
    for (int i = 0; i < N; ++i) {
        thetis::crypto::kem_encapsulate(ct, ss_enc, pk);
    }
    auto t1 = clk::now();
    double per_enc = elapsed_us(t0, t1) / N;

    t0 = clk::now();
    for (int i = 0; i < N; ++i) {
        thetis::crypto::kem_decapsulate(ss_dec, ct, sk);
    }
    t1 = clk::now();
    double per_dec = elapsed_us(t0, t1) / N;

    std::printf("ML-KEM-768 encapsulate:      %.1f us/op  (%.0f ops/sec)\n",
                per_enc, 1e6 / per_enc);
    std::printf("ML-KEM-768 decapsulate:      %.1f us/op  (%.0f ops/sec)\n",
                per_dec, 1e6 / per_dec);

    // Keypair gen
    t0 = clk::now();
    for (int i = 0; i < N; ++i) {
        thetis::crypto::kem_keypair(pk, sk);
    }
    t1 = clk::now();
    double per_keygen = elapsed_us(t0, t1) / N;
    std::printf("ML-KEM-768 keygen:           %.1f us/op  (%.0f ops/sec)\n",
                per_keygen, 1e6 / per_keygen);
}

static void bench_vdf() {
    uint8_t out[32] = {};
    const uint8_t password[] = "test_password";
    const uint8_t salt[16] = "test_salt_16byt";

    // 10K iterations
    auto t0 = clk::now();
    thetis::crypto::vdf_derive(out, password, sizeof(password)-1,
                                salt, 10000);
    auto t1 = clk::now();
    double vdf_10k = elapsed_us(t0, t1);
    std::printf("VDF 10K iterations:          %.0f us  (%.1f ms)\n",
                vdf_10k, vdf_10k / 1000.0);

    // 100K iterations
    t0 = clk::now();
    thetis::crypto::vdf_derive(out, password, sizeof(password)-1,
                                salt, 100000);
    t1 = clk::now();
    double vdf_100k = elapsed_us(t0, t1);
    std::printf("VDF 100K iterations:         %.0f us  (%.1f ms)\n",
                vdf_100k, vdf_100k / 1000.0);
}

int main() {
    std::printf("=== Thetis26 Crypto Benchmarks ===\n\n");

    bench_blake2b_mac();
    std::printf("\n");
    bench_sha3();
    std::printf("\n");
    bench_aead();
    std::printf("\n");
    bench_mldsa65();
    std::printf("\n");
    bench_mlkem768();
    std::printf("\n");
    bench_vdf();
    std::printf("\n");

    return 0;
}
