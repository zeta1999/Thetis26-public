#pragma once

/// @file tls_context.hpp
/// @brief TLS context — manages CA roots and cipher config.
///
/// Wraps mbedtls_ssl_config + x509_crt (CA trust store).
/// One context per application, shared across multiple tls_stream instances.

#include <mbedtls/ssl.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/error.h>
#include <psa/crypto.h>

#include <cstring>

namespace thetis::net {

class tls_context {
public:
    tls_context() {
        mbedtls_ssl_config_init(&conf_);
        mbedtls_x509_crt_init(&ca_certs_);
        mbedtls_ctr_drbg_init(&ctr_drbg_);
        mbedtls_entropy_init(&entropy_);

        // Initialize PSA Crypto — required by mbedTLS 3.x for TLS 1.3.
        // Without this, mbedTLS silently falls back to TLS 1.2 only,
        // which causes some servers (e.g., Binance) to drop the connection.
        psa_status_t psa_ret = psa_crypto_init();
        if (psa_ret != PSA_SUCCESS) { valid_ = false; return; }

        // Seed the DRBG
        int ret = mbedtls_ctr_drbg_seed(&ctr_drbg_, mbedtls_entropy_func,
                                         &entropy_, nullptr, 0);
        if (ret != 0) { valid_ = false; return; }

        // Configure as TLS client with default ciphersuites
        ret = mbedtls_ssl_config_defaults(&conf_,
                                           MBEDTLS_SSL_IS_CLIENT,
                                           MBEDTLS_SSL_TRANSPORT_STREAM,
                                           MBEDTLS_SSL_PRESET_DEFAULT);
        if (ret != 0) { valid_ = false; return; }

        // Set RNG
        mbedtls_ssl_conf_rng(&conf_, mbedtls_ctr_drbg_random, &ctr_drbg_);

        // TLS 1.2 minimum
        mbedtls_ssl_conf_min_tls_version(&conf_, MBEDTLS_SSL_VERSION_TLS1_2);

        valid_ = true;
    }

    ~tls_context() {
        mbedtls_ssl_config_free(&conf_);
        mbedtls_x509_crt_free(&ca_certs_);
        mbedtls_ctr_drbg_free(&ctr_drbg_);
        mbedtls_entropy_free(&entropy_);
    }

    tls_context(const tls_context&) = delete;
    tls_context& operator=(const tls_context&) = delete;

    bool valid() const { return valid_; }

    /// Load CA certificates from PEM data (null-terminated string).
    /// Can be called multiple times to add more CAs.
    bool load_ca_pem(const char* pem_data) {
        int ret = mbedtls_x509_crt_parse(&ca_certs_,
                    reinterpret_cast<const unsigned char*>(pem_data),
                    std::strlen(pem_data) + 1);
        if (ret != 0) return false;
        mbedtls_ssl_conf_ca_chain(&conf_, &ca_certs_, nullptr);
        return true;
    }

    /// Load CA certificates from a DER buffer.
    bool load_ca_der(const unsigned char* der, std::size_t len) {
        int ret = mbedtls_x509_crt_parse_der(&ca_certs_, der, len);
        if (ret != 0) return false;
        mbedtls_ssl_conf_ca_chain(&conf_, &ca_certs_, nullptr);
        return true;
    }

    /// Load system CA certificates (platform-dependent paths).
    bool load_system_cas() {
        // Try common system CA paths
        static const char* paths[] = {
            "/etc/ssl/certs/ca-certificates.crt",    // Debian/Ubuntu
            "/etc/pki/tls/certs/ca-bundle.crt",      // RHEL/Fedora
            "/etc/ssl/cert.pem",                      // macOS/FreeBSD
            "/usr/local/etc/openssl/cert.pem",        // Homebrew OpenSSL
            nullptr
        };

        for (const char** p = paths; *p; ++p) {
            int ret = mbedtls_x509_crt_parse_file(&ca_certs_, *p);
            if (ret == 0) {
                mbedtls_ssl_conf_ca_chain(&conf_, &ca_certs_, nullptr);
                return true;
            }
        }
        return false;
    }

    /// Set certificate verification mode.
    /// MBEDTLS_SSL_VERIFY_REQUIRED (default) or MBEDTLS_SSL_VERIFY_OPTIONAL.
    void set_authmode(int mode) {
        mbedtls_ssl_conf_authmode(&conf_, mode);
    }

    mbedtls_ssl_config* config() { return &conf_; }

    /// Access the CTR-DRBG context for generating random bytes.
    mbedtls_ctr_drbg_context* drbg() { return &ctr_drbg_; }

private:
    mbedtls_ssl_config conf_{};
    mbedtls_x509_crt ca_certs_{};
    mbedtls_ctr_drbg_context ctr_drbg_{};
    mbedtls_entropy_context entropy_{};
    bool valid_{false};
};

} // namespace thetis::net
