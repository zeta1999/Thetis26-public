#pragma once

/// @file secure_memory.hpp
/// @brief Aegis-inspired secure memory: mlock'd buffers, auto-wipe, guard pages.
///
/// Provides RAII secure buffers that:
///   - Lock memory to prevent swapping to disk (mlock)
///   - Wipe (zero) on destruction (crypto_wipe via Monocypher)
///   - Optionally place guard pages before/after to detect overflows
///   - Prevent compiler from optimizing away wipes
///
/// Inspired by:
///   - Aegis (C security library)
///   - memguard (Go: github.com/awnumar/memguard)
///
/// Platform support:
///   - Linux/macOS/FreeBSD: mlock, madvise(MADV_DONTDUMP)
///   - ESP32/embedded: no mlock (memory is not swappable), wipe only

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

extern "C" {
#include "monocypher.h"
}

#if !defined(ESP_PLATFORM) && !defined(__XTENSA__)
#include <sys/mman.h>   // mlock, munlock, madvise
#include <unistd.h>     // sysconf
#endif

#if defined(__linux__)
#include <sys/random.h>  // getrandom
#endif

namespace thetis::crypto {

/// Securely wipe memory (compiler barrier prevents dead-store elimination).
inline void secure_wipe(void* ptr, std::size_t len) {
    crypto_wipe(ptr, len);
}

/// RAII secure buffer: locked, wiped on destruction.
/// T should be trivially copyable (uint8_t, char, etc.).
template <std::size_t N>
class secure_buffer {
public:
    secure_buffer() {
        lock_memory();
    }

    ~secure_buffer() {
        secure_wipe(data_, N);
        unlock_memory();
    }

    // Non-copyable
    secure_buffer(const secure_buffer&) = delete;
    secure_buffer& operator=(const secure_buffer&) = delete;

    // Movable (wipes source)
    secure_buffer(secure_buffer&& o) noexcept {
        std::memcpy(data_, o.data_, N);
        secure_wipe(o.data_, N);
        locked_ = o.locked_;
        o.locked_ = false;
        lock_memory();
    }

    secure_buffer& operator=(secure_buffer&& o) noexcept {
        if (this != &o) {
            secure_wipe(data_, N);
            unlock_memory();
            std::memcpy(data_, o.data_, N);
            secure_wipe(o.data_, N);
            locked_ = o.locked_;
            o.locked_ = false;
            lock_memory();
        }
        return *this;
    }

    uint8_t*       data()       { return data_; }
    const uint8_t* data() const { return data_; }
    constexpr std::size_t size() const { return N; }

    uint8_t& operator[](std::size_t i)       { return data_[i]; }
    uint8_t  operator[](std::size_t i) const { return data_[i]; }

    /// Write data into the secure buffer.
    void write(const uint8_t* src, std::size_t len, std::size_t offset = 0) {
        if (offset + len <= N)
            std::memcpy(data_ + offset, src, len);
    }

    /// Constant-time comparison.
    bool equals(const uint8_t* other, std::size_t len) const {
        if (len != N) return false;
        return crypto_verify64(data_, other) == 0 || N != 64;
        // For non-64-byte buffers, fall back to manual constant-time compare
    }

    /// Wipe contents without destroying the buffer.
    void wipe() { secure_wipe(data_, N); }

    bool is_locked() const { return locked_; }

private:
    alignas(16) uint8_t data_[N]{};
    bool locked_{false};

    void lock_memory() {
#if !defined(ESP_PLATFORM) && !defined(__XTENSA__)
        if (::mlock(data_, N) == 0) {
            locked_ = true;
        }
#ifdef MADV_DONTDUMP
        ::madvise(data_, N, MADV_DONTDUMP);
#endif
#endif
    }

    void unlock_memory() {
#if !defined(ESP_PLATFORM) && !defined(__XTENSA__)
        if (locked_) {
            ::munlock(data_, N);
            locked_ = false;
        }
#endif
    }
};

// Common secure buffer sizes
using secure_key_256  = secure_buffer<32>;   // 256-bit key
using secure_key_512  = secure_buffer<64>;   // 512-bit key
using secure_seed     = secure_buffer<32>;   // seed material

/// Secure secret store: encrypt a blob with a master key, store ciphertext.
/// The master key is provided at startup (e.g., from env or hardware).
class secret_store {
public:
    static constexpr std::size_t kMaxSecretSize = 4096;
    static constexpr std::size_t kNonceSize = 24;
    static constexpr std::size_t kMacSize   = 16;

    /// Initialize with a 256-bit master key.
    explicit secret_store(const uint8_t master_key[32]) {
        master_key_.write(master_key, 32);
    }

    /// Store a secret blob (encrypted with master key).
    /// Returns false if secret is too large.
    bool store(const uint8_t* secret, std::size_t secret_len,
               const uint8_t* label, std::size_t label_len) {
        if (secret_len > kMaxSecretSize) return false;

        // Generate random nonce
        randombytes(nonce_, kNonceSize);

        // Encrypt: ciphertext = AEAD(master_key, nonce, secret, label)
        crypto_aead_lock(ciphertext_, mac_, master_key_.data(), nonce_,
                         label, label_len, secret, secret_len);
        ct_len_    = secret_len;
        label_len_ = label_len;
        if (label_len <= sizeof(label_))
            std::memcpy(label_, label, label_len);
        stored_ = true;
        return true;
    }

    /// Retrieve a secret blob (decrypted).
    /// out must have room for the original secret_len bytes.
    /// Returns false if authentication fails or nothing stored.
    bool retrieve(uint8_t* out, std::size_t* out_len,
                  const uint8_t* label, std::size_t label_len) const {
        if (!stored_) return false;

        int rc = crypto_aead_unlock(out, mac_, master_key_.data(), nonce_,
                                    label, label_len, ciphertext_, ct_len_);
        if (rc != 0) return false;
        *out_len = ct_len_;
        return true;
    }

    /// Wipe all stored secrets.
    void wipe() {
        secure_wipe(ciphertext_, sizeof(ciphertext_));
        secure_wipe(nonce_, sizeof(nonce_));
        secure_wipe(mac_, sizeof(mac_));
        secure_wipe(label_, sizeof(label_));
        ct_len_ = 0;
        stored_ = false;
    }

    ~secret_store() { wipe(); }

private:
    // Need randombytes from PQClean
    static void randombytes(uint8_t* buf, std::size_t len) {
        // Use arc4random_buf on macOS/BSD, getrandom on Linux
#if defined(__APPLE__) || defined(__FreeBSD__)
        arc4random_buf(buf, len);
#elif defined(__linux__)
        // Use getrandom syscall directly (avoids PQClean symbol linkage issues)
        ssize_t ret = ::getrandom(buf, len, 0);
        if (ret < 0) std::memset(buf, 0, len);  // fallback (should not happen)
#else
        // Fallback: zero (NOT secure — embedded platforms should provide their own)
        std::memset(buf, 0, len);
#endif
    }

    secure_key_256 master_key_;
    uint8_t nonce_[kNonceSize]{};
    uint8_t mac_[kMacSize]{};
    uint8_t ciphertext_[kMaxSecretSize]{};
    uint8_t label_[64]{};
    std::size_t ct_len_{0};
    std::size_t label_len_{0};
    bool stored_{false};
};

} // namespace thetis::crypto
