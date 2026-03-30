#pragma once

/// @file pose_estimator.hpp
/// @brief MoveNet Lightning pose estimation via NCNN.
///
/// ## Algorithm
///
/// MoveNet Lightning is a single-person bottom-up pose estimation model.
/// It detects 17 COCO keypoints: nose, eyes, ears, shoulders, elbows,
/// wrists, hips, knees, ankles.
///
/// ## Input
///
/// - 192×192 RGB, normalized to [0,1] (divide by 255)
/// - Single person only (returns highest-confidence skeleton)
///
/// ## Output
///
/// - 17 keypoints × [y, x, confidence] = 51 floats
/// - Coordinates are normalized [0,1] relative to input crop
///
/// ## COCO Keypoint Order
///
///   0: nose          1: left_eye      2: right_eye
///   3: left_ear      4: right_ear     5: left_shoulder
///   6: right_shoulder 7: left_elbow   8: right_elbow
///   9: left_wrist    10: right_wrist  11: left_hip
///  12: right_hip     13: left_knee    14: right_knee
///  15: left_ankle    16: right_ankle
///
/// ## Dependencies
///
///   - NCNN 20260113 (BSD-3-Clause)
///   - MoveNet Lightning model (Apache-2.0, Google)
///   - stb_image for JPEG decode (public domain)

#include "protocol.hpp"

#include <cstdint>
#include <cstddef>
#include <array>

#ifdef THETIS_HAS_NCNN

#include <ncnn/net.h>

#ifdef __ANDROID__
#include <android/asset_manager.h>
#endif

namespace demo {

inline constexpr int kNumKeypoints = 17;

struct keypoint {
    float x, y;        // pixel coordinates in frame
    float confidence;   // 0-1
};

struct pose_result {
    std::array<keypoint, kNumKeypoints> keypoints;
    float overall_confidence;   // average of valid keypoints
    int   num_valid;            // keypoints with conf > threshold
};

/// Keypoint names for logging/display.
inline const char* keypoint_name(int idx) {
    static const char* names[] = {
        "nose", "left_eye", "right_eye", "left_ear", "right_ear",
        "left_shoulder", "right_shoulder", "left_elbow", "right_elbow",
        "left_wrist", "right_wrist", "left_hip", "right_hip",
        "left_knee", "right_knee", "left_ankle", "right_ankle"
    };
    if (idx >= 0 && idx < kNumKeypoints) return names[idx];
    return "unknown";
}

class pose_estimator {
public:
    pose_estimator() = default;

    /// Load model from Android assets.
    bool load(AAssetManager* mgr);

    /// Load model from filesystem.
    bool load(const char* model_dir);

    /// Estimate pose from a JPEG image.
    /// Returns pose with keypoints in frame coordinates.
    pose_result estimate(const uint8_t* jpeg_data, std::size_t jpeg_len) const;

    bool loaded() const { return loaded_; }

private:
    static constexpr int kInputSize = 192;
    static constexpr float kConfThreshold = 0.3f;

    ncnn::Net net_;
    bool loaded_{false};
};

} // namespace demo

#endif // THETIS_HAS_NCNN
