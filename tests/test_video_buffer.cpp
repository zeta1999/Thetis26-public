/// @file test_video_buffer.cpp
/// @brief Unit tests for circular JPEG video buffer.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "video_buffer.hpp"

#include <vector>

using namespace demo;

// ── Helper: fake JPEG data ──────────────────────────────────────────────────

static std::vector<uint8_t> fake_jpeg(uint8_t fill, std::size_t len = 100) {
    return std::vector<uint8_t>(len, fill);
}

// ── Empty buffer ────────────────────────────────────────────────────────────

TEST_CASE("video_buffer: empty buffer") {
    video_buffer vb(10);
    CHECK(vb.size() == 0);
    CHECK(vb.oldest_seq() == 0);
    CHECK(vb.newest_seq() == 0);
    CHECK(vb.get(0) == nullptr);
    CHECK(vb.get(1) == nullptr);
}

// ── Push and get ────────────────────────────────────────────────────────────

TEST_CASE("video_buffer: push and get single frame") {
    video_buffer vb(10);
    auto jpg = fake_jpeg(0xAA, 50);
    vb.push(1, 100, jpg.data(), jpg.size());

    CHECK(vb.size() == 1);
    CHECK(vb.oldest_seq() == 1);
    CHECK(vb.newest_seq() == 1);

    auto* f = vb.get(1);
    REQUIRE(f != nullptr);
    CHECK(f->sequence == 1);
    CHECK(f->timestamp_ms == 100);
    CHECK(f->jpeg.size() == 50);
    CHECK(f->jpeg[0] == 0xAA);
}

TEST_CASE("video_buffer: push multiple frames") {
    video_buffer vb(10);
    for (uint32_t i = 1; i <= 5; i++) {
        auto jpg = fake_jpeg(static_cast<uint8_t>(i));
        vb.push(i, i * 100, jpg.data(), jpg.size());
    }

    CHECK(vb.size() == 5);
    CHECK(vb.oldest_seq() == 1);
    CHECK(vb.newest_seq() == 5);

    for (uint32_t i = 1; i <= 5; i++) {
        auto* f = vb.get(i);
        REQUIRE(f != nullptr);
        CHECK(f->sequence == i);
        CHECK(f->timestamp_ms == i * 100);
        CHECK(f->jpeg[0] == static_cast<uint8_t>(i));
    }
}

// ── Get missing sequence ────────────────────────────────────────────────────

TEST_CASE("video_buffer: get missing sequence returns nullptr") {
    video_buffer vb(10);
    auto jpg = fake_jpeg(0x01);
    vb.push(5, 500, jpg.data(), jpg.size());

    CHECK(vb.get(1) == nullptr);
    CHECK(vb.get(4) == nullptr);
    CHECK(vb.get(6) == nullptr);
    CHECK(vb.get(5) != nullptr);
}

// ── Wrap-around: oldest overwritten ─────────────────────────────────────────

TEST_CASE("video_buffer: wrap-around overwrites oldest") {
    video_buffer vb(4);  // capacity = 4

    for (uint32_t i = 1; i <= 4; i++) {
        auto jpg = fake_jpeg(static_cast<uint8_t>(i));
        vb.push(i, i * 100, jpg.data(), jpg.size());
    }
    CHECK(vb.size() == 4);
    CHECK(vb.oldest_seq() == 1);
    CHECK(vb.newest_seq() == 4);

    // Push 5th frame — overwrites seq=1
    auto jpg5 = fake_jpeg(5);
    vb.push(5, 500, jpg5.data(), jpg5.size());

    CHECK(vb.size() == 4);
    CHECK(vb.oldest_seq() == 2);
    CHECK(vb.newest_seq() == 5);
    CHECK(vb.get(1) == nullptr);  // overwritten
    CHECK(vb.get(2) != nullptr);
    CHECK(vb.get(5) != nullptr);
}

TEST_CASE("video_buffer: full wrap-around cycle") {
    video_buffer vb(3);

    // Fill: 1, 2, 3
    for (uint32_t i = 1; i <= 3; i++) {
        auto jpg = fake_jpeg(static_cast<uint8_t>(i));
        vb.push(i, i * 10, jpg.data(), jpg.size());
    }

    // Push 4, 5, 6 — now buffer has 4, 5, 6
    for (uint32_t i = 4; i <= 6; i++) {
        auto jpg = fake_jpeg(static_cast<uint8_t>(i));
        vb.push(i, i * 10, jpg.data(), jpg.size());
    }

    CHECK(vb.size() == 3);
    CHECK(vb.oldest_seq() == 4);
    CHECK(vb.newest_seq() == 6);

    for (uint32_t i = 1; i <= 3; i++)
        CHECK(vb.get(i) == nullptr);
    for (uint32_t i = 4; i <= 6; i++) {
        auto* f = vb.get(i);
        REQUIRE(f != nullptr);
        CHECK(f->jpeg[0] == static_cast<uint8_t>(i));
    }
}

// ── get_range ───────────────────────────────────────────────────────────────

TEST_CASE("video_buffer: get_range") {
    video_buffer vb(10);
    for (uint32_t i = 10; i <= 20; i++) {
        auto jpg = fake_jpeg(static_cast<uint8_t>(i));
        vb.push(i, i * 100, jpg.data(), jpg.size());
    }

    std::vector<uint32_t> found;
    vb.get_range(13, 17, [&](const video_buffer::frame_entry& f) {
        found.push_back(f.sequence);
    });

    REQUIRE(found.size() == 5);
    CHECK(found[0] == 13);
    CHECK(found[1] == 14);
    CHECK(found[2] == 15);
    CHECK(found[3] == 16);
    CHECK(found[4] == 17);
}

TEST_CASE("video_buffer: get_range with partial match") {
    video_buffer vb(5);
    for (uint32_t i = 8; i <= 12; i++) {
        auto jpg = fake_jpeg(static_cast<uint8_t>(i));
        vb.push(i, i * 100, jpg.data(), jpg.size());
    }

    // Request range wider than buffer
    std::vector<uint32_t> found;
    vb.get_range(1, 100, [&](const video_buffer::frame_entry& f) {
        found.push_back(f.sequence);
    });

    CHECK(found.size() == 5);  // only 8-12 are in buffer
}

TEST_CASE("video_buffer: get_range empty result") {
    video_buffer vb(10);
    for (uint32_t i = 1; i <= 5; i++) {
        auto jpg = fake_jpeg(static_cast<uint8_t>(i));
        vb.push(i, i * 100, jpg.data(), jpg.size());
    }

    int count = 0;
    vb.get_range(100, 200, [&](const video_buffer::frame_entry&) { count++; });
    CHECK(count == 0);
}

// ── Capacity 1 ──────────────────────────────────────────────────────────────

TEST_CASE("video_buffer: capacity 1") {
    video_buffer vb(1);
    auto jpg1 = fake_jpeg(0x01);
    auto jpg2 = fake_jpeg(0x02);

    vb.push(1, 100, jpg1.data(), jpg1.size());
    CHECK(vb.size() == 1);
    CHECK(vb.get(1) != nullptr);

    vb.push(2, 200, jpg2.data(), jpg2.size());
    CHECK(vb.size() == 1);
    CHECK(vb.get(1) == nullptr);
    CHECK(vb.get(2) != nullptr);
    CHECK(vb.get(2)->jpeg[0] == 0x02);
}

// ── Large JPEG data ─────────────────────────────────────────────────────────

TEST_CASE("video_buffer: large frame data") {
    video_buffer vb(2);
    auto big = fake_jpeg(0xFF, 50000);  // 50 KB
    vb.push(1, 100, big.data(), big.size());

    auto* f = vb.get(1);
    REQUIRE(f != nullptr);
    CHECK(f->jpeg.size() == 50000);
    CHECK(f->jpeg[0] == 0xFF);
    CHECK(f->jpeg[49999] == 0xFF);
}

// ── Default capacity ────────────────────────────────────────────────────────

TEST_CASE("video_buffer: default capacity is 900") {
    video_buffer vb;
    // Push 900 frames
    auto jpg = fake_jpeg(0x01, 10);
    for (uint32_t i = 1; i <= 900; i++)
        vb.push(i, i, jpg.data(), jpg.size());

    CHECK(vb.size() == 900);
    CHECK(vb.oldest_seq() == 1);
    CHECK(vb.newest_seq() == 900);

    // 901st overwrites 1st
    vb.push(901, 901, jpg.data(), jpg.size());
    CHECK(vb.size() == 900);
    CHECK(vb.oldest_seq() == 2);
    CHECK(vb.get(1) == nullptr);
}
