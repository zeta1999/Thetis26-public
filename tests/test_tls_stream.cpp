#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "thetis/net/tls_context.hpp"
#include "thetis/net/tls_stream.hpp"
#include "thetis/crypto/sha256.hpp"
#include "thetis/crypto/base64.hpp"
#include "thetis/crypto/hex.hpp"

using namespace thetis::net;
using namespace thetis::crypto;

// ─── TLS context ────────────────────────────────────────────────────

TEST_CASE("tls_context creation") {
    tls_context ctx;
    CHECK(ctx.valid());
}

TEST_CASE("tls_context load system CAs") {
    tls_context ctx;
    REQUIRE(ctx.valid());
    // May fail in containers without CA certificates installed
    bool loaded = ctx.load_system_cas();
    MESSAGE("System CA loaded: " << (loaded ? "yes" : "no (expected in minimal containers)"));
}

// ─── SHA-256 + HMAC ─────────────────────────────────────────────────

TEST_CASE("sha256 known vector") {
    // SHA-256("") = e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855
    auto h = sha256("", 0);
    auto hex = hex_encode(h.data(), h.size());
    CHECK(hex == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST_CASE("sha256 hello") {
    const char* msg = "hello";
    auto h = sha256(msg, 5);
    auto hex = hex_encode(h.data(), h.size());
    CHECK(hex == "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824");
}

TEST_CASE("hmac_sha256 known vector") {
    // HMAC-SHA256(key="key", data="The quick brown fox jumps over the lazy dog")
    const char* key = "key";
    const char* data = "The quick brown fox jumps over the lazy dog";
    auto h = hmac_sha256(key, 3, data, std::strlen(data));
    auto hex = hex_encode(h.data(), h.size());
    CHECK(hex == "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8");
}

// ─── Base64 ─────────────────────────────────────────────────────────

TEST_CASE("base64 encode") {
    CHECK(base64_encode("hello", 5) == "aGVsbG8=");
    CHECK(base64_encode("", 0) == "");
    CHECK(base64_encode("a", 1) == "YQ==");
    CHECK(base64_encode("ab", 2) == "YWI=");
    CHECK(base64_encode("abc", 3) == "YWJj");
}

TEST_CASE("base64 decode") {
    CHECK(base64_decode("aGVsbG8=", 8) == "hello");
    CHECK(base64_decode("YQ==", 4) == "a");
    CHECK(base64_decode("YWJj", 4) == "abc");
}

TEST_CASE("base64 round-trip") {
    const char* data = "TLS WebSocket test data 1234!@#$";
    auto encoded = base64_encode(data, std::strlen(data));
    auto decoded = base64_decode(encoded.c_str(), encoded.size());
    CHECK(decoded == data);
}

// ─── Hex ────────────────────────────────────────────────────────────

TEST_CASE("hex encode") {
    const uint8_t data[] = {0xDE, 0xAD, 0xBE, 0xEF};
    CHECK(hex_encode(data, 4) == "deadbeef");
    CHECK(hex_encode(nullptr, 0) == "");
}

TEST_CASE("hex decode") {
    auto result = hex_decode("deadbeef", 8);
    REQUIRE(result.size() == 4);
    CHECK(static_cast<uint8_t>(result[0]) == 0xDE);
    CHECK(static_cast<uint8_t>(result[1]) == 0xAD);
    CHECK(static_cast<uint8_t>(result[2]) == 0xBE);
    CHECK(static_cast<uint8_t>(result[3]) == 0xEF);
}

TEST_CASE("hex decode invalid") {
    CHECK(hex_decode("xyz", 3) == "");     // odd length
    CHECK(hex_decode("zz", 2) == "");       // invalid chars
}

TEST_CASE("hex round-trip") {
    const uint8_t data[] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
    auto encoded = hex_encode(data, 8);
    auto decoded = hex_decode(encoded.c_str(), encoded.size());
    REQUIRE(decoded.size() == 8);
    CHECK(std::memcmp(decoded.data(), data, 8) == 0);
}
