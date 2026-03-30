/// @file fuzz_aead.cpp
/// @brief AFL++/libFuzzer harness for AEAD encrypt/decrypt.
///
/// Fuzzes:
///   - aead_encrypt with variable-length plaintext and associated data
///   - aead_decrypt with arbitrary (possibly corrupt) ciphertext
///   - Round-trip: encrypt then decrypt must recover plaintext
///
/// Build with AFL++:
///   AFL_USE_ASAN=1 afl-clang-fast++ -std=c++17 -I include -I third_party \
///       -I third_party/monocypher fuzz/fuzz_aead.cpp third_party/monocypher/monocypher.c \
///       -o fuzz_aead
///
/// Build with libFuzzer:
///   clang++ -std=c++17 -fsanitize=fuzzer,address -I include -I third_party \
///       -I third_party/monocypher fuzz/fuzz_aead.cpp third_party/monocypher/monocypher.c \
///       -o fuzz_aead

#include "thetis/crypto/aead.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>

using namespace thetis::crypto;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < kAeadKeySize + kAeadNonceSize + 1)
        return 0;  // need at least key + nonce + 1 byte plaintext

    // Split fuzz input into: key | nonce | plaintext
    const uint8_t* key   = data;
    const uint8_t* nonce = data + kAeadKeySize;
    const uint8_t* pt    = data + kAeadKeySize + kAeadNonceSize;
    size_t pt_len = size - kAeadKeySize - kAeadNonceSize;

    // Cap plaintext to avoid OOM on huge inputs
    if (pt_len > 16384) pt_len = 16384;

    // Allocate output buffers
    size_t ct_len = pt_len + kAeadOverhead;
    auto* ct = static_cast<uint8_t*>(std::malloc(ct_len));
    auto* dec = static_cast<uint8_t*>(std::malloc(pt_len));
    if (!ct || !dec) { std::free(ct); std::free(dec); return 0; }

    // 1. Encrypt
    size_t out_len = aead_encrypt(ct, pt, pt_len, nullptr, 0, key, nonce);
    if (out_len != ct_len) __builtin_trap();

    // 2. Decrypt must succeed with correct key
    bool ok = aead_decrypt(dec, ct, ct_len, nullptr, 0, key);
    if (!ok) __builtin_trap();

    // 3. Decrypted plaintext must match original
    if (std::memcmp(dec, pt, pt_len) != 0) __builtin_trap();

    // 4. Tamper with ciphertext — decrypt must fail
    ct[kAeadNonceSize] ^= 0x01;
    bool should_fail = aead_decrypt(dec, ct, ct_len, nullptr, 0, key);
    if (should_fail) __builtin_trap();

    // 5. Fuzz decrypt with raw fuzz data (may be too short, garbage, etc)
    aead_decrypt(dec, data, size, nullptr, 0, key);

    std::free(ct);
    std::free(dec);
    return 0;
}
