#pragma once

/// @file motion_detect.hpp
/// @brief Simple pixel-diff motion detection with zone masking.
///
/// ## Algorithm
///
/// 1. Decode JPEG → grayscale at 160×120 (fast, low-memory)
/// 2. Compute absolute pixel difference against previous frame
/// 3. Count pixels exceeding a configurable threshold
/// 4. If changed-pixel ratio > sensitivity, fire motion trigger
/// 5. Optional zone mask: only count pixels within active trigger zones
///
/// ## Performance
///
/// At 160×120 = 19200 pixels, the diff+threshold loop takes ~10 µs
/// on ARM Cortex-A76 class cores. JPEG decode dominates at ~1-2 ms.
///
/// ## Integration
///
/// sensor_node calls motion_detect::check() on each camera frame.
/// If motion is detected and a zone mask is active, the motion event
/// includes which zones had above-threshold activity.

#include "protocol.hpp"

#include <cstdint>
#include <cstddef>
#include <vector>

namespace demo {

class motion_detect {
public:
    /// Configuration
    struct config {
        int      width{160};           // analysis resolution
        int      height{120};          // analysis resolution
        uint8_t  pixel_threshold{25};  // per-pixel diff threshold (0-255)
        float    sensitivity{0.02f};   // fraction of pixels that must change
    };

    motion_detect() = default;
    explicit motion_detect(config cfg) : cfg_(cfg) {}

    /// Initialize or reinitialize with current config.
    void init() {
        prev_.assign(static_cast<std::size_t>(cfg_.width) * static_cast<std::size_t>(cfg_.height), 0);
        has_prev_ = false;
    }

    /// Check a grayscale frame for motion.
    /// Input: raw grayscale pixels at cfg.width × cfg.height resolution.
    /// Returns true if motion detected. changed_ratio is set to the fraction
    /// of pixels that exceeded the threshold.
    bool check(const uint8_t* gray, std::size_t gray_len, float& changed_ratio);

    /// Check with zone mask. zone_mask is a width×height array of zone IDs
    /// (0 = no zone, 1-16 = zone ID). Only masked pixels are counted.
    /// zone_activity[i] is set to the fraction of changed pixels in zone i.
    bool check_masked(const uint8_t* gray, std::size_t gray_len,
                      const uint8_t* zone_mask,
                      float* zone_activity, int num_zones,
                      float& changed_ratio);

    /// Generate a zone mask from trigger_zone polygons.
    /// Output: width×height array where each pixel = zone_id+1, or 0.
    static void generate_zone_mask(uint8_t* mask, int width, int height,
                                    const uint16_t* zone_vx, const uint16_t* zone_vy,
                                    uint8_t num_vertices, uint8_t zone_id,
                                    uint16_t frame_width, uint16_t frame_height);

    const config& cfg() const { return cfg_; }

private:
    config cfg_;
    std::vector<uint8_t> prev_;
    bool has_prev_{false};
};

} // namespace demo
