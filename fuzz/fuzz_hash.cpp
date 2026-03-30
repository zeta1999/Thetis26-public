/// @file fuzz_hash.cpp
/// @brief AFL++/libFuzzer harness for Blake2b and SHA-3 hashing.
///
/// Fuzzes:
///   - blake2b_hash with variable-length messages
///   - blake2b_mac with variable key and message
///   - packet_mac + verify_packet_mac round-trip
///   - hash_sha3_256 and hash_sha3_512
///
/// Build: see fuzz_aead.cpp for build instructions (add pqclean_common lib).

#include "thetis/crypto/hash.hpp"

#include <cstdint>
#include <cstring>

using namespace thetis::crypto;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 1) return 0;

    // Cap to prevent OOM
    if (size > 65536) size = 65536;

    // 1. Blake2b hash (full 64-byte output)
    uint8_t hash64[kBlake2bSize]{};
    blake2b_hash(hash64, kBlake2bSize, data, size);

    // 2. Blake2b hash (truncated to 32 bytes)
    uint8_t hash32[32]{};
    blake2b_hash(hash32, 32, data, size);

    // 3. Blake2b keyed MAC — split input into key | message
    if (size >= 2) {
        size_t key_len = data[0] % 64 + 1;  // 1..64 byte key
        if (key_len + 1 <= size) {
            const uint8_t* key = data + 1;
            const uint8_t* msg = data + 1 + key_len;
            size_t msg_len = size - 1 - key_len;

            uint8_t mac[kMacSize]{};
            blake2b_mac(mac, kMacSize, key, key_len, msg, msg_len);
        }
    }

    // 4. Packet MAC round-trip — key is first 32 bytes, rest is message
    if (size >= 33) {
        const uint8_t* key = data;
        const uint8_t* msg = data + 32;
        size_t msg_len = size - 32;

        uint8_t mac[kMacSize]{};
        packet_mac(mac, key, 32, msg, msg_len);

        // Verify must succeed
        bool ok = verify_packet_mac(mac, key, 32, msg, msg_len);
        if (!ok) __builtin_trap();

        // Tampered MAC must fail
        mac[0] ^= 0x01;
        bool should_fail = verify_packet_mac(mac, key, 32, msg, msg_len);
        if (should_fail) __builtin_trap();
    }

    // 5. SHA-3-256
    uint8_t sha3_256_out[kSha3_256Size]{};
    hash_sha3_256(sha3_256_out, data, size);

    // 6. SHA-3-512
    uint8_t sha3_512_out[kSha3_512Size]{};
    hash_sha3_512(sha3_512_out, data, size);

    return 0;
}
