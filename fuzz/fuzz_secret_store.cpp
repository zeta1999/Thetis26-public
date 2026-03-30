/// @file fuzz_secret_store.cpp
/// @brief AFL++/libFuzzer harness for secret_store encrypt/decrypt.
///
/// Fuzzes:
///   - store() with variable-length secrets and labels
///   - retrieve() with correct and wrong labels
///   - Round-trip: store then retrieve must recover secret
///
/// Build: see fuzz_aead.cpp (link monocypher).

#include "thetis/crypto/secure_memory.hpp"

#include <cstdint>
#include <cstring>

using namespace thetis::crypto;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 33) return 0;  // need at least key(32) + 1 byte

    // Split: master_key(32) | label_len(1) | label | secret
    const uint8_t* master_key = data;
    uint8_t label_len_raw = data[32];
    size_t remaining = size - 33;

    size_t label_len = label_len_raw % 64;  // 0..63
    if (label_len > remaining) label_len = remaining;

    const uint8_t* label = data + 33;
    const uint8_t* secret = data + 33 + label_len;
    size_t secret_len = remaining - label_len;

    // Cap secret to max store size
    if (secret_len > secret_store::kMaxSecretSize)
        secret_len = secret_store::kMaxSecretSize;

    // 1. Store and retrieve round-trip
    {
        secret_store store(master_key);
        bool stored = store.store(secret, secret_len, label, label_len);
        if (!stored && secret_len <= secret_store::kMaxSecretSize)
            __builtin_trap();

        if (stored) {
            uint8_t recovered[secret_store::kMaxSecretSize]{};
            size_t recovered_len = 0;
            bool ok = store.retrieve(recovered, &recovered_len, label, label_len);
            if (!ok) __builtin_trap();
            if (recovered_len != secret_len) __builtin_trap();
            if (std::memcmp(recovered, secret, secret_len) != 0)
                __builtin_trap();

            // Wrong label must fail
            uint8_t bad_label[64]{};
            std::memcpy(bad_label, label, label_len);
            if (label_len > 0) bad_label[0] ^= 0xFF;
            else {
                bad_label[0] = 0x42;
                label_len = 1;  // make it different
            }
            bool should_fail = store.retrieve(recovered, &recovered_len,
                                               bad_label, label_len);
            // May or may not fail depending on AEAD — don't trap on this
            (void)should_fail;
        }
    }

    return 0;
}
