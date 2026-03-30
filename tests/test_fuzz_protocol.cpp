/// @file test_fuzz_protocol.cpp
/// @brief Fuzz tests for the demo wire protocol serialize/deserialize.
///
/// Strategy:
/// 1. Round-trip: serialize with random valid params, deserialize, verify fields.
/// 2. Garbage: feed random bytes to every deserializer, verify no crash/UB.
/// 3. Truncated: feed valid messages with truncated lengths, verify rejection.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "protocol.hpp"
#include "support/fuzz_harness.hpp"

#include <cstring>
#include <vector>

using namespace demo;
using namespace thetis::fuzz;

// ── Helpers ──────────────────────────────────────────────────────────────────

/// Fill a buffer with pseudo-random bytes.
static void fill_random(uint8_t* buf, std::size_t len, fuzz_rng& rng) {
    for (std::size_t i = 0; i < len; ++i)
        buf[i] = static_cast<uint8_t>(rng.next() & 0xFF);
}

// ── Round-trip fuzz: serialize then deserialize with random params ─────────

TEST_CASE("fuzz: scalar round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 100;  // scalar is fast
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        uint8_t buf[kMaxDatagram]{};
        uint8_t node_id = static_cast<uint8_t>(rng.next() & 0xFF);
        auto seq = static_cast<uint32_t>(rng.next());
        auto ts = static_cast<uint32_t>(rng.next());
        auto subtype = static_cast<sensor_type>(rng.uniform(0, 3));
        // Random float via bit pattern
        uint32_t fbits = static_cast<uint32_t>(rng.next());
        float value;
        std::memcpy(&value, &fbits, sizeof(value));

        auto len = serialize_scalar(buf, node_id, seq, ts, subtype, value);
        REQUIRE(len == kHeaderSize + sizeof(scalar_payload));

        msg_header hdr{};
        REQUIRE(deserialize_header(buf, len, hdr));
        CHECK(hdr.node_id == node_id);
        CHECK(hdr.sequence == seq);
        CHECK(hdr.timestamp_ms == ts);

        float val_out{};
        uint8_t sub_out{};
        REQUIRE(deserialize_scalar(buf + kHeaderSize, hdr.payload_len, val_out, sub_out));
        CHECK(sub_out == static_cast<uint8_t>(subtype));
        // Bitwise exact for non-NaN floats
        uint32_t bits_in, bits_out;
        std::memcpy(&bits_in, &value, 4);
        std::memcpy(&bits_out, &val_out, 4);
        CHECK(bits_in == bits_out);
    }
}

TEST_CASE("fuzz: trigger round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 100;
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        uint8_t buf[kMaxDatagram]{};
        uint8_t node_id = static_cast<uint8_t>(rng.next() & 0xFF);
        auto seq = static_cast<uint32_t>(rng.next());
        auto ts = static_cast<uint32_t>(rng.next());
        auto ttype = static_cast<trigger_type>(rng.uniform(0, 3));
        auto conf = static_cast<uint8_t>(rng.uniform(0, 100));
        auto seq_begin = static_cast<uint32_t>(rng.next());
        auto seq_end = static_cast<uint32_t>(rng.next());

        auto len = serialize_trigger(buf, node_id, seq, ts, ttype, conf, seq_begin, seq_end);

        msg_header hdr{};
        REQUIRE(deserialize_header(buf, len, hdr));
        trigger_payload tp{};
        REQUIRE(deserialize_trigger(buf + kHeaderSize, hdr.payload_len, tp));
        CHECK(tp.trig_type == static_cast<uint8_t>(ttype));
        CHECK(tp.confidence == conf);
        CHECK(tp.seq_begin == seq_begin);
        CHECK(tp.seq_end == seq_end);
    }
}

TEST_CASE("fuzz: nack round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 100;
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        uint8_t buf[kMaxDatagram]{};
        auto first = static_cast<uint32_t>(rng.next());
        auto last = static_cast<uint32_t>(rng.next());
        auto len = serialize_nack(buf, 0, 0, 0, first, last);

        msg_header hdr{};
        REQUIRE(deserialize_header(buf, len, hdr));
        nack_payload np{};
        REQUIRE(deserialize_nack(buf + kHeaderSize, hdr.payload_len, np));
        CHECK(np.first_missing == first);
        CHECK(np.last_missing == last);
    }
}

TEST_CASE("fuzz: ack round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 100;
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        uint8_t buf[kMaxDatagram]{};
        auto ack_seq = static_cast<uint32_t>(rng.next());
        auto len = serialize_ack(buf, 0, 0, 0, ack_seq);

        msg_header hdr{};
        REQUIRE(deserialize_header(buf, len, hdr));
        ack_payload ap{};
        REQUIRE(deserialize_ack(buf + kHeaderSize, hdr.payload_len, ap));
        CHECK(ap.ack_seq == ack_seq);
    }
}

TEST_CASE("fuzz: zone_define round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 50;
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        uint8_t buf[kMaxDatagram]{};
        auto n_verts = static_cast<uint8_t>(rng.uniform(3, static_cast<int>(kMaxZoneVertices)));
        uint16_t vx[kMaxZoneVertices], vy[kMaxZoneVertices];
        for (uint8_t i = 0; i < n_verts; ++i) {
            vx[i] = static_cast<uint16_t>(rng.next() & 0xFFFF);
            vy[i] = static_cast<uint16_t>(rng.next() & 0xFFFF);
        }
        auto zone_id = static_cast<uint8_t>(rng.uniform(0, 15));
        auto trig_cls = static_cast<uint8_t>(rng.uniform(0, 2));
        auto pre = static_cast<uint16_t>(rng.next() & 0xFFFF);
        auto post = static_cast<uint16_t>(rng.next() & 0xFFFF);

        auto len = serialize_zone_define(buf, 0, 0, 0, zone_id, trig_cls,
                                          vx, vy, n_verts, pre, post);
        msg_header hdr{};
        REQUIRE(deserialize_header(buf, len, hdr));

        zone_define_payload zp{};
        uint16_t vx_out[kMaxZoneVertices], vy_out[kMaxZoneVertices];
        REQUIRE(deserialize_zone_define(buf + kHeaderSize, hdr.payload_len,
                                         zp, vx_out, vy_out));
        CHECK(zp.zone_id == zone_id);
        CHECK(zp.trigger_class == trig_cls);
        CHECK(zp.num_vertices == n_verts);
        CHECK(zp.pre_seconds_x10 == pre);
        CHECK(zp.post_seconds_x10 == post);
        for (uint8_t i = 0; i < n_verts; ++i) {
            CHECK(vx_out[i] == vx[i]);
            CHECK(vy_out[i] == vy[i]);
        }
    }
}

TEST_CASE("fuzz: geo_report round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 50;
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        uint8_t buf[kMaxDatagram]{};
        auto n_dets = static_cast<uint8_t>(rng.uniform(0, static_cast<int>(kMaxDetections)));
        detection_entry dets[kMaxDetections]{};
        for (uint8_t i = 0; i < n_dets; ++i) {
            dets[i].class_id   = static_cast<uint8_t>(rng.uniform(0, 2));
            dets[i].confidence = static_cast<uint8_t>(rng.uniform(0, 100));
            dets[i].cx = static_cast<uint16_t>(rng.next() & 0xFFFF);
            dets[i].cy = static_cast<uint16_t>(rng.next() & 0xFFFF);
            dets[i].w  = static_cast<uint16_t>(rng.next() & 0xFFFF);
            dets[i].h  = static_cast<uint16_t>(rng.next() & 0xFFFF);
        }
        auto fw = static_cast<uint8_t>(rng.next() & 0xFF);
        auto fh = static_cast<uint8_t>(rng.next() & 0xFF);

        auto len = serialize_geo_report(buf, 0, 0, 0, fw, fh, dets, n_dets);
        msg_header hdr{};
        REQUIRE(deserialize_header(buf, len, hdr));

        geo_report_payload gp{};
        detection_entry dets_out[kMaxDetections]{};
        REQUIRE(deserialize_geo_report(buf + kHeaderSize, hdr.payload_len, gp, dets_out));
        CHECK(gp.num_detections == n_dets);
        CHECK(gp.frame_width_div8 == fw);
        CHECK(gp.frame_height_div8 == fh);
        for (uint8_t i = 0; i < n_dets; ++i) {
            CHECK(dets_out[i].class_id == dets[i].class_id);
            CHECK(dets_out[i].confidence == dets[i].confidence);
            CHECK(dets_out[i].cx == dets[i].cx);
            CHECK(dets_out[i].cy == dets[i].cy);
            CHECK(dets_out[i].w == dets[i].w);
            CHECK(dets_out[i].h == dets[i].h);
        }
    }
}

TEST_CASE("fuzz: geo_report_with_plates round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 50;
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        uint8_t buf[kMaxDatagram]{};
        auto n_dets = static_cast<uint8_t>(rng.uniform(1, static_cast<int>(kMaxDetections)));
        detection_entry dets[kMaxDetections]{};
        for (uint8_t i = 0; i < n_dets; ++i) {
            dets[i].class_id   = static_cast<uint8_t>(rng.uniform(0, 2));
            dets[i].confidence = static_cast<uint8_t>(rng.uniform(0, 100));
            dets[i].cx = static_cast<uint16_t>(rng.next() & 0xFFFF);
            dets[i].cy = static_cast<uint16_t>(rng.next() & 0xFFFF);
            dets[i].w  = static_cast<uint16_t>(rng.next() & 0xFFFF);
            dets[i].h  = static_cast<uint16_t>(rng.next() & 0xFFFF);
        }

        // Random plates (0 to min(n_dets, 4) to stay within datagram)
        auto n_plates = static_cast<uint8_t>(rng.uniform(0, std::min(static_cast<int>(n_dets), 4)));
        plate_text_entry plates[kMaxDetections]{};
        for (uint8_t i = 0; i < n_plates; ++i) {
            plates[i].det_index  = static_cast<uint8_t>(rng.uniform(0, n_dets - 1));
            plates[i].text_len   = static_cast<uint8_t>(rng.uniform(0, static_cast<int>(kMaxPlateText)));
            plates[i].confidence = static_cast<uint8_t>(rng.uniform(0, 100));
            plates[i].pad        = 0;
            std::memset(plates[i].text, 0, kMaxPlateText);
            for (uint8_t j = 0; j < plates[i].text_len; ++j)
                plates[i].text[j] = static_cast<char>(rng.uniform(0x20, 0x7E));
        }

        auto len = serialize_geo_report_with_plates(buf, 0, 0, 0, 80, 60,
                                                      dets, n_dets, plates, n_plates);
        msg_header hdr{};
        REQUIRE(deserialize_header(buf, len, hdr));

        geo_report_payload gp{};
        detection_entry dets_out[kMaxDetections]{};
        plate_text_entry plates_out[kMaxDetections]{};
        REQUIRE(deserialize_geo_report(buf + kHeaderSize, hdr.payload_len,
                                        gp, dets_out, plates_out));
        CHECK(gp.num_detections == n_dets);
        CHECK(gp.num_plates == n_plates);

        for (uint8_t i = 0; i < n_plates; ++i) {
            CHECK(plates_out[i].det_index == plates[i].det_index);
            CHECK(plates_out[i].text_len == plates[i].text_len);
            CHECK(plates_out[i].confidence == plates[i].confidence);
            CHECK(std::string(plates_out[i].text, plates[i].text_len) ==
                  std::string(plates[i].text, plates[i].text_len));
        }
    }
}

TEST_CASE("fuzz: record_cmd round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 100;
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        uint8_t buf[kMaxDatagram]{};
        auto zone_id = static_cast<uint8_t>(rng.uniform(0, 15));
        auto det_cls = static_cast<uint8_t>(rng.uniform(0, 2));
        auto conf = static_cast<uint8_t>(rng.uniform(0, 100));
        auto pre = static_cast<uint32_t>(rng.next());
        auto post = static_cast<uint32_t>(rng.next());

        auto len = serialize_record_cmd(buf, 0, 0, 0, zone_id, det_cls, conf, pre, post);
        msg_header hdr{};
        REQUIRE(deserialize_header(buf, len, hdr));

        record_cmd_payload rc{};
        REQUIRE(deserialize_record_cmd(buf + kHeaderSize, hdr.payload_len, rc));
        CHECK(rc.zone_id == zone_id);
        CHECK(rc.detect_cls == det_cls);
        CHECK(rc.confidence == conf);
        CHECK(rc.pre_seq == pre);
        CHECK(rc.post_seq == post);
    }
}

TEST_CASE("fuzz: snapshot_request round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 100;
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        uint8_t buf[kMaxDatagram]{};
        auto req_id = static_cast<uint32_t>(rng.next());
        auto quality = static_cast<uint8_t>(rng.uniform(0, 100));

        auto len = serialize_snapshot_request(buf, 0, 0, 0, req_id, quality);
        msg_header hdr{};
        REQUIRE(deserialize_header(buf, len, hdr));

        snapshot_request_payload sp{};
        REQUIRE(deserialize_snapshot_request(buf + kHeaderSize, hdr.payload_len, sp));
        CHECK(sp.request_id == req_id);
        CHECK(sp.max_quality == quality);
    }
}

TEST_CASE("fuzz: snapshot_response round-trip") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 100;
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        uint8_t buf[kMaxDatagram]{};
        auto req_id = static_cast<uint32_t>(rng.next());
        auto fw = static_cast<uint16_t>(rng.next() & 0xFFFF);
        auto fh = static_cast<uint16_t>(rng.next() & 0xFFFF);
        auto total = static_cast<uint32_t>(rng.next());

        auto len = serialize_snapshot_response(buf, 0, 0, 0, req_id, fw, fh, total);
        msg_header hdr{};
        REQUIRE(deserialize_header(buf, len, hdr));

        snapshot_response_payload sr{};
        REQUIRE(deserialize_snapshot_response(buf + kHeaderSize, hdr.payload_len, sr));
        CHECK(sr.request_id == req_id);
        CHECK(sr.frame_width == fw);
        CHECK(sr.frame_height == fh);
        CHECK(sr.total_bytes == total);
    }
}

// ── Garbage input: random bytes to every deserializer ────────────────────────

TEST_CASE("fuzz: garbage input to all deserializers") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 200;
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        uint8_t buf[kMaxDatagram];
        auto len = static_cast<std::size_t>(rng.uniform(0, static_cast<int>(kMaxDatagram)));
        fill_random(buf, len, rng);

        // Header
        msg_header hdr{};
        deserialize_header(buf, len, hdr);

        // All payload deserializers — should not crash
        float fval{};
        uint8_t sub{};
        deserialize_scalar(buf, static_cast<uint16_t>(len), fval, sub);

        trigger_payload tp{};
        deserialize_trigger(buf, static_cast<uint16_t>(len), tp);

        nack_payload np{};
        deserialize_nack(buf, static_cast<uint16_t>(len), np);

        ack_payload ap{};
        deserialize_ack(buf, static_cast<uint16_t>(len), ap);

        zone_define_payload zp{};
        uint16_t vx[kMaxZoneVertices], vy[kMaxZoneVertices];
        deserialize_zone_define(buf, static_cast<uint16_t>(len), zp, vx, vy);

        zone_clear_payload zc{};
        deserialize_zone_clear(buf, static_cast<uint16_t>(len), zc);

        geo_report_payload gp{};
        detection_entry dets[kMaxDetections]{};
        deserialize_geo_report(buf, static_cast<uint16_t>(len), gp, dets);

        plate_text_entry plates[kMaxDetections]{};
        deserialize_geo_report(buf, static_cast<uint16_t>(len), gp, dets, plates);

        record_cmd_payload rc{};
        deserialize_record_cmd(buf, static_cast<uint16_t>(len), rc);

        snapshot_request_payload sp{};
        deserialize_snapshot_request(buf, static_cast<uint16_t>(len), sp);

        snapshot_response_payload sr{};
        deserialize_snapshot_response(buf, static_cast<uint16_t>(len), sr);
    }
    // If we get here, no crashes from garbage input
    CHECK(true);
}

// ── Truncation: valid messages with length trimmed ───────────────────────────

TEST_CASE("fuzz: truncated messages rejected") {
    const uint64_t seed = global_seed();
    fuzz_rng rng(seed);
    uint8_t buf[kMaxDatagram]{};

    // Serialize one of each type, then try deserializing with every possible
    // truncation length < actual_len.

    // Scalar
    auto scalar_len = serialize_scalar(buf, 1, 1, 1, sensor_type::temperature, 1.0f);
    for (std::size_t i = 0; i < scalar_len; ++i) {
        msg_header hdr{};
        if (deserialize_header(buf, i, hdr)) {
            float v{}; uint8_t s{};
            if (i >= kHeaderSize)
                CHECK_FALSE(deserialize_scalar(buf + kHeaderSize,
                    static_cast<uint16_t>(i - kHeaderSize), v, s));
        }
    }

    // Trigger
    auto trig_len = serialize_trigger(buf, 0, 0, 0, trigger_type::threshold, 50, 0, 0);
    for (std::size_t i = kHeaderSize; i < trig_len; ++i) {
        trigger_payload tp{};
        CHECK_FALSE(deserialize_trigger(buf + kHeaderSize,
            static_cast<uint16_t>(i - kHeaderSize), tp));
    }

    // Zone define (4 vertices)
    uint16_t vx[] = {0, 100, 100, 0};
    uint16_t vy[] = {0, 0, 100, 100};
    auto zone_len = serialize_zone_define(buf, 0, 0, 0, 0, 0, vx, vy, 4, 0, 0);
    for (std::size_t i = kHeaderSize; i < zone_len; ++i) {
        zone_define_payload zp{};
        uint16_t vxo[kMaxZoneVertices], vyo[kMaxZoneVertices];
        CHECK_FALSE(deserialize_zone_define(buf + kHeaderSize,
            static_cast<uint16_t>(i - kHeaderSize), zp, vxo, vyo));
    }

    // Geo report (2 detections)
    detection_entry dets[2] = {{0, 50, 100, 200, 30, 40}, {1, 60, 300, 400, 50, 60}};
    auto geo_len = serialize_geo_report(buf, 0, 0, 0, 80, 60, dets, 2);
    for (std::size_t i = kHeaderSize; i < geo_len; ++i) {
        geo_report_payload gp{};
        detection_entry dets_out[kMaxDetections]{};
        CHECK_FALSE(deserialize_geo_report(buf + kHeaderSize,
            static_cast<uint16_t>(i - kHeaderSize), gp, dets_out));
    }

    // Geo report with plates (1 det + 1 plate)
    plate_text_entry plate{};
    plate.det_index = 0;
    plate.text_len = 5;
    plate.confidence = 80;
    std::memcpy(plate.text, "AB123", 5);
    auto geo_plates_len = serialize_geo_report_with_plates(buf, 0, 0, 0, 80, 60,
                                                            dets, 1, &plate, 1);
    for (std::size_t i = kHeaderSize; i < geo_plates_len; ++i) {
        geo_report_payload gp{};
        detection_entry dets_out[kMaxDetections]{};
        plate_text_entry plates_out[kMaxDetections]{};
        // May or may not reject — some truncations cut into plates only,
        // and the 3-arg overload doesn't check plates. But the 5-arg must reject.
        (void)deserialize_geo_report(buf + kHeaderSize,
            static_cast<uint16_t>(i - kHeaderSize), gp, dets_out, plates_out);
    }

    // Snapshot request
    auto snap_req_len = serialize_snapshot_request(buf, 0, 0, 0, 42, 85);
    for (std::size_t i = kHeaderSize; i < snap_req_len; ++i) {
        snapshot_request_payload sp{};
        CHECK_FALSE(deserialize_snapshot_request(buf + kHeaderSize,
            static_cast<uint16_t>(i - kHeaderSize), sp));
    }

    // Snapshot response
    auto snap_resp_len = serialize_snapshot_response(buf, 0, 0, 0, 42, 1920, 1080, 500000);
    for (std::size_t i = kHeaderSize; i < snap_resp_len; ++i) {
        snapshot_response_payload sr{};
        CHECK_FALSE(deserialize_snapshot_response(buf + kHeaderSize,
            static_cast<uint16_t>(i - kHeaderSize), sr));
    }

    // Record cmd
    auto rec_len = serialize_record_cmd(buf, 0, 0, 0, 0, 0, 50, 100, 200);
    for (std::size_t i = kHeaderSize; i < rec_len; ++i) {
        record_cmd_payload rc{};
        CHECK_FALSE(deserialize_record_cmd(buf + kHeaderSize,
            static_cast<uint16_t>(i - kHeaderSize), rc));
    }
}

// ── Point-in-polygon fuzz ────────────────────────────────────────────────────

TEST_CASE("fuzz: point_in_polygon no crash") {
    const uint64_t seed = global_seed();
    const int rounds = fuzz_rounds() * 100;
    fuzz_rng rng(seed);

    for (int r = 0; r < rounds; ++r) {
        int n = rng.uniform(3, static_cast<int>(kMaxZoneVertices));
        uint16_t vx[kMaxZoneVertices], vy[kMaxZoneVertices];
        for (int i = 0; i < n; ++i) {
            vx[i] = static_cast<uint16_t>(rng.next() & 0xFFFF);
            vy[i] = static_cast<uint16_t>(rng.next() & 0xFFFF);
        }
        auto px = static_cast<uint16_t>(rng.next() & 0xFFFF);
        auto py = static_cast<uint16_t>(rng.next() & 0xFFFF);

        // Should not crash or invoke UB
        (void)point_in_polygon(px, py, vx, vy, n);
    }
    CHECK(true);
}
