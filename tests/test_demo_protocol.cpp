/// @file test_demo_protocol.cpp
/// @brief Unit tests for the demo UDP sensor network wire protocol.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

// Protocol lives in examples/demo_udp — add to include path via CMake
#include "protocol.hpp"
#include "congestion.hpp"

#include <cstring>

using namespace demo;

// ── Header round-trip ───────────────────────────────────────────────────────

TEST_CASE("msg_header serialize/deserialize round-trip") {
    uint8_t buf[kMaxDatagram]{};
    serialize_header(buf, msg_type::data, 3, 100, 42, 12345);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, sizeof(buf), hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::data));
    CHECK(hdr.node_id == 3);
    CHECK(hdr.payload_len == 100);
    CHECK(hdr.sequence == 42);
    CHECK(hdr.timestamp_ms == 12345);
    CHECK(hdr.reserved == 0);
}

TEST_CASE("header deserialize rejects short buffer") {
    uint8_t buf[8]{};
    msg_header hdr{};
    CHECK_FALSE(deserialize_header(buf, sizeof(buf), hdr));
}

TEST_CASE("header deserialize rejects invalid type") {
    uint8_t buf[kHeaderSize]{};
    serialize_header(buf, msg_type::data, 0, 0, 0, 0);
    buf[0] = 0;  // invalid type
    msg_header hdr{};
    CHECK_FALSE(deserialize_header(buf, sizeof(buf), hdr));

    buf[0] = 6;  // gap between 5 and 10
    CHECK_FALSE(deserialize_header(buf, sizeof(buf), hdr));

    buf[0] = 16;  // above max type (snapshot_response = 15)
    CHECK_FALSE(deserialize_header(buf, sizeof(buf), hdr));

    // types 10-15 are valid (zone_define..snapshot_response)
    buf[0] = 10;
    CHECK(deserialize_header(buf, sizeof(buf), hdr));
    buf[0] = 15;
    CHECK(deserialize_header(buf, sizeof(buf), hdr));
}

// ── Scalar round-trip ───────────────────────────────────────────────────────

TEST_CASE("scalar_payload round-trip") {
    uint8_t buf[kMaxDatagram]{};
    float value = 25.5f;
    auto len = serialize_scalar(buf, 1, 10, 5000,
                                 sensor_type::temperature, value);

    CHECK(len == kHeaderSize + sizeof(scalar_payload));

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::data));
    CHECK(hdr.node_id == 1);
    CHECK(hdr.sequence == 10);

    float val_out{};
    uint8_t sub_out{};
    REQUIRE(deserialize_scalar(buf + kHeaderSize, hdr.payload_len, val_out, sub_out));
    CHECK(val_out == doctest::Approx(25.5f));
    CHECK(sub_out == static_cast<uint8_t>(sensor_type::temperature));
}

TEST_CASE("scalar_payload humidity") {
    uint8_t buf[kMaxDatagram]{};
    serialize_scalar(buf, 2, 20, 6000, sensor_type::humidity, 75.3f);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, kMaxDatagram, hdr));
    float val_out{};
    uint8_t sub_out{};
    REQUIRE(deserialize_scalar(buf + kHeaderSize, hdr.payload_len, val_out, sub_out));
    CHECK(val_out == doctest::Approx(75.3f));
    CHECK(sub_out == static_cast<uint8_t>(sensor_type::humidity));
}

// ── Trigger round-trip ──────────────────────────────────────────────────────

TEST_CASE("trigger_payload round-trip") {
    uint8_t buf[kMaxDatagram]{};
    auto len = serialize_trigger(buf, 0, 5, 1000,
                                  trigger_type::motion_detected, 72,
                                  100, 150);

    CHECK(len == kHeaderSize + sizeof(trigger_payload));

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::trigger));

    trigger_payload tp{};
    REQUIRE(deserialize_trigger(buf + kHeaderSize, hdr.payload_len, tp));
    CHECK(tp.trig_type == static_cast<uint8_t>(trigger_type::motion_detected));
    CHECK(tp.confidence == 72);
    CHECK(tp.seq_begin == 100);
    CHECK(tp.seq_end == 150);
}

TEST_CASE("trigger_payload person_detected") {
    uint8_t buf[kMaxDatagram]{};
    serialize_trigger(buf, 3, 99, 9999,
                      trigger_type::person_detected, 91, 50, 60);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, kMaxDatagram, hdr));
    trigger_payload tp{};
    REQUIRE(deserialize_trigger(buf + kHeaderSize, hdr.payload_len, tp));
    CHECK(tp.trig_type == static_cast<uint8_t>(trigger_type::person_detected));
    CHECK(tp.confidence == 91);
    CHECK(tp.seq_begin == 50);
    CHECK(tp.seq_end == 60);
}

// ── NACK round-trip ─────────────────────────────────────────────────────────

TEST_CASE("nack_payload round-trip") {
    uint8_t buf[kMaxDatagram]{};
    auto len = serialize_nack(buf, 1, 7, 2000, 10, 20);

    CHECK(len == kHeaderSize + sizeof(nack_payload));

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::nack));

    nack_payload np{};
    REQUIRE(deserialize_nack(buf + kHeaderSize, hdr.payload_len, np));
    CHECK(np.first_missing == 10);
    CHECK(np.last_missing == 20);
}

// ── ACK round-trip ──────────────────────────────────────────────────────────

TEST_CASE("ack_payload round-trip") {
    uint8_t buf[kMaxDatagram]{};
    auto len = serialize_ack(buf, 2, 15, 3000, 500);

    CHECK(len == kHeaderSize + sizeof(ack_payload));

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::ack));

    ack_payload ap{};
    REQUIRE(deserialize_ack(buf + kHeaderSize, hdr.payload_len, ap));
    CHECK(ap.ack_seq == 500);
}

// ── Heartbeat ───────────────────────────────────────────────────────────────

TEST_CASE("heartbeat has no payload") {
    uint8_t buf[kMaxDatagram]{};
    auto len = serialize_heartbeat(buf, 0, 1, 100);

    CHECK(len == kHeaderSize);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::heartbeat));
    CHECK(hdr.payload_len == 0);
}

// ── Size assertions ─────────────────────────────────────────────────────────

TEST_CASE("struct sizes match protocol spec") {
    CHECK(sizeof(msg_header) == 16);
    CHECK(sizeof(scalar_payload) == 8);
    CHECK(sizeof(camera_payload) == 8);
    CHECK(sizeof(trigger_payload) == 12);
    CHECK(sizeof(nack_payload) == 8);
    CHECK(sizeof(ack_payload) == 4);
    CHECK(kMaxDatagram == 1400);
    CHECK(kHeaderSize == 16);
    CHECK(kMaxPayload == 1384);
}

// ── Boundary values ─────────────────────────────────────────────────────────

TEST_CASE("large sequence numbers") {
    uint8_t buf[kMaxDatagram]{};
    uint32_t big_seq = 0xFFFFFFFF;
    serialize_scalar(buf, 7, big_seq, big_seq,
                     sensor_type::temperature, -40.0f);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, kMaxDatagram, hdr));
    CHECK(hdr.sequence == big_seq);
    CHECK(hdr.timestamp_ms == big_seq);

    float val_out{};
    uint8_t sub_out{};
    REQUIRE(deserialize_scalar(buf + kHeaderSize, hdr.payload_len, val_out, sub_out));
    CHECK(val_out == doctest::Approx(-40.0f));
}

// ── Congestion controller ───────────────────────────────────────────────────

TEST_CASE("AIMD: additive increase") {
    congestion_controller cc(100.0);
    CHECK(cc.send_rate() == doctest::Approx(100.0));

    cc.on_ack();
    CHECK(cc.send_rate() == doctest::Approx(101.0));

    for (int i = 0; i < 10; ++i) cc.on_ack();
    CHECK(cc.send_rate() == doctest::Approx(111.0));
}

TEST_CASE("AIMD: multiplicative decrease") {
    congestion_controller cc(100.0);
    cc.on_nack();
    CHECK(cc.send_rate() == doctest::Approx(50.0));

    cc.on_nack();
    CHECK(cc.send_rate() == doctest::Approx(25.0));
}

TEST_CASE("AIMD: floor and ceiling") {
    congestion_controller cc(10.0);
    cc.on_nack();
    CHECK(cc.send_rate() == doctest::Approx(10.0));  // floor

    congestion_controller cc2(1000.0);
    cc2.on_ack();
    CHECK(cc2.send_rate() == doctest::Approx(1000.0));  // ceiling
}

TEST_CASE("AIMD: interval_ms") {
    congestion_controller cc(100.0);
    CHECK(cc.interval_ms() == doctest::Approx(10.0));

    congestion_controller cc2(1000.0);
    CHECK(cc2.interval_ms() == doctest::Approx(1.0));
}

TEST_CASE("AIMD: recovery from nack") {
    congestion_controller cc(100.0);
    cc.on_nack();  // 50
    CHECK(cc.send_rate() == doctest::Approx(50.0));

    for (int i = 0; i < 50; ++i) cc.on_ack();
    CHECK(cc.send_rate() == doctest::Approx(100.0));
}

// ── Geometric trigger protocol ──────────────────────────────────────────────

TEST_CASE("zone_define round-trip") {
    uint8_t buf[kMaxDatagram]{};
    uint16_t vx[] = {100, 400, 400, 100};
    uint16_t vy[] = {50,  50,  300, 300};
    auto len = serialize_zone_define(buf, 2, 1, 500,
                                      0, static_cast<uint8_t>(detect_class::person),
                                      vx, vy, 4, 50, 30);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::zone_define));
    CHECK(hdr.node_id == 2);

    zone_define_payload zp{};
    uint16_t vx_out[kMaxZoneVertices], vy_out[kMaxZoneVertices];
    REQUIRE(deserialize_zone_define(buf + kHeaderSize, hdr.payload_len, zp, vx_out, vy_out));
    CHECK(zp.zone_id == 0);
    CHECK(zp.trigger_class == static_cast<uint8_t>(detect_class::person));
    CHECK(zp.num_vertices == 4);
    CHECK(zp.pre_seconds_x10 == 50);
    CHECK(zp.post_seconds_x10 == 30);
    CHECK(vx_out[0] == 100);
    CHECK(vy_out[0] == 50);
    CHECK(vx_out[2] == 400);
    CHECK(vy_out[2] == 300);
}

TEST_CASE("zone_clear round-trip") {
    uint8_t buf[kMaxDatagram]{};
    auto len = serialize_zone_clear(buf, 1, 5, 1000, 0xFF);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::zone_clear));

    zone_clear_payload zc{};
    REQUIRE(deserialize_zone_clear(buf + kHeaderSize, hdr.payload_len, zc));
    CHECK(zc.zone_id == 0xFF);
}

TEST_CASE("geo_report round-trip") {
    uint8_t buf[kMaxDatagram]{};
    detection_entry dets[2];
    dets[0] = {static_cast<uint8_t>(detect_class::person), 85, 320, 240, 60, 120};
    dets[1] = {static_cast<uint8_t>(detect_class::vehicle), 70, 100, 400, 200, 80};

    auto len = serialize_geo_report(buf, 2, 10, 2000, 80, 60, dets, 2);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::geo_report));

    geo_report_payload gp{};
    detection_entry dets_out[kMaxDetections];
    REQUIRE(deserialize_geo_report(buf + kHeaderSize, hdr.payload_len, gp, dets_out));
    CHECK(gp.num_detections == 2);
    CHECK(gp.frame_width_div8 == 80);
    CHECK(gp.frame_height_div8 == 60);

    CHECK(dets_out[0].class_id == static_cast<uint8_t>(detect_class::person));
    CHECK(dets_out[0].confidence == 85);
    CHECK(dets_out[0].cx == 320);
    CHECK(dets_out[0].cy == 240);
    CHECK(dets_out[1].cx == 100);
    CHECK(dets_out[1].w == 200);
}

TEST_CASE("record_cmd round-trip") {
    uint8_t buf[kMaxDatagram]{};
    auto len = serialize_record_cmd(buf, 3, 7, 3000, 0, 0, 90, 100, 200);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::record_cmd));

    record_cmd_payload rc{};
    REQUIRE(deserialize_record_cmd(buf + kHeaderSize, hdr.payload_len, rc));
    CHECK(rc.zone_id == 0);
    CHECK(rc.detect_cls == 0);
    CHECK(rc.confidence == 90);
    CHECK(rc.pre_seq == 100);
    CHECK(rc.post_seq == 200);
}

TEST_CASE("point_in_polygon basic") {
    // Square: (100,100) → (300,100) → (300,300) → (100,300)
    uint16_t vx[] = {100, 300, 300, 100};
    uint16_t vy[] = {100, 100, 300, 300};

    // Center point — inside
    CHECK(point_in_polygon(200, 200, vx, vy, 4));
    // Corner vicinity — inside
    CHECK(point_in_polygon(150, 150, vx, vy, 4));
    // Outside left
    CHECK_FALSE(point_in_polygon(50, 200, vx, vy, 4));
    // Outside above
    CHECK_FALSE(point_in_polygon(200, 50, vx, vy, 4));
    // Outside below
    CHECK_FALSE(point_in_polygon(200, 350, vx, vy, 4));
    // Outside right
    CHECK_FALSE(point_in_polygon(350, 200, vx, vy, 4));
}

TEST_CASE("point_in_polygon triangle") {
    // Triangle: (0,0) → (640,0) → (320,480)
    uint16_t vx[] = {0, 640, 320};
    uint16_t vy[] = {0, 0,   480};

    CHECK(point_in_polygon(320, 100, vx, vy, 3));     // inside
    CHECK_FALSE(point_in_polygon(10, 400, vx, vy, 3)); // outside left
    CHECK_FALSE(point_in_polygon(630, 400, vx, vy, 3)); // outside right
}

TEST_CASE("new struct sizes") {
    CHECK(sizeof(zone_define_payload) == 8);
    CHECK(sizeof(zone_clear_payload) == 4);
    CHECK(sizeof(detection_entry) == 10);
    CHECK(sizeof(geo_report_payload) == 4);
    CHECK(sizeof(record_cmd_payload) == 12);
}
