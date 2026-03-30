/// @file tls_record_fuzz.cpp
/// @brief AFL++ fuzz harness for TLS record layer parsing.
///
/// Feeds AFL++-mutated data to mbedTLS's ssl_parse layer via a
/// simulated BIO callback. This exercises the TLS record header
/// parsing, content type dispatch, and fragment reassembly.
///
/// Build:
///   afl-clang-fast++ -O2 -g -fsanitize=address,undefined \
///     -I include -I third_party/mbedtls/include \
///     -o tls_record_fuzz fuzz/tls_record_fuzz.cpp \
///     -Lbuild/third_party/mbedtls -lmbedtls_vendor
///
/// Run:
///   mkdir -p fuzz/corpus/tls_record
///   # Seed with TLS 1.2/1.3 ClientHello and record fragments
///   afl-fuzz -i fuzz/corpus/tls_record -o fuzz/findings/tls_record -- ./tls_record_fuzz

#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/error.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

// Fuzz state: the input data that will be fed to mbedTLS as "received" data
struct fuzz_bio_ctx {
    const uint8_t* data;
    size_t         len;
    size_t         pos;
};

// BIO recv callback: feeds fuzz data to mbedTLS
static int fuzz_recv(void* ctx, unsigned char* buf, size_t len) {
    auto* fctx = static_cast<fuzz_bio_ctx*>(ctx);
    if (fctx->pos >= fctx->len) {
        return MBEDTLS_ERR_SSL_WANT_READ;  // No more data
    }
    size_t avail = fctx->len - fctx->pos;
    size_t n = (len < avail) ? len : avail;
    memcpy(buf, fctx->data + fctx->pos, n);
    fctx->pos += n;
    return static_cast<int>(n);
}

// BIO send callback: discard output
static int fuzz_send(void* /*ctx*/, const unsigned char* /*buf*/, size_t len) {
    return static_cast<int>(len);
}

#ifdef __AFL_FUZZ_TESTCASE_LEN
__AFL_FUZZ_INIT();
#endif

static void fuzz_one(const uint8_t* data, size_t size) {
    if (size < 5) return;  // Minimum TLS record: 5-byte header

    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;

    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);

    // Seed DRBG (deterministic for reproducibility)
    const char* pers = "tls_fuzz";
    int ret = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                                      reinterpret_cast<const unsigned char*>(pers),
                                      strlen(pers));
    if (ret != 0) goto cleanup;

    ret = mbedtls_ssl_config_defaults(&conf,
                                        MBEDTLS_SSL_IS_CLIENT,
                                        MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) goto cleanup;

    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
    // Disable certificate verification for fuzzing
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);

    ret = mbedtls_ssl_setup(&ssl, &conf);
    if (ret != 0) goto cleanup;

    // Set fuzz BIO
    {
        fuzz_bio_ctx bio_ctx = { data, size, 0 };
        mbedtls_ssl_set_bio(&ssl, &bio_ctx, fuzz_send, fuzz_recv, nullptr);

        // Try handshake — this exercises TLS record parsing, message dispatch,
        // extension parsing, etc. The handshake will fail (no real server),
        // but the parser should not crash or OOB.
        ret = mbedtls_ssl_handshake(&ssl);
        (void)ret;  // Expected to fail — we just care about no crash

        // If somehow handshake progressed, try to read
        if (ret == 0 || ret == MBEDTLS_ERR_SSL_WANT_READ) {
            unsigned char read_buf[4096];
            mbedtls_ssl_read(&ssl, read_buf, sizeof(read_buf));
        }
    }

cleanup:
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
}

int main(void) {
#ifdef __AFL_FUZZ_TESTCASE_LEN
    __AFL_INIT();
    unsigned char *buf = __AFL_FUZZ_TESTCASE_BUF;
    while (__AFL_LOOP(10000)) {
        int len = __AFL_FUZZ_TESTCASE_LEN;
        fuzz_one(buf, len);
    }
#else
    uint8_t buf[65536];
    ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    if (n > 0) {
        fuzz_one(buf, static_cast<size_t>(n));
    }
#endif
    return 0;
}
