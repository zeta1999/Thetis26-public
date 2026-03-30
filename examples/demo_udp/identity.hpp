#pragma once

/// @file identity.hpp
/// @brief Per-node PQC identity: ML-DSA-65 keypair generated at startup.
///
/// Each sensor/decision node gets a unique ML-DSA-65 keypair.
/// The public key is printed at startup (hex-truncated) for visual verification.
/// The identity is used for signing critical messages (triggers).

#include "thetis/crypto/sign.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" {
void crypto_wipe(void*, size_t);
}

namespace demo {

class node_identity {
public:
    /// Generate a fresh ML-DSA-65 keypair.
    explicit node_identity(uint8_t node_id) : node_id_(node_id) {
        thetis::crypto::sign_keypair(pk_, sk_);
    }

    ~node_identity() {
        crypto_wipe(sk_, sizeof(sk_));
    }

    node_identity(const node_identity&) = delete;
    node_identity& operator=(const node_identity&) = delete;

    uint8_t node_id() const { return node_id_; }
    const uint8_t* public_key()  const { return pk_; }
    const uint8_t* secret_key()  const { return sk_; }

    /// Sign a message. Returns signature length (3309 on success, 0 on failure).
    std::size_t sign(uint8_t* sig, const uint8_t* msg, std::size_t msg_len) const {
        std::size_t sig_len = 0;
        if (thetis::crypto::sign(sig, &sig_len, msg, msg_len, sk_) == 0)
            return sig_len;
        return 0;
    }

    /// Verify a message against this node's public key.
    bool verify(const uint8_t* sig, std::size_t sig_len,
                const uint8_t* msg, std::size_t msg_len) const {
        return thetis::crypto::sign_verify(sig, sig_len, msg, msg_len, pk_) == 0;
    }

    /// Print identity fingerprint (first 16 bytes of public key).
    void print_fingerprint() const {
        std::fprintf(stderr, "node %u identity: ML-DSA-65 pk=", node_id_);
        for (int i = 0; i < 16; ++i)
            std::fprintf(stderr, "%02x", pk_[i]);
        std::fprintf(stderr, "...\n");
    }

private:
    uint8_t node_id_;
    uint8_t pk_[thetis::crypto::kSignPublicKeySize]{};
    uint8_t sk_[thetis::crypto::kSignSecretKeySize]{};
};

} // namespace demo
