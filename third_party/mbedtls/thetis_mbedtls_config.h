/**
 * Thetis26 minimal mbedTLS configuration.
 *
 * Only enables ciphers/features needed for:
 *   - TLS 1.2 + 1.3 client connections to crypto exchanges
 *   - SHA-256 / HMAC-SHA-256 for CEX API authentication
 *   - SHA-1 for WebSocket handshake (Sec-WebSocket-Accept)
 *   - Base64 encode/decode
 *   - X.509 CA certificate parsing (PEM + DER + file)
 *
 * Stripped: TLS server, DTLS, PSK, RSA keygen, cert writing, self-tests,
 *   net sockets, debug, PKCS#7/12, ARIA, Camellia, DES, Blowfish,
 *   RIPEMD-160, SHA-3, MD5, DHM, CBC mode, renegotiation, session tickets,
 *   NIST key wrap, ECJPAKE, threading.
 *
 * NOTE: Do NOT include check_config.h here. build_info.h includes
 *       adjustment headers and check_config.h at the right time.
 */
#ifndef THETIS_MBEDTLS_CONFIG_H
#define THETIS_MBEDTLS_CONFIG_H

/* ── System support ────────────────────────────────────────────────── */
#define MBEDTLS_HAVE_ASM
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_HAVE_TIME_DATE

/* ── Platform ──────────────────────────────────────────────────────── */
#define MBEDTLS_PLATFORM_C

/* ── Entropy and RNG ───────────────────────────────────────────────── */
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_CTR_DRBG_C
/* Use /dev/urandom (default platform entropy). No MBEDTLS_NO_PLATFORM_ENTROPY. */

/* ── Symmetric ciphers (only AES-GCM + ChaCha20-Poly1305) ─────────── */
#define MBEDTLS_AES_C
#define MBEDTLS_GCM_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_CHACHAPOLY_C
#define MBEDTLS_POLY1305_C

/* Strip block-cipher decrypt paths (we only need AEAD encrypt/decrypt,
 * which doesn't use the raw block-cipher decrypt). */
#define MBEDTLS_BLOCK_CIPHER_NO_DECRYPT

/* ── Hash functions ────────────────────────────────────────────────── */
#define MBEDTLS_MD_C
#define MBEDTLS_SHA1_C              /* WebSocket Sec-WebSocket-Accept    */
#define MBEDTLS_SHA256_C            /* TLS + HMAC-SHA-256 for CEX auth   */
#define MBEDTLS_SHA224_C            /* Required by SHA-256 module        */
#define MBEDTLS_SHA384_C            /* TLS cipher suites with SHA-384    */
#define MBEDTLS_SHA512_C            /* Required by SHA-384 module        */

/* ── Public key crypto ─────────────────────────────────────────────── */
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_ECP_C
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_RSA_C               /* Exchange certs often use RSA      */
#define MBEDTLS_OID_C
#define MBEDTLS_PKCS1_V15           /* RSA PKCS#1 v1.5 (TLS 1.2)        */
#define MBEDTLS_PKCS1_V21           /* RSA-PSS (TLS 1.3 ephemeral)      */

/* ── Elliptic curves ───────────────────────────────────────────────── */
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED   /* P-256 (most common)       */
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED   /* P-384                     */
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED  /* x25519 (TLS 1.3 primary)  */
#define MBEDTLS_ECP_NIST_OPTIM             /* Speed up NIST P-curves    */

/* ── TLS 1.2 key exchange ──────────────────────────────────────────── */
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED

/* ── X.509 certificates ────────────────────────────────────────────── */
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C        /* Required by RSA_C since 3.x      */
#define MBEDTLS_BASE64_C
#define MBEDTLS_PEM_PARSE_C         /* PEM certificate parsing           */
#define MBEDTLS_FS_IO               /* mbedtls_x509_crt_parse_file()     */

/* ── TLS core ──────────────────────────────────────────────────────── */
#define MBEDTLS_SSL_CLI_C                           /* Client mode only  */
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_PROTO_TLS1_3
#define MBEDTLS_SSL_SERVER_NAME_INDICATION          /* SNI (CDN-fronted) */
#define MBEDTLS_SSL_KEEP_PEER_CERTIFICATE           /* Required by 1.3   */

/* ── TLS 1.3 key exchange ──────────────────────────────────────────── */
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED

/* ── PSA crypto layer (required by TLS 1.3) ────────────────────────── */
#define MBEDTLS_PSA_CRYPTO_C
/* PSA_WANT_* symbols are auto-derived from legacy symbols by
 * config_adjust_psa_from_legacy.h — no need to define them manually. */

/* ── HKDF (required by TLS 1.3 via PSA) ───────────────────────────── */
#define MBEDTLS_HKDF_C

/* ── Misc ──────────────────────────────────────────────────────────── */
#define MBEDTLS_ERROR_C             /* mbedtls_strerror() for debugging   */

/* ── Explicit exclusions for clarity ───────────────────────────────── */
/* These are NOT defined (default-off), listed here as documentation:
 *
 *   MBEDTLS_SSL_SRV_C              — no server
 *   MBEDTLS_SSL_PROTO_DTLS         — no DTLS
 *   MBEDTLS_NET_C                  — own I/O
 *   MBEDTLS_DEBUG_C                — no debug output
 *   MBEDTLS_SELF_TEST              — no self-test functions
 *   MBEDTLS_VERSION_C / _FEATURES  — no version query
 *   MBEDTLS_THREADING_C            — single-threaded per event loop
 *   MBEDTLS_ARIA_C                 — not needed
 *   MBEDTLS_CAMELLIA_C             — not needed
 *   MBEDTLS_DES_C                  — not needed
 *   MBEDTLS_BLOWFISH_C             — not needed
 *   MBEDTLS_RIPEMD160_C            — not needed
 *   MBEDTLS_MD5_C                  — not needed
 *   MBEDTLS_SHA3_C                 — not needed
 *   MBEDTLS_DHM_C                  — no DHE key exchange
 *   MBEDTLS_PKCS7_C                — not needed
 *   MBEDTLS_PKCS12_C               — not needed
 *   MBEDTLS_CIPHER_MODE_CBC        — only AEAD modes
 *   MBEDTLS_SSL_RENEGOTIATION      — not needed
 *   MBEDTLS_SSL_SESSION_TICKETS    — not needed
 *   MBEDTLS_SSL_TICKET_C           — not needed
 *   MBEDTLS_NIST_KW_C              — not needed
 *   MBEDTLS_ECJPAKE_C              — not needed
 *   MBEDTLS_X509_CRT_WRITE_C       — not needed
 *   MBEDTLS_X509_CSR_PARSE_C       — not needed
 *   MBEDTLS_X509_CSR_WRITE_C       — not needed
 *   MBEDTLS_X509_CRL_PARSE_C       — not needed
 *   MBEDTLS_PLATFORM_MEMORY        — use default calloc/free
 *   MBEDTLS_PLATFORM_SNPRINTF_ALT  — not needed on Linux
 *   MBEDTLS_CCM_C                  — not needed (no CCM suites)
 *   MBEDTLS_CMAC_C                 — not needed
 *   MBEDTLS_HMAC_DRBG_C            — CTR_DRBG is sufficient
 *   MBEDTLS_LMS_C                  — not needed
 *   MBEDTLS_TIMING_C               — not needed
 *   MBEDTLS_PSA_ITS_FILE_C         — not needed
 *   MBEDTLS_PSA_CRYPTO_STORAGE_C   — not needed
 *   MBEDTLS_ENTROPY_HARDWARE_ALT   — use platform entropy
 *   MBEDTLS_NO_PLATFORM_ENTROPY    — use /dev/urandom
 */

#endif /* THETIS_MBEDTLS_CONFIG_H */
