#pragma once

/// @file dbnet_detector.hpp
/// @brief DBNet text detection via NCNN (PaddleOCR PP-OCRv3 Det).
///
/// ## Algorithm
///
/// DBNet (Differentiable Binarization Network) detects text regions in images.
/// The PP-OCRv3 det model outputs a probability map which is binarized and
/// processed to extract text bounding boxes.
///
/// ## Pipeline
///
///   1. Resize input to max 960px (maintain aspect ratio, pad to 32-multiple)
///   2. Normalize: mean=[0.485,0.456,0.406]*255, std=[0.229,0.224,0.225]*255
///   3. NCNN inference → probability map (H×W, float)
///   4. Binarize at threshold 0.3
///   5. Connected Component Labeling (2-pass union-find, no OpenCV needed)
///   6. Extract axis-aligned bounding boxes from components
///   7. Filter by minimum area (100 pixels)
///
/// ## Connected Component Labeling (CCL)
///
/// Uses a classic 2-pass union-find (Hoshen-Kopelman) algorithm:
///   Pass 1: Scan left-to-right, top-to-bottom. Assign labels, merge neighbors.
///   Pass 2: Flatten labels via path compression.
///   This avoids any dependency on OpenCV's findContours().
///
/// ## Dependencies
///
///   - NCNN 20260113 (BSD-3-Clause)
///   - PP-OCRv3 Det model (Apache-2.0, PaddlePaddle)
///   - stb_image for JPEG decode (public domain)

#include "protocol.hpp"

#include <cstdint>
#include <cstddef>
#include <vector>

#ifdef THETIS_HAS_NCNN

#include <ncnn/net.h>

#ifdef __ANDROID__
#include <android/asset_manager.h>
#endif

namespace demo {

/// A detected text region (axis-aligned bounding box).
struct text_region {
    uint16_t x, y, w, h;   // bounding box in original image coordinates
    float    score;         // average probability within the region
};

class dbnet_detector {
public:
    dbnet_detector() = default;

    /// Load model from Android assets.
    bool load(AAssetManager* mgr);

    /// Load model from filesystem.
    bool load(const char* model_dir);

    /// Detect text regions in a JPEG image.
    /// Returns detected text bounding boxes.
    std::vector<text_region> detect(const uint8_t* jpeg_data,
                                     std::size_t jpeg_len) const;

    bool loaded() const { return loaded_; }

private:
    /// 2-pass union-find CCL on a binary image.
    /// Returns label map and number of labels.
    static int connected_components(const uint8_t* binary, int w, int h,
                                     std::vector<int>& labels);

    /// Extract bounding boxes from label map.
    static std::vector<text_region> extract_boxes(const std::vector<int>& labels,
                                                   const float* prob_map,
                                                   int w, int h,
                                                   float scale_x, float scale_y,
                                                   int min_area);

    static constexpr int kMaxSide = 960;
    static constexpr float kBinaryThreshold = 0.3f;
    static constexpr int kMinArea = 100;
    // ImageNet normalization (PP-OCRv3 det uses this)
    static constexpr float kMean[3] = {0.485f * 255.f, 0.456f * 255.f, 0.406f * 255.f};
    static constexpr float kNorm[3] = {1.f / (0.229f * 255.f), 1.f / (0.224f * 255.f), 1.f / (0.225f * 255.f)};

    ncnn::Net net_;
    bool loaded_{false};
};

} // namespace demo

#endif // THETIS_HAS_NCNN
