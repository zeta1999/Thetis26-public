/// @file motion_detect.cpp
/// @brief Simple pixel-diff motion detection implementation.

#include "motion_detect.hpp"

#include <cstdio>

namespace demo {

// ── Internal diff computation ───────────────────────────────────────────────

static int count_changed_pixels(const uint8_t* curr, const uint8_t* prev,
                                 int npixels, uint8_t threshold) {
    int changed = 0;
    for (int i = 0; i < npixels; i++) {
        int diff = static_cast<int>(curr[i]) - static_cast<int>(prev[i]);
        if (diff < 0) diff = -diff;
        if (diff > threshold) changed++;
    }
    return changed;
}

// ── Motion check (full frame, raw grayscale input) ──────────────────────────

bool motion_detect::check(const uint8_t* gray, std::size_t gray_len,
                           float& changed_ratio) {
    int npixels = cfg_.width * cfg_.height;
    if (static_cast<int>(gray_len) < npixels) {
        changed_ratio = 0.0f;
        return false;
    }

    if (!has_prev_) {
        prev_.assign(gray, gray + npixels);
        has_prev_ = true;
        changed_ratio = 0.0f;
        return false;
    }

    int changed = count_changed_pixels(gray, prev_.data(), npixels,
                                        cfg_.pixel_threshold);
    prev_.assign(gray, gray + npixels);
    changed_ratio = static_cast<float>(changed) / static_cast<float>(npixels);
    return changed_ratio >= cfg_.sensitivity;
}

// ── Motion check with zone masking ──────────────────────────────────────────

bool motion_detect::check_masked(const uint8_t* gray, std::size_t gray_len,
                                  const uint8_t* zone_mask,
                                  float* zone_activity, int num_zones,
                                  float& changed_ratio) {
    int npixels = cfg_.width * cfg_.height;
    if (static_cast<int>(gray_len) < npixels) {
        changed_ratio = 0.0f;
        return false;
    }

    if (!has_prev_) {
        prev_.assign(gray, gray + npixels);
        has_prev_ = true;
        changed_ratio = 0.0f;
        for (int z = 0; z < num_zones; z++) zone_activity[z] = 0.0f;
        return false;
    }

    // Per-zone pixel counts
    std::vector<int> zone_changed(static_cast<std::size_t>(num_zones), 0);
    std::vector<int> zone_total(static_cast<std::size_t>(num_zones), 0);
    int total_changed = 0;
    int total_masked = 0;

    for (int i = 0; i < npixels; i++) {
        uint8_t zid = zone_mask[i];
        if (zid == 0) continue;

        int zone_idx = zid - 1;
        if (zone_idx >= num_zones) continue;

        zone_total[static_cast<std::size_t>(zone_idx)]++;
        total_masked++;

        int diff = static_cast<int>(gray[i]) - static_cast<int>(prev_[i]);
        if (diff < 0) diff = -diff;
        if (diff > cfg_.pixel_threshold) {
            zone_changed[static_cast<std::size_t>(zone_idx)]++;
            total_changed++;
        }
    }

    prev_.assign(gray, gray + npixels);

    for (int z = 0; z < num_zones; z++) {
        if (zone_total[static_cast<std::size_t>(z)] > 0)
            zone_activity[z] = static_cast<float>(zone_changed[static_cast<std::size_t>(z)]) /
                               static_cast<float>(zone_total[static_cast<std::size_t>(z)]);
        else
            zone_activity[z] = 0.0f;
    }

    changed_ratio = total_masked > 0
        ? static_cast<float>(total_changed) / static_cast<float>(total_masked)
        : 0.0f;
    return changed_ratio >= cfg_.sensitivity;
}

// ── Generate zone mask from polygon ─────────────────────────────────────────

void motion_detect::generate_zone_mask(uint8_t* mask, int width, int height,
                                        const uint16_t* zone_vx, const uint16_t* zone_vy,
                                        uint8_t num_vertices, uint8_t zone_id,
                                        uint16_t frame_width, uint16_t frame_height) {
    for (int y = 0; y < height; y++) {
        uint16_t fy = static_cast<uint16_t>(y * frame_height / height);
        for (int x = 0; x < width; x++) {
            uint16_t fx = static_cast<uint16_t>(x * frame_width / width);
            if (point_in_polygon(fx, fy, zone_vx, zone_vy,
                                 static_cast<int>(num_vertices))) {
                mask[y * width + x] = zone_id + 1;
            }
        }
    }
}

} // namespace demo
