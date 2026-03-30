/// @file test_constant_time.cpp
/// @brief Constant-time verification for crypto operations using dudect methodology.
///
/// Uses Welch's t-test on timing measurements to detect secret-dependent timing
/// variations. Two input classes are measured: all-zeros vs random data.
/// A |t| > 4.5 after sufficient measurements indicates a timing leak.
///
/// This is a statistical test — it runs many iterations and reports pass/fail.
/// Unlike formal tools (ct-verif), this catches real hardware timing effects
/// including cache, branch prediction, and compiler-introduced leaks.
///
/// Reference: Reparaz et al., "Dude, is my code constant time?", DATE 2017.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "thetis/crypto/aead.hpp"
#include "thetis/crypto/hash.hpp"
#include "thetis/crypto/kem.hpp"
#include "thetis/crypto/sign.hpp"
#include "thetis/crypto/secure_memory.hpp"

#include <cstring>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

// Timing tests are meaningless under sanitizers (10-15x overhead distorts
// measurements and causes timeouts).  Skip gracefully.
#if !defined(__has_feature)
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || \
    (defined(__has_feature) && (__has_feature(address_sanitizer) || __has_feature(thread_sanitizer)))
#define THETIS_UNDER_SANITIZER 1
#else
#define THETIS_UNDER_SANITIZER 0
#endif

// BSD CI runs under QEMU emulation — timing noise dwarfs any real leaks,
// making dudect measurements meaningless.  Also, QEMU's default CPU model
// may lack rdtscp, causing SIGILL in the x86 timing path.
#if defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
#define THETIS_SKIP_DUDECT 1
#else
#define THETIS_SKIP_DUDECT THETIS_UNDER_SANITIZER
#endif

using namespace thetis::crypto;

// --- Timing infrastructure ---

#if defined(__x86_64__) || defined(_M_X64)
static inline uint64_t rdtsc_start() {
    unsigned int lo, hi;
    __asm__ volatile("cpuid\n\t"
                     "rdtsc\n\t"
                     : "=a"(lo), "=d"(hi)
                     :: "rbx", "rcx");
    return ((uint64_t)hi << 32) | lo;
}
static inline uint64_t rdtsc_end() {
    unsigned int lo, hi;
    __asm__ volatile("rdtscp\n\t"
                     "mov %%eax, %0\n\t"
                     "mov %%edx, %1\n\t"
                     "cpuid\n\t"
                     : "=r"(lo), "=r"(hi)
                     :: "rax", "rbx", "rcx", "rdx");
    return ((uint64_t)hi << 32) | lo;
}
#elif defined(__aarch64__)
static inline uint64_t rdtsc_start() {
    uint64_t val;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(val));
    return val;
}
static inline uint64_t rdtsc_end() {
    uint64_t val;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(val));
    return val;
}
#else
// Fallback: chrono (less precise but portable)
#include <chrono>
static inline uint64_t rdtsc_start() {
    return std::chrono::high_resolution_clock::now().time_since_epoch().count();
}
static inline uint64_t rdtsc_end() {
    return std::chrono::high_resolution_clock::now().time_since_epoch().count();
}
#endif

// --- Welch's t-test ---
// Incremental computation (Welford's algorithm) to avoid storing all samples.

struct welch_state {
    double mean[2]{};
    double m2[2]{};    // sum of squared differences
    int64_t n[2]{};

    void push(int class_idx, double value) {
        n[class_idx]++;
        double delta = value - mean[class_idx];
        mean[class_idx] += delta / n[class_idx];
        double delta2 = value - mean[class_idx];
        m2[class_idx] += delta * delta2;
    }

    double t_value() const {
        if (n[0] < 2 || n[1] < 2) return 0.0;
        double var0 = m2[0] / (n[0] - 1);
        double var1 = m2[1] / (n[1] - 1);
        double se = std::sqrt(var0 / n[0] + var1 / n[1]);
        if (se < 1e-15) return 0.0;
        return (mean[0] - mean[1]) / se;
    }
};

// --- dudect runner ---
// Runs a crypto operation N times with class 0 (all-zeros) and class 1 (random)
// input, measures timing, computes t-test.

static constexpr int kMeasurements = 100000;     // per class (fast ops)
static constexpr int kMeasurementsPQC = 10000;   // per class (slow PQC ops)
static constexpr double kThreshold = 4.5;        // |t| > 4.5 → leak detected

template <typename Func>
static double dudect_test(Func&& func, const char* /*name*/,
                           int measurements = kMeasurements,
                           int64_t outlier_threshold = 100000) {
    welch_state state;
    std::mt19937_64 rng(42);  // fixed seed for reproducibility
    std::uniform_int_distribution<uint8_t> dist(0, 255);

    uint8_t input_zero[256]{};  // class 0: all zeros
    uint8_t input_rand[256];    // class 1: random

    // Warm up
    for (int i = 0; i < 100; i++) {
        func(input_zero, sizeof(input_zero));
    }

    for (int i = 0; i < measurements; i++) {
        // Generate random input for class 1
        for (auto& b : input_rand) b = dist(rng);

        // Randomize measurement order to avoid systematic bias
        int first_class = rng() & 1;

        for (int pass = 0; pass < 2; pass++) {
            int cls = (first_class + pass) & 1;
            const uint8_t* input = (cls == 0) ? input_zero : input_rand;

            uint64_t t0 = rdtsc_start();
            func(input, sizeof(input_zero));
            uint64_t t1 = rdtsc_end();

            int64_t elapsed = static_cast<int64_t>(t1 - t0);
            if (elapsed > 0 && elapsed < outlier_threshold) {
                state.push(cls, static_cast<double>(elapsed));
            }
        }
    }

    double t = state.t_value();
    return t;
}

// --- Test cases ---

TEST_CASE("Constant-time: AEAD encrypt"
          * doctest::timeout(30) * doctest::skip(THETIS_SKIP_DUDECT)) {
    uint8_t key[kAeadKeySize]{};
    uint8_t nonce[kAeadNonceSize]{};
    uint8_t ct[256 + kAeadOverhead]{};

    auto func = [&](const uint8_t* input, size_t /*len*/) {
        // Key is the secret — input provides the key bytes
        std::memcpy(key, input, kAeadKeySize);
        uint8_t pt[64]{};
        aead_encrypt(ct, pt, sizeof(pt), nullptr, 0, key, nonce);
    };

    double t = dudect_test(func, "AEAD encrypt");
    MESSAGE("AEAD encrypt t-value: " << t << " (threshold: " << kThreshold << ")");
    CHECK(std::abs(t) < kThreshold);
}

TEST_CASE("Constant-time: AEAD decrypt (valid key, varying plaintext)"
          * doctest::timeout(30) * doctest::skip(THETIS_SKIP_DUDECT)) {
    // Test that decryption time doesn't depend on plaintext content.
    // We use the CORRECT key for both classes — the timing difference
    // we're looking for is whether the plaintext value leaks through timing.
    // (Varying the key would cause MAC failure, which is expected to be
    // non-constant-time — early return on bad MAC is standard practice.)
    uint8_t key[kAeadKeySize]{};
    uint8_t nonce[kAeadNonceSize]{};

    auto func = [&](const uint8_t* input, size_t /*len*/) {
        // Encrypt secret plaintext, then decrypt
        uint8_t ct[64 + kAeadOverhead]{};
        aead_encrypt(ct, input, 64, nullptr, 0, key, nonce);
        uint8_t dec[64]{};
        aead_decrypt(dec, ct, sizeof(ct), nullptr, 0, key);
    };

    double t = dudect_test(func, "AEAD decrypt");
    MESSAGE("AEAD decrypt t-value: " << t << " (threshold: " << kThreshold << ")");
    CHECK(std::abs(t) < kThreshold);
}

TEST_CASE("Constant-time: Blake2b MAC"
          * doctest::timeout(30) * doctest::skip(THETIS_SKIP_DUDECT)) {
    uint8_t mac[kMacSize]{};
    uint8_t msg[64]{};

    auto func = [&](const uint8_t* input, size_t /*len*/) {
        // Key is the secret
        blake2b_mac(mac, kMacSize, input, 32, msg, sizeof(msg));
    };

    double t = dudect_test(func, "Blake2b MAC");
    MESSAGE("Blake2b MAC t-value: " << t << " (threshold: " << kThreshold << ")");
    CHECK(std::abs(t) < kThreshold);
}

TEST_CASE("Constant-time: verify_packet_mac"
          * doctest::timeout(30) * doctest::skip(THETIS_SKIP_DUDECT)) {
    uint8_t key[32]{};
    uint8_t msg[64]{};
    uint8_t mac[kMacSize]{};
    packet_mac(mac, key, sizeof(key), msg, sizeof(msg));

    auto func = [&](const uint8_t* input, size_t /*len*/) {
        // Compare MAC with secret-dependent data
        uint8_t test_mac[kMacSize];
        std::memcpy(test_mac, input, kMacSize);
        verify_packet_mac(test_mac, key, sizeof(key), msg, sizeof(msg));
    };

    double t = dudect_test(func, "verify_packet_mac");
    MESSAGE("verify_packet_mac t-value: " << t << " (threshold: " << kThreshold << ")");
    CHECK(std::abs(t) < kThreshold);
}

TEST_CASE("Constant-time: crypto_verify16"
          * doctest::timeout(30) * doctest::skip(THETIS_SKIP_DUDECT)) {
    uint8_t ref[16]{};
    for (int i = 0; i < 16; i++) ref[i] = static_cast<uint8_t>(i);

    auto func = [&](const uint8_t* input, size_t /*len*/) {
        // Compare against secret reference
        uint8_t test[16];
        std::memcpy(test, input, 16);
        volatile int r = crypto_verify16(ref, test);
        (void)r;
    };

    double t = dudect_test(func, "crypto_verify16");
    MESSAGE("crypto_verify16 t-value: " << t << " (threshold: " << kThreshold << ")");
    CHECK(std::abs(t) < kThreshold);
}

TEST_CASE("Constant-time: SHA-3-256"
          * doctest::timeout(30) * doctest::skip(THETIS_SKIP_DUDECT)) {
    uint8_t hash[kSha3_256Size]{};

    auto func = [&](const uint8_t* input, size_t /*len*/) {
        // Hash secret input
        hash_sha3_256(hash, input, 64);
    };

    double t = dudect_test(func, "SHA-3-256");
    MESSAGE("SHA-3-256 t-value: " << t << " (threshold: " << kThreshold << ")");
    CHECK(std::abs(t) < kThreshold);
}

// --- Post-quantum crypto (PQC) ---
// These use fewer measurements (10K) because each operation is ~100x slower.
// 10K measurements still provides good statistical power for large leaks.

TEST_CASE("Constant-time: ML-KEM-768 decapsulate (ciphertext is secret)"
          * doctest::timeout(120) * doctest::skip(THETIS_SKIP_DUDECT)) {
    // Generate a keypair once
    uint8_t pk[kKemPublicKeySize]{};
    uint8_t sk[kKemSecretKeySize]{};
    kem_keypair(pk, sk);

    // Pre-encapsulate to get a valid ciphertext template
    uint8_t ct_template[kKemCiphertextSize]{};
    uint8_t ss_unused[kKemSharedSecretSize]{};
    kem_encapsulate(ct_template, ss_unused, pk);

    auto func = [&](const uint8_t* input, size_t /*len*/) {
        // Ciphertext is the secret — XOR fuzz input into template
        // This tests whether decaps timing depends on CT content
        uint8_t ct[kKemCiphertextSize];
        std::memcpy(ct, ct_template, kKemCiphertextSize);
        for (size_t j = 0; j < kKemCiphertextSize && j < 256; j++)
            ct[j] ^= input[j % 256];
        uint8_t ss[kKemSharedSecretSize]{};
        kem_decapsulate(ss, ct, sk);
    };

    // PQC ops take ~100K+ cycles each; use 10M outlier threshold
    double t = dudect_test(func, "ML-KEM-768 decapsulate",
                           kMeasurementsPQC, 10000000);
    MESSAGE("ML-KEM-768 decapsulate t-value: " << t << " (threshold: " << kThreshold << ")");
    CHECK(std::abs(t) < kThreshold);
}

TEST_CASE("Constant-time: ML-DSA-65 sign (message is secret)"
          * doctest::timeout(120) * doctest::skip(THETIS_SKIP_DUDECT)) {
    // Generate a keypair once
    uint8_t pk[kSignPublicKeySize]{};
    uint8_t sk[kSignSecretKeySize]{};
    sign_keypair(pk, sk);

    auto func = [&](const uint8_t* input, size_t /*len*/) {
        // Message is the secret
        uint8_t sig[kSignatureSize]{};
        size_t siglen = 0;
        sign(sig, &siglen, input, 64, sk);
    };

    double t = dudect_test(func, "ML-DSA-65 sign",
                           kMeasurementsPQC, 10000000);
    MESSAGE("ML-DSA-65 sign t-value: " << t << " (threshold: " << kThreshold << ")");
    CHECK(std::abs(t) < kThreshold);
}

TEST_CASE("Constant-time: ML-DSA-65 verify (message is secret)"
          * doctest::timeout(120) * doctest::skip(THETIS_SKIP_DUDECT)) {
    // Generate a keypair and a valid signature for a fixed message.
    // Then verify with DIFFERENT messages (both classes fail verification).
    // Tests whether FAILED verification time depends on message content.
    //
    // Note: we do NOT test signature-dependent timing because signatures
    // are public data. Corrupted signatures naturally exercise different
    // NTT/rejection paths — this is expected, not a leak.
    uint8_t pk[kSignPublicKeySize]{};
    uint8_t sk[kSignSecretKeySize]{};
    sign_keypair(pk, sk);

    // Sign a fixed reference message
    uint8_t ref_msg[64]{};
    std::memset(ref_msg, 0x42, sizeof(ref_msg));
    uint8_t sig[kSignatureSize]{};
    size_t siglen = 0;
    sign(sig, &siglen, ref_msg, sizeof(ref_msg), sk);

    auto func = [&](const uint8_t* input, size_t /*len*/) {
        // Message is the secret — verify with wrong message (will fail)
        sign_verify(sig, siglen, input, 64, pk);
    };

    double t = dudect_test(func, "ML-DSA-65 verify",
                           kMeasurementsPQC, 10000000);
    MESSAGE("ML-DSA-65 verify t-value: " << t << " (threshold: " << kThreshold << ")");
    CHECK(std::abs(t) < kThreshold);
}
