/// @file test_analysis_report.cpp
/// @brief Unit tests for analysis_node AI report generation.
///
/// Tests generate_ai_report() output by directly populating sensor_info
/// via the public API (on_detection callback + handle incoming geo_reports).
/// Since analysis_node::generate_ai_report() is const and only reads
/// sensor_info::recent_reports, we test by constructing detection_reports
/// and verifying the JSON output contains expected fields.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "analysis_node.hpp"

#include <cstring>
#include <string>

using namespace demo;

// ── Helper: parse a simple JSON value ───────────────────────────────────────

static bool json_contains(const std::string& json, const std::string& key) {
    return json.find("\"" + key + "\"") != std::string::npos;
}

static bool json_has_value(const std::string& json, const std::string& fragment) {
    return json.find(fragment) != std::string::npos;
}

// ── Empty report ────────────────────────────────────────────────────────────

TEST_CASE("analysis report: empty sensor") {
    analysis_config cfg;
    analysis_node node(cfg);

    auto report = node.generate_ai_report(0);
    CHECK(json_contains(report, "sensor_id"));
    CHECK(json_has_value(report, "\"sensor_id\": 0"));
    CHECK(json_has_value(report, "\"active\": false"));
    CHECK(json_contains(report, "recent_detections"));
    CHECK(json_contains(report, "zone_format"));
}

TEST_CASE("analysis report: invalid sensor id") {
    analysis_config cfg;
    analysis_node node(cfg);

    auto report = node.generate_ai_report(255);
    CHECK(report == "{}");
}

// ── Zone format schema ──────────────────────────────────────────────────────

TEST_CASE("analysis report: zone_format schema present") {
    analysis_config cfg;
    analysis_node node(cfg);

    auto report = node.generate_ai_report(0);
    CHECK(json_contains(report, "zone_format"));
    CHECK(json_contains(report, "schema"));
    CHECK(json_has_value(report, "\"zone_id\": \"0-15\""));
    CHECK(json_has_value(report, "\"trigger_class\""));
    CHECK(json_has_value(report, "\"vertices\""));
    CHECK(json_has_value(report, "\"pre_seconds\""));
    CHECK(json_has_value(report, "\"post_seconds\""));
}

TEST_CASE("analysis report: example zone included") {
    analysis_config cfg;
    analysis_node node(cfg);

    auto report = node.generate_ai_report(0);
    CHECK(json_contains(report, "example"));
    CHECK(json_has_value(report, "\"description\": \"Door entrance - trigger on person\""));
}

// ── Wire protocol round-trip for plates and snapshots ───────────────────────
// These test the new serialize/deserialize functions added for plates and
// snapshots (extends test_demo_protocol.cpp coverage).

TEST_CASE("geo_report_with_plates round-trip") {
    uint8_t buf[kMaxDatagram]{};
    detection_entry dets[1];
    dets[0] = {static_cast<uint8_t>(detect_class::vehicle), 90, 320, 400, 200, 100};

    plate_text_entry plates[1];
    plates[0].det_index = 0;
    plates[0].text_len = 9;
    plates[0].confidence = 85;
    plates[0].pad = 0;
    std::memset(plates[0].text, 0, kMaxPlateText);
    std::memcpy(plates[0].text, "12\xEA\xB0\x80""3456", 9);  // "12가3456"

    auto len = serialize_geo_report_with_plates(buf, 0, 1, 1000,
                                                  80, 60, dets, 1, plates, 1);
    CHECK(len > kHeaderSize);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::geo_report));

    geo_report_payload gp{};
    detection_entry dets_out[kMaxDetections];
    plate_text_entry plates_out[kMaxDetections];
    REQUIRE(deserialize_geo_report(buf + kHeaderSize, hdr.payload_len,
                                    gp, dets_out, plates_out));
    CHECK(gp.num_detections == 1);
    CHECK(gp.num_plates == 1);
    CHECK(dets_out[0].class_id == static_cast<uint8_t>(detect_class::vehicle));
    CHECK(dets_out[0].confidence == 90);
    CHECK(plates_out[0].det_index == 0);
    CHECK(plates_out[0].text_len == 9);
    CHECK(plates_out[0].confidence == 85);
    CHECK(std::string(plates_out[0].text, 9) == "12\xEA\xB0\x80""3456");
}

TEST_CASE("geo_report_with_plates: zero plates") {
    uint8_t buf[kMaxDatagram]{};
    detection_entry dets[2];
    dets[0] = {0, 80, 100, 200, 50, 100};
    dets[1] = {1, 70, 300, 400, 60, 80};

    auto len = serialize_geo_report_with_plates(buf, 1, 5, 2000,
                                                  80, 60, dets, 2, nullptr, 0);
    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));

    geo_report_payload gp{};
    detection_entry dets_out[kMaxDetections];
    plate_text_entry plates_out[kMaxDetections];
    REQUIRE(deserialize_geo_report(buf + kHeaderSize, hdr.payload_len,
                                    gp, dets_out, plates_out));
    CHECK(gp.num_detections == 2);
    CHECK(gp.num_plates == 0);
}

TEST_CASE("snapshot_request round-trip") {
    uint8_t buf[kMaxDatagram]{};
    auto len = serialize_snapshot_request(buf, 0, 1, 1000, 42, 85);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::snapshot_request));

    snapshot_request_payload sp{};
    REQUIRE(deserialize_snapshot_request(buf + kHeaderSize, hdr.payload_len, sp));
    CHECK(sp.request_id == 42);
    CHECK(sp.max_quality == 85);
}

TEST_CASE("snapshot_response round-trip") {
    uint8_t buf[kMaxDatagram]{};
    auto len = serialize_snapshot_response(buf, 0, 1, 1000,
                                            99, 1920, 1080, 500000);

    msg_header hdr{};
    REQUIRE(deserialize_header(buf, len, hdr));
    CHECK(hdr.type == static_cast<uint8_t>(msg_type::snapshot_response));

    snapshot_response_payload sr{};
    REQUIRE(deserialize_snapshot_response(buf + kHeaderSize, hdr.payload_len, sr));
    CHECK(sr.request_id == 99);
    CHECK(sr.frame_width == 1920);
    CHECK(sr.frame_height == 1080);
    CHECK(sr.total_bytes == 500000);
}

TEST_CASE("snapshot_request deserialize rejects short payload") {
    uint8_t tiny[2]{};
    snapshot_request_payload sp{};
    CHECK_FALSE(deserialize_snapshot_request(tiny, sizeof(tiny), sp));
}

TEST_CASE("snapshot_response deserialize rejects short payload") {
    uint8_t tiny[4]{};
    snapshot_response_payload sr{};
    CHECK_FALSE(deserialize_snapshot_response(tiny, sizeof(tiny), sr));
}

TEST_CASE("plate_text_entry size") {
    CHECK(sizeof(plate_text_entry) == 24);
    CHECK(sizeof(snapshot_request_payload) == 8);
    CHECK(sizeof(snapshot_response_payload) == 12);
}
