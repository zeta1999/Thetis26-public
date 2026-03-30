/// @file test_fuzz_ws_frame.cpp
/// @brief Fuzz tests for WebSocket frame encode/decode (RFC 6455).
///
/// Strategy:
/// 1. Round-trip: encode with random params, parse header, verify fields match.
/// 2. Garbage: feed random bytes to ws_parse_header, verify no crash/UB.
/// 3. Mask round-trip: mask then unmask, verify data restored.
/// 4. Fragmentation: encode multi-fragment messages, reassemble, verify.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "thetis/net/ws_frame.hpp"
#include "support/fuzz_harness.hpp"

#include <cstring>
#include <vector>

using namespace thetis::net;
using namespace thetis::fuzz;

// ── Helpers ────────────────────────────────────────────────────────────

static void fill_random(uint8_t* buf, std::size_t len, fuzz_rng& rng) {
    for (std::size_t i = 0; i < len; ++i)
        buf[i] = static_cast<uint8_t>(rng.next() & 0xFF);
}

static ws_opcode random_opcode(fuzz_rng& rng) {
    int r = rng.uniform(0, 5);
    switch (r) {
        case 0: return ws_opcode::continuation;
        case 1: return ws_opcode::text;
        case 2: return ws_opcode::binary;
        case 3: return ws_opcode::close;
        case 4: return ws_opcode::ping;
        case 5: return ws_opcode::pong;
        default: return ws_opcode::text;
    }
}

// ── Round-trip fuzz ────────────────────────────────────────────────────

TEST_CASE("fuzz: ws_frame encode/parse round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 1000;
    fuzz_rng rng(seed);

    std::printf("  [fuzz ws_frame round-trip] seed=0x%llx rounds=%d\n",
                static_cast<unsigned long long>(seed), rounds);

    uint8_t buf[65536 + 14];  // Max payload + max header
    uint8_t payload[65536];

    for (int r = 0; r < rounds; ++r) {
        // Random payload length: 0..65535
        std::size_t payload_len = static_cast<std::size_t>(rng.uniform(0, 65535));
        fill_random(payload, payload_len, rng);

        bool masked = (rng.next() & 1) != 0;
        bool fin = (rng.next() & 1) != 0;
        ws_opcode opcode = random_opcode(rng);

        uint8_t mask_key[4];
        fill_random(mask_key, 4, rng);

        std::size_t frame_size = ws_frame_size(payload_len, masked);
        REQUIRE(frame_size <= sizeof(buf));

        std::size_t n = ws_encode_frame(buf, sizeof(buf), opcode,
                                         payload, payload_len, masked,
                                         mask_key, fin);
        REQUIRE(n == frame_size);
        REQUIRE(n > 0);

        // Parse header back
        ws_frame_header hdr{};
        std::size_t h = ws_parse_header(buf, n, hdr);
        REQUIRE(h > 0);

        CHECK(hdr.fin == fin);
        CHECK(hdr.opcode == opcode);
        CHECK(hdr.masked == masked);
        CHECK(hdr.payload_len == payload_len);

        if (masked) {
            CHECK(std::memcmp(hdr.mask_key, mask_key, 4) == 0);

            // Unmask the payload and verify it matches original
            uint8_t* frame_payload = buf + h;
            ws_mask_payload(frame_payload, payload_len, mask_key);
            CHECK(std::memcmp(frame_payload, payload, payload_len) == 0);
        } else {
            // Unmasked: payload should be verbatim
            CHECK(std::memcmp(buf + h, payload, payload_len) == 0);
        }
    }
}

// ── Garbage input fuzz ─────────────────────────────────────────────────

TEST_CASE("fuzz: ws_parse_header garbage input") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 10000;
    fuzz_rng rng(seed);

    std::printf("  [fuzz ws_parse_header garbage] seed=0x%llx rounds=%d\n",
                static_cast<unsigned long long>(seed), rounds);

    for (int r = 0; r < rounds; ++r) {
        // Random length 0..64
        std::size_t len = static_cast<std::size_t>(rng.uniform(0, 64));
        uint8_t buf[64];
        fill_random(buf, len, rng);

        ws_frame_header hdr{};

        // Must not crash. Return 0 (incomplete) or valid header size.
        std::size_t h = ws_parse_header(buf, len, hdr);
        CHECK(h <= len);

        if (h > 0) {
            // If parse succeeded, header_size must equal h
            CHECK(hdr.header_size == h);
            // payload_len is whatever the random bytes encoded
            // but h + payload_len should be the expected frame size
        }
    }
}

// ── Mask round-trip fuzz ───────────────────────────────────────────────

TEST_CASE("fuzz: ws_mask_payload round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 1000;
    fuzz_rng rng(seed);

    std::printf("  [fuzz ws_mask round-trip] seed=0x%llx rounds=%d\n",
                static_cast<unsigned long long>(seed), rounds);

    uint8_t data[4096];
    uint8_t original[4096];

    for (int r = 0; r < rounds; ++r) {
        std::size_t len = static_cast<std::size_t>(rng.uniform(0, 4096));
        fill_random(data, len, rng);
        std::memcpy(original, data, len);

        uint8_t mask[4];
        fill_random(mask, 4, rng);

        // Mask
        ws_mask_payload(data, len, mask);

        // If mask is not all-zero, data should differ (probabilistically)
        // But mask could be all-zero, so we just verify round-trip.

        // Unmask
        ws_mask_payload(data, len, mask);

        CHECK(std::memcmp(data, original, len) == 0);
    }
}

// ── Fragmentation fuzz ─────────────────────────────────────────────────

TEST_CASE("fuzz: ws_frame fragmented encode/reassemble") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 100;
    fuzz_rng rng(seed);

    std::printf("  [fuzz ws_frame fragmentation] seed=0x%llx rounds=%d\n",
                static_cast<unsigned long long>(seed), rounds);

    uint8_t message[8192];
    uint8_t frame_buf[8192 + 14];

    for (int r = 0; r < rounds; ++r) {
        std::size_t msg_len = static_cast<std::size_t>(rng.uniform(1, 8192));
        fill_random(message, msg_len, rng);

        // Fragment into random chunk sizes
        std::vector<uint8_t> reassembled;
        std::size_t offset = 0;
        while (offset < msg_len) {
            std::size_t remaining = msg_len - offset;
            std::size_t chunk = static_cast<std::size_t>(
                rng.uniform(1, static_cast<int>(remaining > 2048 ? 2048 : remaining)));

            bool is_first = (offset == 0);
            bool is_last = (offset + chunk >= msg_len);
            ws_opcode op = is_first ? ws_opcode::text : ws_opcode::continuation;

            std::size_t n = ws_encode_frame(frame_buf, sizeof(frame_buf),
                                             op, message + offset, chunk,
                                             false, nullptr, is_last);
            REQUIRE(n > 0);

            // Parse header
            ws_frame_header hdr{};
            std::size_t h = ws_parse_header(frame_buf, n, hdr);
            REQUIRE(h > 0);

            CHECK(hdr.fin == is_last);
            CHECK(hdr.payload_len == chunk);
            if (is_first) {
                CHECK(hdr.opcode == ws_opcode::text);
            } else {
                CHECK(hdr.opcode == ws_opcode::continuation);
            }

            // Append payload to reassembly buffer
            reassembled.insert(reassembled.end(),
                               frame_buf + h, frame_buf + h + chunk);

            offset += chunk;
        }

        // Verify reassembled message matches original
        REQUIRE(reassembled.size() == msg_len);
        CHECK(std::memcmp(reassembled.data(), message, msg_len) == 0);
    }
}

// ── ws_frame_size consistency ──────────────────────────────────────────

TEST_CASE("fuzz: ws_frame_size matches encode") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 1000;
    fuzz_rng rng(seed);

    std::printf("  [fuzz ws_frame_size] seed=0x%llx rounds=%d\n",
                static_cast<unsigned long long>(seed), rounds);

    uint8_t buf[65536 + 14];

    for (int r = 0; r < rounds; ++r) {
        std::size_t payload_len = static_cast<std::size_t>(rng.uniform(0, 65535));
        bool masked = (rng.next() & 1) != 0;

        std::size_t predicted = ws_frame_size(payload_len, masked);

        // Use separate source buffer to avoid overlapping memcpy
        uint8_t src_payload[65536];
        uint8_t mask[4] = {0x11, 0x22, 0x33, 0x44};
        std::size_t actual = ws_encode_frame(buf, sizeof(buf),
                                              ws_opcode::binary,
                                              src_payload, payload_len,
                                              masked, mask, true);

        CHECK(actual == predicted);
    }
}
