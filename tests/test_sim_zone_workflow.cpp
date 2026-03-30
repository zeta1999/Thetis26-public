/// @file test_sim_zone_workflow.cpp
/// @brief End-to-end zone workflow simulation test (task 17).
///
/// Exercises the full zone pipeline without network or AI agent:
///   analysis_node report -> zone_from_snapshot validation -> zone_define
///   -> zone_manager evaluate -> detection hits -> record_cmd
///
/// Simulates the complete workflow that would normally involve:
///   1. Analysis node generates AI report from detection history
///   2. AI agent (or operator) produces zone definitions
///   3. Analysis node sends zone_define to sensor
///   4. Sensor evaluates detections against zones
///   5. Zone hits trigger recording commands

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "analysis_node.hpp"
#include "protocol.hpp"
#include "zone.hpp"
#include "motion_detect.hpp"

#include <cstring>
#include <string>
#include <vector>

using namespace demo;

// ── Helper: create a zone_suggestion as if from AI agent ──────────────────

static zone_suggestion make_zone(uint8_t id, uint8_t cls,
                                  std::vector<std::pair<uint16_t, uint16_t>> verts,
                                  float pre = 5.0f, float post = 3.0f) {
    zone_suggestion zs;
    zs.zone_id = id;
    zs.trigger_class = cls;
    zs.vertices = std::move(verts);
    zs.pre_seconds = pre;
    zs.post_seconds = post;
    return zs;
}

// ── AI report generation ─────────────────────────────────────────────────

TEST_CASE("zone_workflow: generate AI report format") {
    analysis_config cfg;
    analysis_node node(cfg);

    // Empty sensor — should produce valid JSON with active:false
    auto report = node.generate_ai_report(0);
    CHECK(report.find("\"sensor_id\": 0") != std::string::npos);
    CHECK(report.find("\"active\": false") != std::string::npos);

    // Invalid sensor
    CHECK(node.generate_ai_report(255) == "{}");
}

// ── Zone define -> wire -> deserialize -> zone_manager ───────────────────

TEST_CASE("zone_workflow: zone suggestion to wire to zone_manager") {
    // 1. Simulate AI agent output: entrance zone, trigger on person
    auto suggestion = make_zone(0, static_cast<uint8_t>(detect_class::person),
                                 {{100, 100}, {400, 100}, {400, 300}, {100, 300}},
                                 5.0f, 3.0f);

    // 2. Serialize zone_define as analysis_node would
    uint16_t vx[kMaxZoneVertices]{}, vy[kMaxZoneVertices]{};
    uint8_t n = static_cast<uint8_t>(
        std::min(suggestion.vertices.size(),
                 static_cast<std::size_t>(kMaxZoneVertices)));
    for (uint8_t i = 0; i < n; i++) {
        vx[i] = suggestion.vertices[i].first;
        vy[i] = suggestion.vertices[i].second;
    }

    uint8_t wire[kMaxDatagram]{};
    auto len = serialize_zone_define(wire, 0, 1, 1000,
                                      suggestion.zone_id,
                                      suggestion.trigger_class,
                                      vx, vy, n,
                                      static_cast<uint16_t>(suggestion.pre_seconds * 10),
                                      static_cast<uint16_t>(suggestion.post_seconds * 10));

    // 3. Sensor deserializes
    msg_header hdr{};
    REQUIRE(deserialize_header(wire, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::zone_define));

    zone_define_payload zp{};
    uint16_t vx_out[kMaxZoneVertices], vy_out[kMaxZoneVertices];
    REQUIRE(deserialize_zone_define(wire + kHeaderSize, hdr.payload_len,
                                     zp, vx_out, vy_out));

    // 4. Feed into zone_manager
    zone_manager zm;
    CHECK_FALSE(zm.has_zones());
    zm.define(zp, vx_out, vy_out);
    CHECK(zm.has_zones());

    // 5. Evaluate detections
    zone_hit hits[16];

    // Person at (200, 200) — inside zone
    detection_entry det_inside{};
    det_inside.class_id = static_cast<uint8_t>(detect_class::person);
    det_inside.confidence = 92;
    det_inside.cx = 200;
    det_inside.cy = 200;
    int n_hits = zm.evaluate(det_inside, hits, 16);
    CHECK(n_hits == 1);
    CHECK(hits[0].zone_id == 0);
    CHECK(hits[0].confidence == 92);

    // Person at (500, 500) — outside zone
    detection_entry det_outside{};
    det_outside.class_id = static_cast<uint8_t>(detect_class::person);
    det_outside.confidence = 88;
    det_outside.cx = 500;
    det_outside.cy = 500;
    n_hits = zm.evaluate(det_outside, hits, 16);
    CHECK(n_hits == 0);

    // Vehicle at (200, 200) — inside zone but wrong class
    detection_entry det_vehicle{};
    det_vehicle.class_id = static_cast<uint8_t>(detect_class::vehicle);
    det_vehicle.confidence = 80;
    det_vehicle.cx = 200;
    det_vehicle.cy = 200;
    n_hits = zm.evaluate(det_vehicle, hits, 16);
    CHECK(n_hits == 0);  // zone triggers on person, not vehicle
}

// ── Multi-zone evaluation ────────────────────────────────────────────────

TEST_CASE("zone_workflow: multi-zone with class filters") {
    zone_manager zm;

    // Zone 0: entrance (left side), triggers on person
    zone_define_payload zp0{};
    zp0.zone_id = 0;
    zp0.trigger_class = static_cast<uint8_t>(detect_class::person);
    zp0.num_vertices = 4;
    uint16_t z0_vx[] = {0, 200, 200, 0};
    uint16_t z0_vy[] = {0, 0, 400, 400};
    zm.define(zp0, z0_vx, z0_vy);

    // Zone 1: parking (bottom), triggers on vehicle
    zone_define_payload zp1{};
    zp1.zone_id = 1;
    zp1.trigger_class = static_cast<uint8_t>(detect_class::vehicle);
    zp1.num_vertices = 4;
    uint16_t z1_vx[] = {0, 640, 640, 0};
    uint16_t z1_vy[] = {300, 300, 480, 480};
    zm.define(zp1, z1_vx, z1_vy);

    // Zone 2: restricted (top-right), triggers on ANY
    zone_define_payload zp2{};
    zp2.zone_id = 2;
    zp2.trigger_class = 0xFF;  // any
    zp2.num_vertices = 4;
    uint16_t z2_vx[] = {400, 640, 640, 400};
    uint16_t z2_vy[] = {0, 0, 200, 200};
    zm.define(zp2, z2_vx, z2_vy);

    zone_hit hits[16];

    // Person at (100, 200): in zone 0 (entrance, person)
    detection_entry det1{};
    det1.class_id = static_cast<uint8_t>(detect_class::person);
    det1.confidence = 90;
    det1.cx = 100; det1.cy = 200;
    int n = zm.evaluate(det1, hits, 16);
    CHECK(n == 1);
    CHECK(hits[0].zone_id == 0);

    // Vehicle at (320, 400): in zone 1 (parking, vehicle)
    detection_entry det2{};
    det2.class_id = static_cast<uint8_t>(detect_class::vehicle);
    det2.confidence = 85;
    det2.cx = 320; det2.cy = 400;
    n = zm.evaluate(det2, hits, 16);
    CHECK(n == 1);
    CHECK(hits[0].zone_id == 1);

    // Person at (100, 350): in zone 0 (entrance) AND zone 1 (parking)
    // But zone 1 triggers on vehicle only → only zone 0 hit
    detection_entry det3{};
    det3.class_id = static_cast<uint8_t>(detect_class::person);
    det3.confidence = 88;
    det3.cx = 100; det3.cy = 350;
    n = zm.evaluate(det3, hits, 16);
    CHECK(n == 1);
    CHECK(hits[0].zone_id == 0);

    // Person at (500, 100): in zone 2 (restricted, any) only
    detection_entry det4{};
    det4.class_id = static_cast<uint8_t>(detect_class::person);
    det4.confidence = 75;
    det4.cx = 500; det4.cy = 100;
    n = zm.evaluate(det4, hits, 16);
    CHECK(n == 1);
    CHECK(hits[0].zone_id == 2);

    // Vehicle at (500, 100): also in zone 2 (any class triggers)
    detection_entry det5{};
    det5.class_id = static_cast<uint8_t>(detect_class::vehicle);
    det5.confidence = 80;
    det5.cx = 500; det5.cy = 100;
    n = zm.evaluate(det5, hits, 16);
    CHECK(n == 1);
    CHECK(hits[0].zone_id == 2);
}

// ── Zone clear ───────────────────────────────────────────────────────────

TEST_CASE("zone_workflow: zone clear single and all") {
    zone_manager zm;

    zone_define_payload zp0{};
    zp0.zone_id = 0;
    zp0.trigger_class = 0xFF;
    zp0.num_vertices = 4;
    uint16_t vx[] = {0, 100, 100, 0};
    uint16_t vy[] = {0, 0, 100, 100};
    zm.define(zp0, vx, vy);

    zone_define_payload zp1 = zp0;
    zp1.zone_id = 1;
    zm.define(zp1, vx, vy);

    CHECK(zm.has_zones());

    // Clear zone 0 only
    zm.clear(0);
    CHECK(zm.has_zones());  // zone 1 still active

    // Detection still hits zone 1
    detection_entry det{};
    det.class_id = 0;
    det.cx = 50; det.cy = 50;
    zone_hit hits[16];
    int n = zm.evaluate(det, hits, 16);
    CHECK(n == 1);
    CHECK(hits[0].zone_id == 1);

    // Clear all
    zm.clear(0xFF);
    CHECK_FALSE(zm.has_zones());
}

// ── Full workflow: detection -> zone hit -> record_cmd ────────────────────

TEST_CASE("zone_workflow: detection triggers record command") {
    // Setup: define zone with pre/post buffer timing
    zone_manager zm;

    zone_define_payload zp{};
    zp.zone_id = 0;
    zp.trigger_class = static_cast<uint8_t>(detect_class::person);
    zp.num_vertices = 4;
    zp.pre_seconds_x10 = 50;   // 5 seconds
    zp.post_seconds_x10 = 30;  // 3 seconds
    uint16_t vx[] = {100, 400, 400, 100};
    uint16_t vy[] = {100, 100, 300, 300};
    zm.define(zp, vx, vy);

    // Simulate detection inside zone
    detection_entry det{};
    det.class_id = static_cast<uint8_t>(detect_class::person);
    det.confidence = 91;
    det.cx = 250; det.cy = 200;
    det.w = 60; det.h = 120;

    zone_hit hits[16];
    int n = zm.evaluate(det, hits, 16);
    REQUIRE(n == 1);

    // Zone hit → generate record_cmd
    const auto& zone = zm.get(hits[0].zone_id);
    uint32_t current_seq = 500;
    uint32_t fps = 15;
    uint32_t pre_frames = (zone.pre_seconds_x10 / 10) * fps;   // 5s * 15 = 75
    uint32_t post_frames = (zone.post_seconds_x10 / 10) * fps;  // 3s * 15 = 45
    uint32_t pre_seq = current_seq > pre_frames ? current_seq - pre_frames : 1;
    uint32_t post_seq = current_seq + post_frames;

    // Serialize record_cmd
    uint8_t wire[kMaxDatagram]{};
    auto len = serialize_record_cmd(wire, 0, 1, 33000,
                                     hits[0].zone_id,
                                     hits[0].detect_class,
                                     hits[0].confidence,
                                     pre_seq, post_seq);

    // Verify
    msg_header hdr{};
    REQUIRE(deserialize_header(wire, len, hdr));
    record_cmd_payload rc{};
    REQUIRE(deserialize_record_cmd(wire + kHeaderSize, hdr.payload_len, rc));
    CHECK(rc.zone_id == 0);
    CHECK(rc.detect_cls == static_cast<uint8_t>(detect_class::person));
    CHECK(rc.confidence == 91);
    CHECK(rc.pre_seq == 425);   // 500 - 75
    CHECK(rc.post_seq == 545);  // 500 + 45
}

// ── Zone polygon: non-rectangular shapes ─────────────────────────────────

TEST_CASE("zone_workflow: triangular zone") {
    zone_manager zm;

    // Triangle: (100,400), (320,100), (540,400)
    zone_define_payload zp{};
    zp.zone_id = 0;
    zp.trigger_class = 0xFF;
    zp.num_vertices = 3;
    uint16_t vx[] = {100, 320, 540};
    uint16_t vy[] = {400, 100, 400};
    zm.define(zp, vx, vy);

    zone_hit hits[16];

    // Center (320, 300) — inside triangle
    detection_entry det1{};
    det1.class_id = 0;
    det1.cx = 320; det1.cy = 300;
    CHECK(zm.evaluate(det1, hits, 16) == 1);

    // Top-left (50, 50) — outside
    detection_entry det2{};
    det2.class_id = 0;
    det2.cx = 50; det2.cy = 50;
    CHECK(zm.evaluate(det2, hits, 16) == 0);

    // Bottom-left (50, 450) — outside
    detection_entry det3{};
    det3.class_id = 0;
    det3.cx = 50; det3.cy = 450;
    CHECK(zm.evaluate(det3, hits, 16) == 0);
}

// ── Zone workflow with motion-triggered snapshot request ──────────────────

TEST_CASE("zone_workflow: snapshot request-response handshake") {
    uint8_t wire[kMaxDatagram]{};

    // Analysis node wants a snapshot from sensor 0
    uint32_t req_id = 100;
    auto req_len = serialize_snapshot_request(wire, 0, 1, 5000, req_id, 85);

    msg_header req_hdr{};
    REQUIRE(deserialize_header(wire, req_len, req_hdr));
    snapshot_request_payload sp{};
    REQUIRE(deserialize_snapshot_request(wire + kHeaderSize, req_hdr.payload_len, sp));
    CHECK(sp.request_id == 100);
    CHECK(sp.max_quality == 85);

    // Sensor responds with frame metadata
    auto resp_len = serialize_snapshot_response(wire, 0, 2, 5100,
                                                 req_id, 640, 480, 45000);
    msg_header resp_hdr{};
    REQUIRE(deserialize_header(wire, resp_len, resp_hdr));
    snapshot_response_payload sr{};
    REQUIRE(deserialize_snapshot_response(wire + kHeaderSize, resp_hdr.payload_len, sr));
    CHECK(sr.request_id == req_id);
    CHECK(sr.frame_width == 640);
    CHECK(sr.frame_height == 480);
    CHECK(sr.total_bytes == 45000);

    // After receiving JPEG data, analysis would invoke zone_from_snapshot.py
    // to generate zone suggestions, then apply them via define_zone()
}

// ── Zone mask generation: polygon to pixel mask ──────────────────────────

TEST_CASE("zone_workflow: generate zone mask from polygon") {
    // Rectangle zone: (100,100)-(300,200) in 640x480 frame
    // Mapped to 16x12 analysis grid
    uint16_t vx[] = {100, 300, 300, 100};
    uint16_t vy[] = {100, 100, 200, 200};

    std::vector<uint8_t> mask(16 * 12, 0);
    motion_detect::generate_zone_mask(mask.data(), 16, 12,
                                       vx, vy, 4, /*zone_id=*/0,
                                       640, 480);

    // Count masked pixels
    int masked = 0;
    for (auto m : mask)
        if (m == 1) masked++;

    // Zone covers roughly (100-300)/640 × (100-200)/480 = 31% × 21% = ~6.5% of frame
    // On 16×12 grid = 192 pixels → ~12-13 masked
    CHECK(masked > 5);
    CHECK(masked < 30);

    // Pixel (3, 3) maps to (3*640/16, 3*480/12) = (120, 120) → inside zone
    CHECK(mask[3 * 16 + 3] == 1);

    // Pixel at (0, 0) maps to (0, 0) → outside zone
    CHECK(mask[0] == 0);

    // Pixel at (15, 11) maps to ~(600, 440) → outside zone
    CHECK(mask[11 * 16 + 15] == 0);
}
