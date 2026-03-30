#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "thetis/net/ws_frame.hpp"
#include "thetis/net/url.hpp"
#include "thetis/net/http_client.hpp"

#include <cstring>
#include <vector>

using namespace thetis::net;

// ─── URL parsing ────────────────────────────────────────────────────

TEST_CASE("parse wss URL") {
    auto u = parse_url("wss://stream.binance.com:9443/ws/btcusdt@depth");
    CHECK(u.scheme == "wss");
    CHECK(u.host == "stream.binance.com");
    CHECK(u.port == 9443);
    CHECK(u.path == "/ws/btcusdt@depth");
    CHECK(u.tls == true);
    CHECK(u.effective_port() == 9443);
}

TEST_CASE("parse ws URL no port") {
    auto u = parse_url("ws://echo.websocket.org/");
    CHECK(u.scheme == "ws");
    CHECK(u.host == "echo.websocket.org");
    CHECK(u.port == 0);
    CHECK(u.path == "/");
    CHECK(u.tls == false);
    CHECK(u.effective_port() == 80);
}

TEST_CASE("parse wss URL no path") {
    auto u = parse_url("wss://ws.kraken.com");
    CHECK(u.scheme == "wss");
    CHECK(u.host == "ws.kraken.com");
    CHECK(u.port == 0);
    CHECK(u.path == "/");
    CHECK(u.tls == true);
    CHECK(u.effective_port() == 443);
}

TEST_CASE("parse https URL") {
    auto u = parse_url("https://api.binance.com/api/v3/ticker");
    CHECK(u.scheme == "https");
    CHECK(u.host == "api.binance.com");
    CHECK(u.tls == true);
    CHECK(u.path == "/api/v3/ticker");
}

TEST_CASE("parse invalid URL") {
    auto u = parse_url("ftp://example.com");
    CHECK(u.scheme == "");
}

// ─── WebSocket frame encode/decode ──────────────────────────────────

TEST_CASE("ws_frame encode small text unmasked") {
    const char* msg = "Hello";
    uint8_t buf[128];
    std::size_t n = ws_encode_frame(buf, sizeof(buf),
                                     ws_opcode::text, msg, 5, false);
    CHECK(n == 7);  // 2 header + 5 payload
    CHECK(buf[0] == 0x81);  // FIN + text
    CHECK(buf[1] == 0x05);  // no mask + len=5
    CHECK(std::memcmp(buf + 2, "Hello", 5) == 0);
}

TEST_CASE("ws_frame encode small text masked") {
    const char* msg = "Hi";
    uint8_t mask[4] = {0x37, 0xFA, 0x21, 0x3D};
    uint8_t buf[128];
    std::size_t n = ws_encode_frame(buf, sizeof(buf),
                                     ws_opcode::text, msg, 2, true, mask);
    CHECK(n == 8);  // 2 header + 4 mask + 2 payload
    CHECK(buf[0] == 0x81);       // FIN + text
    CHECK((buf[1] & 0x80) != 0); // mask bit set
    CHECK((buf[1] & 0x7F) == 2); // payload len

    // Verify masking
    uint8_t expected_payload[2] = {
        static_cast<uint8_t>('H' ^ mask[0]),
        static_cast<uint8_t>('i' ^ mask[1])
    };
    CHECK(buf[6] == expected_payload[0]);
    CHECK(buf[7] == expected_payload[1]);
}

TEST_CASE("ws_frame encode medium payload (126 bytes)") {
    std::vector<uint8_t> payload(200, 'X');
    uint8_t buf[512];
    std::size_t n = ws_encode_frame(buf, sizeof(buf),
                                     ws_opcode::binary, payload.data(),
                                     payload.size(), false);
    CHECK(n == 4 + 200);  // 2 + 2 (extended len) + 200
    CHECK(buf[0] == 0x82);  // FIN + binary
    CHECK((buf[1] & 0x7F) == 126);
    CHECK(buf[2] == 0);     // 200 >> 8
    CHECK(buf[3] == 200);   // 200 & 0xFF
}

TEST_CASE("ws_frame parse header") {
    // Build a frame to parse
    const char* msg = "test";
    uint8_t buf[128];
    std::size_t n = ws_encode_frame(buf, sizeof(buf),
                                     ws_opcode::text, msg, 4, false);
    REQUIRE(n == 6);

    ws_frame_header hdr;
    std::size_t parsed = ws_parse_header(buf, n, hdr);
    CHECK(parsed == 2);
    CHECK(hdr.fin == true);
    CHECK(hdr.opcode == ws_opcode::text);
    CHECK(hdr.masked == false);
    CHECK(hdr.payload_len == 4);
}

TEST_CASE("ws_frame parse masked header") {
    uint8_t mask[4] = {0x12, 0x34, 0x56, 0x78};
    uint8_t buf[128];
    std::size_t n = ws_encode_frame(buf, sizeof(buf),
                                     ws_opcode::text, "AB", 2, true, mask);
    REQUIRE(n == 8);

    ws_frame_header hdr;
    std::size_t parsed = ws_parse_header(buf, n, hdr);
    CHECK(parsed == 6);  // 2 + 4 mask
    CHECK(hdr.masked == true);
    CHECK(hdr.payload_len == 2);
    CHECK(std::memcmp(hdr.mask_key, mask, 4) == 0);
}

TEST_CASE("ws_frame parse incomplete") {
    uint8_t buf[1] = {0x81};
    ws_frame_header hdr;
    CHECK(ws_parse_header(buf, 1, hdr) == 0);
}

TEST_CASE("ws_mask round-trip") {
    uint8_t data[] = "Hello, WebSocket!";
    std::size_t len = std::strlen(reinterpret_cast<char*>(data));
    uint8_t original[32];
    std::memcpy(original, data, len);

    uint8_t mask[4] = {0xAB, 0xCD, 0xEF, 0x01};

    ws_mask_payload(data, len, mask);
    // Data should be different now
    CHECK(std::memcmp(data, original, len) != 0);

    // Unmask
    ws_mask_payload(data, len, mask);
    CHECK(std::memcmp(data, original, len) == 0);
}

TEST_CASE("ws_frame_size") {
    CHECK(ws_frame_size(0, false) == 2);
    CHECK(ws_frame_size(0, true) == 6);
    CHECK(ws_frame_size(125, false) == 127);
    CHECK(ws_frame_size(126, false) == 130);  // 4 + 126
    CHECK(ws_frame_size(65535, false) == 65539);
    CHECK(ws_frame_size(65536, false) == 65546);  // 10 + 65536
}

TEST_CASE("ws_frame encode control frame (ping)") {
    uint8_t buf[32];
    std::size_t n = ws_encode_frame(buf, sizeof(buf),
                                     ws_opcode::ping, nullptr, 0, false);
    CHECK(n == 2);
    CHECK(buf[0] == 0x89);  // FIN + ping
    CHECK(buf[1] == 0x00);
}

TEST_CASE("ws_frame encode pong with payload") {
    const char* payload = "ping-data";
    uint8_t buf[32];
    std::size_t n = ws_encode_frame(buf, sizeof(buf),
                                     ws_opcode::pong, payload, 9, false);
    CHECK(n == 11);
    CHECK(buf[0] == 0x8A);  // FIN + pong
    CHECK(buf[1] == 9);
    CHECK(std::memcmp(buf + 2, payload, 9) == 0);
}

// ─── WebSocket fragmentation (RFC 6455 §5.4) ───────────────────────

TEST_CASE("ws_frame encode with fin=false (fragmented)") {
    const char* msg = "Hello";
    uint8_t buf[128];
    std::size_t n = ws_encode_frame(buf, sizeof(buf),
                                     ws_opcode::text, msg, 5, false,
                                     nullptr, false);
    CHECK(n == 7);
    CHECK(buf[0] == 0x01);  // NO FIN + text opcode
    CHECK((buf[0] & 0x80) == 0);  // FIN bit not set
}

TEST_CASE("ws_frame encode continuation frame") {
    const char* msg = "World";
    uint8_t buf[128];
    // Continuation frame with FIN
    std::size_t n = ws_encode_frame(buf, sizeof(buf),
                                     ws_opcode::continuation, msg, 5, false,
                                     nullptr, true);
    CHECK(n == 7);
    CHECK(buf[0] == 0x80);  // FIN + continuation opcode (0x0)
    CHECK((buf[0] & 0x80) != 0);  // FIN bit set
    CHECK((buf[0] & 0x0F) == 0);  // continuation opcode
}

TEST_CASE("ws_frame fragmented round-trip") {
    // Simulate: first fragment (text, fin=false) + final fragment (continuation, fin=true)
    uint8_t buf1[128], buf2[128];

    const char* part1 = "Hello, ";
    const char* part2 = "World!";

    // First fragment
    std::size_t n1 = ws_encode_frame(buf1, sizeof(buf1),
                                      ws_opcode::text, part1, 7,
                                      false, nullptr, false);
    REQUIRE(n1 > 0);

    // Parse it back
    ws_frame_header hdr1;
    std::size_t h1 = ws_parse_header(buf1, n1, hdr1);
    CHECK(hdr1.fin == false);
    CHECK(hdr1.opcode == ws_opcode::text);
    CHECK(hdr1.payload_len == 7);

    // Final fragment
    std::size_t n2 = ws_encode_frame(buf2, sizeof(buf2),
                                      ws_opcode::continuation, part2, 6,
                                      false, nullptr, true);
    REQUIRE(n2 > 0);

    // Parse it back
    ws_frame_header hdr2;
    std::size_t h2 = ws_parse_header(buf2, n2, hdr2);
    CHECK(hdr2.fin == true);
    CHECK(hdr2.opcode == ws_opcode::continuation);
    CHECK(hdr2.payload_len == 6);

    // Reassemble
    std::vector<uint8_t> reassembled;
    reassembled.insert(reassembled.end(), buf1 + h1, buf1 + h1 + 7);
    reassembled.insert(reassembled.end(), buf2 + h2, buf2 + h2 + 6);
    CHECK(std::string(reassembled.begin(), reassembled.end()) == "Hello, World!");
}

// ─── HTTP WebSocket upgrade handshake ───────────────────────────────

TEST_CASE("build ws upgrade request") {
    uint8_t key[16] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                        0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10};
    auto [req, ws_key] = build_ws_upgrade_request(
        "stream.binance.com:9443", "/ws/btcusdt", key);

    CHECK(req.find("GET /ws/btcusdt HTTP/1.1\r\n") != std::string::npos);
    CHECK(req.find("Host: stream.binance.com:9443\r\n") != std::string::npos);
    CHECK(req.find("Upgrade: websocket\r\n") != std::string::npos);
    CHECK(req.find("Connection: Upgrade\r\n") != std::string::npos);
    CHECK(req.find("Sec-WebSocket-Key: " + ws_key + "\r\n") != std::string::npos);
    CHECK(req.find("Sec-WebSocket-Version: 13\r\n") != std::string::npos);
    CHECK(req.find("\r\n\r\n") != std::string::npos);
    CHECK(!ws_key.empty());
}

TEST_CASE("has_complete_headers") {
    CHECK(!has_complete_headers("HTTP", 4));
    CHECK(!has_complete_headers("HTTP/1.1 101\r\n", 14));
    CHECK(has_complete_headers("HTTP/1.1 101\r\n\r\n", 17));
}

TEST_CASE("validate ws upgrade response - RFC 6455 example") {
    // Use a known Sec-WebSocket-Key and compute the expected Accept
    // Key: "dGhlIHNhbXBsZSBub25jZQ==" (from RFC 6455 example)
    std::string ws_key = "dGhlIHNhbXBsZSBub25jZQ==";

    // Expected Accept: "s3pPLMBiTxaQ9kYGzzhZRbK+xOo="
    std::string response =
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n"
        "\r\n";

    auto result = validate_ws_upgrade_response(
        response.c_str(), response.size(), ws_key);
    CHECK(result.success);
    CHECK(result.status_code == 101);
}

TEST_CASE("validate ws upgrade response - wrong status") {
    std::string ws_key = "test";
    std::string response = "HTTP/1.1 200 OK\r\n\r\n";
    auto result = validate_ws_upgrade_response(
        response.c_str(), response.size(), ws_key);
    CHECK(!result.success);
    CHECK(result.status_code == 200);
}
