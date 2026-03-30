/// @file test_integration.cpp
/// @brief Desktop integration test: sensor -> decision -> analysis pipeline.
///
/// Exercises the full protocol flow using in-process serialize/deserialize
/// without actual network sockets. Validates that:
/// - Sensor data round-trips through the protocol correctly
/// - Geo reports with detections and plates encode/decode properly
/// - Snapshot request/response handshake works
/// - Analysis node generates valid reports from detection data
/// - Motion detection fires on frame changes

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "protocol.hpp"
#include "motion_detect.hpp"
#include "video_buffer.hpp"
#include "analysis_node.hpp"

#include <cstring>
#include <string>
#include <vector>

using namespace demo;

// ── Full pipeline: sensor reading -> protocol -> decode -> verify ────────────

TEST_CASE("integration: scalar sensor pipeline") {
    // Simulate: sensor captures temp, serializes, sends, receiver deserializes
    uint8_t wire[kMaxDatagram]{};
    float temp = 23.7f;
    auto len = serialize_scalar(wire, /*node_id=*/0, /*seq=*/1, /*ts=*/1000,
                                 sensor_type::temperature, temp);

    // "Received" at decision node
    msg_header hdr{};
    REQUIRE(deserialize_header(wire, len, hdr));
    CHECK(hdr.node_id == 0);
    CHECK(hdr.sequence == 1);

    float val_out{};
    uint8_t sub_out{};
    REQUIRE(deserialize_scalar(wire + kHeaderSize, hdr.payload_len, val_out, sub_out));
    CHECK(val_out == doctest::Approx(23.7f));
    CHECK(sub_out == static_cast<uint8_t>(sensor_type::temperature));
}

// ── Detection pipeline: geo_report with plates ──────────────────────────────

TEST_CASE("integration: detection pipeline with plates") {
    uint8_t wire[kMaxDatagram]{};

    // Sensor detects a person and a vehicle with plate
    detection_entry dets[2];
    dets[0] = {static_cast<uint8_t>(detect_class::person), 92, 320, 240, 60, 120};
    dets[1] = {static_cast<uint8_t>(detect_class::vehicle), 85, 500, 400, 200, 100};

    plate_text_entry plates[1];
    plates[0].det_index = 1;  // plate belongs to the vehicle
    plates[0].text_len = 7;
    plates[0].confidence = 88;
    plates[0].pad = 0;
    std::memset(plates[0].text, 0, kMaxPlateText);
    std::memcpy(plates[0].text, "ABC1234", 7);

    auto len = serialize_geo_report_with_plates(wire, /*node_id=*/0, /*seq=*/10,
                                                  /*ts=*/5000, 80, 60,
                                                  dets, 2, plates, 1);

    // Receive at analysis node
    msg_header hdr{};
    REQUIRE(deserialize_header(wire, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::geo_report));

    geo_report_payload gp{};
    detection_entry dets_out[kMaxDetections];
    plate_text_entry plates_out[kMaxDetections];
    REQUIRE(deserialize_geo_report(wire + kHeaderSize, hdr.payload_len,
                                    gp, dets_out, plates_out));

    CHECK(gp.num_detections == 2);
    CHECK(gp.num_plates == 1);

    // Verify person detection
    CHECK(dets_out[0].class_id == static_cast<uint8_t>(detect_class::person));
    CHECK(dets_out[0].confidence == 92);
    CHECK(dets_out[0].cx == 320);

    // Verify vehicle + plate
    CHECK(dets_out[1].class_id == static_cast<uint8_t>(detect_class::vehicle));
    CHECK(plates_out[0].det_index == 1);
    CHECK(std::string(plates_out[0].text, 7) == "ABC1234");
    CHECK(plates_out[0].confidence == 88);
}

// ── Snapshot handshake ──────────────────────────────────────────────────────

TEST_CASE("integration: snapshot request-response handshake") {
    uint8_t wire[kMaxDatagram]{};

    // Control sends snapshot request
    uint32_t req_id = 42;
    auto req_len = serialize_snapshot_request(wire, 0, 1, 1000, req_id, 85);

    msg_header req_hdr{};
    REQUIRE(deserialize_header(wire, req_len, req_hdr));
    snapshot_request_payload sp{};
    REQUIRE(deserialize_snapshot_request(wire + kHeaderSize, req_hdr.payload_len, sp));
    CHECK(sp.request_id == 42);
    CHECK(sp.max_quality == 85);

    // Sensor responds
    auto resp_len = serialize_snapshot_response(wire, 0, 2, 1100,
                                                  sp.request_id, 1920, 1080, 250000);
    msg_header resp_hdr{};
    REQUIRE(deserialize_header(wire, resp_len, resp_hdr));
    snapshot_response_payload sr{};
    REQUIRE(deserialize_snapshot_response(wire + kHeaderSize, resp_hdr.payload_len, sr));
    CHECK(sr.request_id == req_id);  // echoed back
    CHECK(sr.frame_width == 1920);
    CHECK(sr.frame_height == 1080);
    CHECK(sr.total_bytes == 250000);
}

// ── Zone define -> point-in-polygon -> trigger ──────────────────────────────

TEST_CASE("integration: zone define and intrusion check") {
    uint8_t wire[kMaxDatagram]{};

    // Analysis defines a zone: rectangle (100,100)-(400,300)
    uint16_t vx[] = {100, 400, 400, 100};
    uint16_t vy[] = {100, 100, 300, 300};
    auto len = serialize_zone_define(wire, 0, 1, 1000,
                                      /*zone_id=*/0,
                                      static_cast<uint8_t>(detect_class::person),
                                      vx, vy, 4, /*pre=*/50, /*post=*/30);

    // Sensor receives and parses
    msg_header hdr{};
    REQUIRE(deserialize_header(wire, len, hdr));
    zone_define_payload zp{};
    uint16_t vx_out[kMaxZoneVertices], vy_out[kMaxZoneVertices];
    REQUIRE(deserialize_zone_define(wire + kHeaderSize, hdr.payload_len,
                                     zp, vx_out, vy_out));

    // Person detected at (200, 200) — inside zone
    CHECK(point_in_polygon(200, 200, vx_out, vy_out, zp.num_vertices));

    // Person detected at (50, 50) — outside zone
    CHECK_FALSE(point_in_polygon(50, 50, vx_out, vy_out, zp.num_vertices));

    // Person detected at (500, 500) — outside zone
    CHECK_FALSE(point_in_polygon(500, 500, vx_out, vy_out, zp.num_vertices));
}

// ── Motion detection + video buffer ─────────────────────────────────────────

TEST_CASE("integration: motion detect triggers video buffer lookup") {
    // Setup motion detector
    motion_detect::config cfg;
    cfg.width = 10;
    cfg.height = 10;
    cfg.pixel_threshold = 20;
    cfg.sensitivity = 0.10f;
    motion_detect md(cfg);
    md.init();

    // Setup video buffer
    video_buffer vb(30);  // 30 frames = 2s at 15 FPS

    // Push some frames to the buffer
    for (uint32_t i = 1; i <= 10; ++i) {
        std::vector<uint8_t> fake_jpg(100, static_cast<uint8_t>(i));
        vb.push(i, i * 67, fake_jpg.data(), fake_jpg.size());  // 67ms = ~15 FPS
    }

    // Frame 1: baseline (no motion)
    std::vector<uint8_t> frame1(100, 50);
    float ratio{};
    CHECK_FALSE(md.check(frame1.data(), frame1.size(), ratio));

    // Frame 2: big change — motion detected
    std::vector<uint8_t> frame2(100, 200);
    CHECK(md.check(frame2.data(), frame2.size(), ratio));
    CHECK(ratio == doctest::Approx(1.0f));

    // On motion trigger, look up pre-event frames in buffer
    // (e.g., last 5 seconds = seq 5 to 10)
    std::vector<uint32_t> pre_frames;
    vb.get_range(5, 10, [&](const video_buffer::frame_entry& f) {
        pre_frames.push_back(f.sequence);
    });
    CHECK(pre_frames.size() == 6);
    CHECK(pre_frames[0] == 5);
    CHECK(pre_frames[5] == 10);
}

// ── Analysis node report generation ─────────────────────────────────────────

TEST_CASE("integration: analysis node generates report from detections") {
    analysis_config cfg;
    analysis_node node(cfg);

    // Generate report for sensor 0 (empty — no detections yet)
    auto report = node.generate_ai_report(0);
    CHECK(report.find("\"sensor_id\": 0") != std::string::npos);
    CHECK(report.find("\"active\": false") != std::string::npos);

    // Invalid sensor returns empty JSON
    auto bad = node.generate_ai_report(255);
    CHECK(bad == "{}");
}

// ── Record command pipeline ─────────────────────────────────────────────────

TEST_CASE("integration: record command encode/decode") {
    uint8_t wire[kMaxDatagram]{};

    // Analysis node sends record command: zone 0, person, confidence 90,
    // pre-buffer seq 100 to post-buffer seq 200
    auto len = serialize_record_cmd(wire, /*node_id=*/0, /*seq=*/5, /*ts=*/3000,
                                     /*zone_id=*/0,
                                     static_cast<uint8_t>(detect_class::person),
                                     /*confidence=*/90, /*pre_seq=*/100, /*post_seq=*/200);

    msg_header hdr{};
    REQUIRE(deserialize_header(wire, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::record_cmd));

    record_cmd_payload rc{};
    REQUIRE(deserialize_record_cmd(wire + kHeaderSize, hdr.payload_len, rc));
    CHECK(rc.zone_id == 0);
    CHECK(rc.detect_cls == static_cast<uint8_t>(detect_class::person));
    CHECK(rc.confidence == 90);
    CHECK(rc.pre_seq == 100);
    CHECK(rc.post_seq == 200);
}

// ── Multi-message sequence ──────────────────────────────────────────────────

TEST_CASE("integration: multi-message sequence simulation") {
    // Simulate a realistic sequence: heartbeat, sensor data, trigger, ack
    uint8_t wire[kMaxDatagram]{};

    // 1. Heartbeat
    auto len = serialize_heartbeat(wire, 0, 1, 100);
    msg_header hdr{};
    REQUIRE(deserialize_header(wire, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::heartbeat));
    CHECK(hdr.payload_len == 0);

    // 2. Temperature reading
    len = serialize_scalar(wire, 0, 2, 200, sensor_type::temperature, 22.5f);
    REQUIRE(deserialize_header(wire, len, hdr));
    CHECK(hdr.sequence == 2);

    // 3. Motion trigger
    len = serialize_trigger(wire, 0, 3, 300,
                             trigger_type::motion_detected, 75, 2, 3);
    REQUIRE(deserialize_header(wire, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::trigger));

    // 4. Decision node ACKs
    len = serialize_ack(wire, 1, 1, 350, 3);
    REQUIRE(deserialize_header(wire, len, hdr));
    ack_payload ap{};
    REQUIRE(deserialize_ack(wire + kHeaderSize, hdr.payload_len, ap));
    CHECK(ap.ack_seq == 3);
}
