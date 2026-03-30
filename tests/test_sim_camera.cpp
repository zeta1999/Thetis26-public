/// @file test_sim_camera.cpp
/// @brief Simulated camera + motion detection pipeline test (task 16).
///
/// Exercises the full desktop pipeline without real camera hardware:
///   synthetic grayscale frames -> motion_detect -> video_buffer -> record_cmd
///
/// Also tests frame_source chunking and zone-masked motion detection.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "motion_detect.hpp"
#include "video_buffer.hpp"
#include "frame_source.hpp"
#include "protocol.hpp"

#include <cstring>
#include <vector>

using namespace demo;

// ── Helper: create a synthetic grayscale frame ─────────────────────────────

static std::vector<uint8_t> make_gray_frame(int w, int h, uint8_t fill) {
    return std::vector<uint8_t>(static_cast<std::size_t>(w) * h, fill);
}

/// Create a frame with a bright rectangle on a dark background.
static std::vector<uint8_t> make_rect_frame(int w, int h,
                                             int rx, int ry, int rw, int rh,
                                             uint8_t bg, uint8_t fg) {
    std::vector<uint8_t> frame(static_cast<std::size_t>(w) * h, bg);
    for (int y = ry; y < ry + rh && y < h; y++)
        for (int x = rx; x < rx + rw && x < w; x++)
            frame[static_cast<std::size_t>(y * w + x)] = fg;
    return frame;
}

// ── Pipeline: static scene -> no motion -> motion -> record ────────────────

TEST_CASE("sim_camera: full pipeline static-then-motion") {
    // 1. Setup components
    motion_detect::config mc;
    mc.width = 40;
    mc.height = 30;
    mc.pixel_threshold = 20;
    mc.sensitivity = 0.05f;  // 5% of pixels must change
    motion_detect md(mc);
    md.init();

    video_buffer vb(60);  // 60 frames = 4s at 15 FPS

    // 2. Simulate static scene: push 30 identical frames
    for (uint32_t seq = 1; seq <= 30; seq++) {
        auto frame = make_gray_frame(40, 30, 100);
        std::vector<uint8_t> fake_jpg(200, static_cast<uint8_t>(seq & 0xFF));
        vb.push(seq, seq * 67, fake_jpg.data(), fake_jpg.size());

        float ratio{};
        if (seq == 1) {
            // First frame: baseline
            CHECK_FALSE(md.check(frame.data(), frame.size(), ratio));
        } else {
            // Subsequent identical frames: no motion
            CHECK_FALSE(md.check(frame.data(), frame.size(), ratio));
            CHECK(ratio == doctest::Approx(0.0f));
        }
    }

    CHECK(vb.size() == 30);

    // 3. Motion event: bright flash (all pixels change)
    auto flash_frame = make_gray_frame(40, 30, 250);
    float ratio{};
    CHECK(md.check(flash_frame.data(), flash_frame.size(), ratio));
    CHECK(ratio > 0.9f);  // nearly all pixels changed

    // 4. On motion trigger, look up pre-event frames in buffer
    uint32_t motion_seq = 31;
    vb.push(motion_seq, motion_seq * 67, flash_frame.data(), flash_frame.size());

    // Pre-buffer: last 10 frames before trigger
    std::vector<uint32_t> pre_seqs;
    vb.get_range(21, 30, [&](const video_buffer::frame_entry& f) {
        pre_seqs.push_back(f.sequence);
    });
    CHECK(pre_seqs.size() == 10);
    CHECK(pre_seqs.front() == 21);
    CHECK(pre_seqs.back() == 30);

    // 5. Simulate record_cmd from analysis -> sensor
    uint8_t wire[kMaxDatagram]{};
    auto len = serialize_record_cmd(wire, 0, 1, motion_seq * 67,
                                     /*zone_id=*/0,
                                     static_cast<uint8_t>(detect_class::person),
                                     /*confidence=*/85,
                                     /*pre_seq=*/21, /*post_seq=*/35);
    msg_header hdr{};
    REQUIRE(deserialize_header(wire, len, hdr));
    record_cmd_payload rc{};
    REQUIRE(deserialize_record_cmd(wire + kHeaderSize, hdr.payload_len, rc));
    CHECK(rc.pre_seq == 21);
    CHECK(rc.post_seq == 35);

    // 6. Sensor uses record_cmd to extract frames from buffer
    std::vector<uint32_t> record_seqs;
    vb.get_range(rc.pre_seq, rc.post_seq, [&](const video_buffer::frame_entry& f) {
        record_seqs.push_back(f.sequence);
    });
    // We have seq 1-31 in buffer (capacity 60), so 21-31 are available
    CHECK(record_seqs.size() == 11);
}

// ── Localized motion: only part of the frame changes ───────────────────────

TEST_CASE("sim_camera: localized motion detection") {
    motion_detect::config mc;
    mc.width = 40;
    mc.height = 30;
    mc.pixel_threshold = 20;
    mc.sensitivity = 0.10f;  // 10% of pixels
    motion_detect md(mc);
    md.init();

    // Baseline: uniform gray
    auto frame1 = make_gray_frame(40, 30, 100);
    float ratio{};
    md.check(frame1.data(), frame1.size(), ratio);

    // Small bright spot (5x5 = 25 pixels out of 1200 = 2%) — below sensitivity
    auto frame2 = make_rect_frame(40, 30, 10, 10, 5, 5, 100, 250);
    CHECK_FALSE(md.check(frame2.data(), frame2.size(), ratio));
    CHECK(ratio < 0.10f);

    // Large bright area (20x15 = 300 pixels out of 1200 = 25%) — above sensitivity
    auto frame3 = make_rect_frame(40, 30, 5, 5, 20, 15, 100, 250);
    CHECK(md.check(frame3.data(), frame3.size(), ratio));
    CHECK(ratio > 0.10f);
}

// ── Zone-masked motion detection ──────────────────────────────────────────

TEST_CASE("sim_camera: zone-masked motion") {
    motion_detect::config mc;
    mc.width = 20;
    mc.height = 20;
    mc.pixel_threshold = 20;
    mc.sensitivity = 0.10f;
    motion_detect md(mc);
    md.init();

    // Create zone mask: zone 1 covers left half (x < 10), zone 2 covers right half
    std::vector<uint8_t> mask(400, 0);
    for (int y = 0; y < 20; y++) {
        for (int x = 0; x < 10; x++) mask[static_cast<std::size_t>(y * 20 + x)] = 1;
        for (int x = 10; x < 20; x++) mask[static_cast<std::size_t>(y * 20 + x)] = 2;
    }

    // Baseline
    auto frame1 = make_gray_frame(20, 20, 100);
    float ratio{};
    float activity[2]{};
    md.check_masked(frame1.data(), frame1.size(), mask.data(), activity, 2, ratio);

    // Motion only in left half
    auto frame2 = make_gray_frame(20, 20, 100);
    for (int y = 0; y < 20; y++)
        for (int x = 0; x < 10; x++)
            frame2[static_cast<std::size_t>(y * 20 + x)] = 250;

    CHECK(md.check_masked(frame2.data(), frame2.size(), mask.data(), activity, 2, ratio));
    CHECK(activity[0] > 0.9f);   // zone 1 (left): high activity
    CHECK(activity[1] == doctest::Approx(0.0f));  // zone 2 (right): no activity
}

// ── Frame source chunking ─────────────────────────────────────────────────

TEST_CASE("sim_camera: frame_source chunking") {
    frame_source fs;

    // Push a frame larger than one chunk (kEffectiveChunkData = 1320)
    std::vector<uint8_t> big_frame(3000);
    for (std::size_t i = 0; i < big_frame.size(); i++)
        big_frame[i] = static_cast<uint8_t>(i & 0xFF);

    fs.push_frame(big_frame.data(), big_frame.size());
    CHECK(fs.has_data());

    // Read all chunks
    uint8_t chunk_buf[kMaxDatagram];
    uint16_t frame_id, chunk_idx, total_chunks, chunk_len;
    std::vector<uint8_t> reassembled;
    int chunks_read = 0;

    while (fs.next_chunk(chunk_buf, sizeof(chunk_buf),
                          frame_id, chunk_idx, total_chunks, chunk_len)) {
        reassembled.insert(reassembled.end(), chunk_buf, chunk_buf + chunk_len);
        chunks_read++;
        if (chunk_idx + 1 >= total_chunks) break;
    }

    CHECK(total_chunks == 3);  // 3000 / 1320 = 2.27 → 3 chunks
    CHECK(chunks_read == 3);
    CHECK(reassembled.size() == big_frame.size());
    CHECK(reassembled == big_frame);
}

// ── Frame source: latest-frame semantics ──────────────────────────────────

TEST_CASE("sim_camera: frame_source replaces pending") {
    frame_source fs;

    // Push frame A
    std::vector<uint8_t> frame_a(100, 0xAA);
    fs.push_frame(frame_a.data(), frame_a.size());

    // Push frame B before consuming A — replaces it
    std::vector<uint8_t> frame_b(100, 0xBB);
    fs.push_frame(frame_b.data(), frame_b.size());

    // Read chunk — should be frame B
    uint8_t chunk_buf[kMaxDatagram];
    uint16_t frame_id, chunk_idx, total_chunks, chunk_len;
    REQUIRE(fs.next_chunk(chunk_buf, sizeof(chunk_buf),
                           frame_id, chunk_idx, total_chunks, chunk_len));

    CHECK(chunk_len == 100);
    CHECK(chunk_buf[0] == 0xBB);
}

// ── Video buffer wraparound + frame retrieval ────────────────────────────

TEST_CASE("sim_camera: video buffer wraparound with JPEG data") {
    video_buffer vb(10);  // capacity 10

    // Push 15 frames — wraps around, oldest 5 lost
    for (uint32_t seq = 1; seq <= 15; seq++) {
        // Create distinguishable "JPEG" data for each frame
        std::vector<uint8_t> jpg(50, static_cast<uint8_t>(seq));
        vb.push(seq, seq * 100, jpg.data(), jpg.size());
    }

    CHECK(vb.size() == 10);
    CHECK(vb.oldest_seq() == 6);
    CHECK(vb.newest_seq() == 15);

    // Old frames are gone
    CHECK(vb.get(1) == nullptr);
    CHECK(vb.get(5) == nullptr);

    // Current frames exist with correct data
    auto* f10 = vb.get(10);
    REQUIRE(f10 != nullptr);
    CHECK(f10->sequence == 10);
    CHECK(f10->timestamp_ms == 1000);
    CHECK(f10->jpeg.size() == 50);
    CHECK(f10->jpeg[0] == 10);
}

// ── Motion sensitivity edge cases ────────────────────────────────────────

TEST_CASE("sim_camera: motion at sensitivity boundary") {
    motion_detect::config mc;
    mc.width = 10;
    mc.height = 10;
    mc.pixel_threshold = 20;
    mc.sensitivity = 0.10f;  // exactly 10% of 100 pixels = 10 pixels
    motion_detect md(mc);
    md.init();

    // Baseline
    auto frame1 = make_gray_frame(10, 10, 100);
    float ratio{};
    md.check(frame1.data(), frame1.size(), ratio);

    // Exactly 9 pixels changed (9%) — just below threshold
    auto frame2 = make_gray_frame(10, 10, 100);
    for (int i = 0; i < 9; i++) frame2[static_cast<std::size_t>(i)] = 200;
    CHECK_FALSE(md.check(frame2.data(), frame2.size(), ratio));

    // 10 pixels changed (10%) — at threshold
    auto frame3 = make_gray_frame(10, 10, 100);
    for (int i = 0; i < 10; i++) frame3[static_cast<std::size_t>(i)] = 200;
    // Note: previous frame is frame2, so diff is against that
    // Reset for clean test
    md.init();
    auto baseline = make_gray_frame(10, 10, 100);
    md.check(baseline.data(), baseline.size(), ratio);
    CHECK(md.check(frame3.data(), frame3.size(), ratio));
    CHECK(ratio == doctest::Approx(0.10f));
}

// ── Generate zone mask and use for masked detection ──────────────────────

TEST_CASE("sim_camera: generate_zone_mask + masked detection pipeline") {
    // Define a zone polygon: rectangle covering top-left quadrant
    // of a 640x480 frame, mapped to 20x20 analysis resolution
    uint16_t vx[] = {0, 320, 320, 0};
    uint16_t vy[] = {0, 0, 240, 240};

    std::vector<uint8_t> mask(20 * 20, 0);
    motion_detect::generate_zone_mask(mask.data(), 20, 20,
                                       vx, vy, 4, /*zone_id=*/0,
                                       640, 480);

    // Top-left quadrant should be masked (zone_id+1 = 1)
    // Pixel (x,y) maps to frame coord (x*640/20, y*480/20)
    CHECK(mask[0] == 1);            // (0,0) → frame (0,0) — inside
    CHECK(mask[5] == 1);            // (5,0) → frame (160,0) — inside
    CHECK(mask[15] == 0);           // (15,0) → frame (480,0) — outside
    CHECK(mask[5 * 20 + 5] == 1);   // (5,5) → frame (160,120) — inside
    CHECK(mask[15 * 20 + 15] == 0); // (15,15) → frame (480,360) — outside

    // Now use this mask for motion detection
    motion_detect::config mc;
    mc.width = 20;
    mc.height = 20;
    mc.pixel_threshold = 20;
    mc.sensitivity = 0.10f;
    motion_detect md(mc);
    md.init();

    // Baseline
    auto frame1 = make_gray_frame(20, 20, 100);
    float ratio{};
    float activity[1]{};
    md.check_masked(frame1.data(), frame1.size(), mask.data(), activity, 1, ratio);

    // Motion OUTSIDE the zone (bottom-right) — should NOT trigger
    auto frame2 = make_gray_frame(20, 20, 100);
    for (int y = 15; y < 20; y++)
        for (int x = 15; x < 20; x++)
            frame2[static_cast<std::size_t>(y * 20 + x)] = 250;
    CHECK_FALSE(md.check_masked(frame2.data(), frame2.size(),
                                 mask.data(), activity, 1, ratio));

    // Motion INSIDE the zone (top-left) — should trigger
    auto frame3 = make_gray_frame(20, 20, 100);
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            frame3[static_cast<std::size_t>(y * 20 + x)] = 250;
    CHECK(md.check_masked(frame3.data(), frame3.size(),
                           mask.data(), activity, 1, ratio));
    CHECK(activity[0] > 0.1f);
}
