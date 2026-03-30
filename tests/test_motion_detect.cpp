/// @file test_motion_detect.cpp
/// @brief Unit tests for pixel-diff motion detection.

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "motion_detect.hpp"

#include <cstring>
#include <vector>

using namespace demo;

// ── Helper: generate a solid gray frame ─────────────────────────────────────

static std::vector<uint8_t> gray_frame(int w, int h, uint8_t value) {
    return std::vector<uint8_t>(static_cast<std::size_t>(w * h), value);
}

// ── Basic construction ──────────────────────────────────────────────────────

TEST_CASE("motion_detect: default config") {
    motion_detect md;
    CHECK(md.cfg().width == 160);
    CHECK(md.cfg().height == 120);
    CHECK(md.cfg().pixel_threshold == 25);
    CHECK(md.cfg().sensitivity == doctest::Approx(0.02f));
}

TEST_CASE("motion_detect: custom config") {
    motion_detect::config cfg;
    cfg.width = 80;
    cfg.height = 60;
    cfg.pixel_threshold = 50;
    cfg.sensitivity = 0.05f;
    motion_detect md(cfg);
    CHECK(md.cfg().width == 80);
    CHECK(md.cfg().height == 60);
}

// ── First frame never triggers ──────────────────────────────────────────────

TEST_CASE("motion_detect: first frame returns false") {
    motion_detect md;
    md.init();
    auto frame = gray_frame(160, 120, 128);
    float ratio = -1.0f;
    CHECK_FALSE(md.check(frame.data(), frame.size(), ratio));
    CHECK(ratio == 0.0f);
}

// ── Identical frames: no motion ─────────────────────────────────────────────

TEST_CASE("motion_detect: identical frames — no motion") {
    motion_detect md;
    md.init();
    auto frame = gray_frame(160, 120, 128);
    float ratio;

    md.check(frame.data(), frame.size(), ratio);  // first frame
    CHECK_FALSE(md.check(frame.data(), frame.size(), ratio));
    CHECK(ratio == 0.0f);
}

// ── Full change: all pixels differ ──────────────────────────────────────────

TEST_CASE("motion_detect: full change triggers motion") {
    motion_detect md;
    md.init();
    auto frame1 = gray_frame(160, 120, 0);
    auto frame2 = gray_frame(160, 120, 255);
    float ratio;

    md.check(frame1.data(), frame1.size(), ratio);  // baseline
    CHECK(md.check(frame2.data(), frame2.size(), ratio));
    CHECK(ratio == doctest::Approx(1.0f));
}

// ── Below threshold: small change doesn't trigger ───────────────────────────

TEST_CASE("motion_detect: change below pixel threshold") {
    motion_detect md;
    md.init();
    auto frame1 = gray_frame(160, 120, 100);
    auto frame2 = gray_frame(160, 120, 110);  // diff=10, threshold=25
    float ratio;

    md.check(frame1.data(), frame1.size(), ratio);
    CHECK_FALSE(md.check(frame2.data(), frame2.size(), ratio));
    CHECK(ratio == 0.0f);  // no pixel exceeds threshold
}

TEST_CASE("motion_detect: change at threshold boundary") {
    motion_detect md;
    md.init();
    auto frame1 = gray_frame(160, 120, 100);
    auto frame2 = gray_frame(160, 120, 125);  // diff=25, NOT > threshold
    float ratio;

    md.check(frame1.data(), frame1.size(), ratio);
    CHECK_FALSE(md.check(frame2.data(), frame2.size(), ratio));
    CHECK(ratio == 0.0f);

    // Previous frame is now frame2 (125). diff=126-125=1, still not > 25.
    // Reset and test with a clear jump above threshold.
    md.init();
    md.check(frame1.data(), frame1.size(), ratio);  // baseline = 100
    auto frame3 = gray_frame(160, 120, 126);  // diff=26, > threshold
    CHECK(md.check(frame3.data(), frame3.size(), ratio));
    CHECK(ratio == doctest::Approx(1.0f));
}

// ── Partial change: sensitivity threshold ───────────────────────────────────

TEST_CASE("motion_detect: partial change below sensitivity") {
    motion_detect::config cfg;
    cfg.width = 100;
    cfg.height = 100;
    cfg.pixel_threshold = 25;
    cfg.sensitivity = 0.10f;  // 10% must change
    motion_detect md(cfg);
    md.init();

    int npixels = 100 * 100;
    auto frame1 = gray_frame(100, 100, 50);
    auto frame2 = frame1;
    // Change only 5% of pixels (below 10% sensitivity)
    int n_change = npixels * 5 / 100;
    for (int i = 0; i < n_change; i++)
        frame2[static_cast<std::size_t>(i)] = 200;

    float ratio;
    md.check(frame1.data(), frame1.size(), ratio);
    CHECK_FALSE(md.check(frame2.data(), frame2.size(), ratio));
    CHECK(ratio == doctest::Approx(0.05f).epsilon(0.01));
}

TEST_CASE("motion_detect: partial change above sensitivity") {
    motion_detect::config cfg;
    cfg.width = 100;
    cfg.height = 100;
    cfg.pixel_threshold = 25;
    cfg.sensitivity = 0.10f;
    motion_detect md(cfg);
    md.init();

    int npixels = 100 * 100;
    auto frame1 = gray_frame(100, 100, 50);
    auto frame2 = frame1;
    // Change 15% of pixels (above 10% sensitivity)
    int n_change = npixels * 15 / 100;
    for (int i = 0; i < n_change; i++)
        frame2[static_cast<std::size_t>(i)] = 200;

    float ratio;
    md.check(frame1.data(), frame1.size(), ratio);
    CHECK(md.check(frame2.data(), frame2.size(), ratio));
    CHECK(ratio == doctest::Approx(0.15f).epsilon(0.01));
}

// ── Short buffer rejected ───────────────────────────────────────────────────

TEST_CASE("motion_detect: short buffer returns false") {
    motion_detect md;
    md.init();
    uint8_t tiny[10]{};
    float ratio;
    CHECK_FALSE(md.check(tiny, sizeof(tiny), ratio));
    CHECK(ratio == 0.0f);
}

// ── Zone-masked motion detection ────────────────────────────────────────────

TEST_CASE("motion_detect: zone-masked check") {
    motion_detect::config cfg;
    cfg.width = 10;
    cfg.height = 10;
    cfg.pixel_threshold = 10;
    cfg.sensitivity = 0.20f;
    motion_detect md(cfg);
    md.init();

    // Create zone mask: zone 1 = left half (columns 0-4),
    //                    zone 2 = right half (columns 5-9)
    std::vector<uint8_t> mask(100, 0);
    for (int y = 0; y < 10; y++) {
        for (int x = 0; x < 5; x++) mask[static_cast<std::size_t>(y * 10 + x)] = 1;
        for (int x = 5; x < 10; x++) mask[static_cast<std::size_t>(y * 10 + x)] = 2;
    }

    auto frame1 = gray_frame(10, 10, 50);
    auto frame2 = frame1;
    // Change only left half (zone 1)
    for (int y = 0; y < 10; y++)
        for (int x = 0; x < 5; x++)
            frame2[static_cast<std::size_t>(y * 10 + x)] = 200;

    float ratio;
    float zone_activity[2]{};
    md.check_masked(frame1.data(), frame1.size(), mask.data(),
                    zone_activity, 2, ratio);  // baseline

    bool triggered = md.check_masked(frame2.data(), frame2.size(), mask.data(),
                                      zone_activity, 2, ratio);
    CHECK(triggered);
    CHECK(zone_activity[0] == doctest::Approx(1.0f));  // zone 1: all changed
    CHECK(zone_activity[1] == doctest::Approx(0.0f));  // zone 2: nothing changed
    CHECK(ratio == doctest::Approx(0.5f));  // 50% of masked pixels changed
}

// ── Zone mask generation ────────────────────────────────────────────────────

TEST_CASE("motion_detect: generate_zone_mask") {
    // Simple rectangle zone at full frame coords (0,0)-(640,240)
    // mapped to 10x10 analysis grid
    uint16_t vx[] = {0, 640, 640, 0};
    uint16_t vy[] = {0, 0, 240, 240};

    std::vector<uint8_t> mask(100, 0);
    motion_detect::generate_zone_mask(mask.data(), 10, 10,
                                       vx, vy, 4, 0, 640, 480);

    // Top half of 10x10 grid should be zone_id+1 = 1
    // Bottom half should be 0 (outside polygon)
    for (int y = 0; y < 5; y++)
        for (int x = 0; x < 10; x++)
            CHECK(mask[static_cast<std::size_t>(y * 10 + x)] == 1);

    for (int y = 5; y < 10; y++)
        for (int x = 0; x < 10; x++)
            CHECK(mask[static_cast<std::size_t>(y * 10 + x)] == 0);
}

// ── Reinit clears state ─────────────────────────────────────────────────────

TEST_CASE("motion_detect: reinit clears previous frame") {
    motion_detect md;
    md.init();
    auto frame1 = gray_frame(160, 120, 0);
    auto frame2 = gray_frame(160, 120, 255);
    float ratio;

    md.check(frame1.data(), frame1.size(), ratio);
    md.check(frame2.data(), frame2.size(), ratio);
    CHECK(ratio == doctest::Approx(1.0f));

    // Reinit — next check should return false (no previous)
    md.init();
    CHECK_FALSE(md.check(frame2.data(), frame2.size(), ratio));
    CHECK(ratio == 0.0f);
}
