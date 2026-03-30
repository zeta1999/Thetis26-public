#pragma once

/// @file fake_ml.hpp
/// @brief Fake ML models for the sensor network demo.
///
/// These are trivial threshold/random detectors. Real deployments
/// would run TFLite or similar on the sensor node.

#include "protocol.hpp"

#include <cstdint>
#include <random>

namespace demo {

/// Threshold detector for scalar sensors.
/// Triggers when temperature > 30 C or humidity > 80%.
struct threshold_detector {
    bool check(sensor_type subtype, float value) const {
        if (subtype == sensor_type::temperature) return value > 30.0f;
        if (subtype == sensor_type::humidity) return value > 80.0f;
        return false;
    }

    trigger_type type() const { return trigger_type::threshold; }
    uint8_t confidence() const { return 85; }
};

/// Motion detector for camera frames.
/// Triggers randomly (~10% of frames) to simulate pixel-diff detection.
class motion_detector {
public:
    explicit motion_detector(uint32_t seed = 1337)
        : rng_(seed), dist_(0.0f, 1.0f) {}

    bool check() {
        return dist_(rng_) < 0.10f;  // 10% trigger rate
    }

    trigger_type type() const { return trigger_type::motion_detected; }
    uint8_t confidence() const { return 72; }

private:
    std::mt19937 rng_;
    std::uniform_real_distribution<float> dist_;
};

/// Person detector: 5% of motion triggers escalate to person detection.
class person_detector {
public:
    explicit person_detector(uint32_t seed = 2749)
        : rng_(seed), dist_(0.0f, 1.0f) {}

    bool check() {
        return dist_(rng_) < 0.05f;
    }

    trigger_type type() const { return trigger_type::person_detected; }
    uint8_t confidence() const { return 91; }

private:
    std::mt19937 rng_;
    std::uniform_real_distribution<float> dist_;
};

/// Fake object detector: generates random bounding boxes for zone evaluation.
/// Simulates a lightweight on-device ML model producing detections per frame.
class fake_detector {
public:
    explicit fake_detector(uint32_t seed = 4919)
        : rng_(seed), det_dist_(0.0f, 1.0f),
          x_dist_(80, 560), y_dist_(60, 420),  // within 640×480 frame
          w_dist_(30, 120), h_dist_(40, 160) {}

    /// Generate detections for one frame. Returns count written to dets[].
    /// max_dets should be <= kMaxDetections (16).
    uint8_t detect(detection_entry* dets, uint8_t max_dets) {
        uint8_t n = 0;
        // ~30% chance of at least one person detection per frame
        if (det_dist_(rng_) < 0.30f && n < max_dets) {
            dets[n].class_id   = static_cast<uint8_t>(detect_class::person);
            dets[n].confidence = static_cast<uint8_t>(60 + rng_() % 35);  // 60-94
            dets[n].cx = static_cast<uint16_t>(x_dist_(rng_));
            dets[n].cy = static_cast<uint16_t>(y_dist_(rng_));
            dets[n].w  = static_cast<uint16_t>(w_dist_(rng_));
            dets[n].h  = static_cast<uint16_t>(h_dist_(rng_));
            ++n;
        }
        // ~10% chance of a vehicle
        if (det_dist_(rng_) < 0.10f && n < max_dets) {
            dets[n].class_id   = static_cast<uint8_t>(detect_class::vehicle);
            dets[n].confidence = static_cast<uint8_t>(50 + rng_() % 40);
            dets[n].cx = static_cast<uint16_t>(x_dist_(rng_));
            dets[n].cy = static_cast<uint16_t>(y_dist_(rng_));
            dets[n].w  = static_cast<uint16_t>(w_dist_(rng_));
            dets[n].h  = static_cast<uint16_t>(h_dist_(rng_));
            ++n;
        }
        return n;
    }

private:
    std::mt19937 rng_;
    std::uniform_real_distribution<float> det_dist_;
    std::uniform_int_distribution<int>    x_dist_, y_dist_;
    std::uniform_int_distribution<int>    w_dist_, h_dist_;
};

} // namespace demo
