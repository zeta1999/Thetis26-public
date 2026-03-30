#pragma once

/// @file ncnn_detector.hpp
/// @brief NCNN-based object detector for on-device ML inference.
///
/// Replaces fake_detector when real camera frames are available.
/// Uses NanoDet-m (COCO 80-class, 416×416) via NCNN for person/vehicle
/// detection. JPEG frames are decoded with stb_image (no OpenCV).
///
/// ## Algorithm
///
/// NanoDet is an anchor-free FCOS-style detector with a ShuffleNetV2 backbone.
/// It produces classification + distance predictions at 3 feature strides
/// (8, 16, 32). Each grid cell predicts class scores and 4 distances
/// (left, top, right, bottom) from the cell center, decoded via softmax
/// over discrete distance bins (reg_max=7 → 8 bins).
///
/// Preprocessing: JPEG → RGB → resize (keep aspect, pad to 32-multiple) →
///   BGR → subtract mean → multiply norm.
/// Postprocessing: generate proposals per stride → NMS → map to detection_entry.
///
/// COCO class mapping:
///   person (0) → detect_class::person
///   bicycle(1), car(2), motorcycle(3), bus(5), truck(7) → detect_class::vehicle
///   All others → ignored
///
/// ## Dependencies
///
/// - NCNN 20260113 (BSD-3-Clause, Tencent)
/// - stb_image v2.30 (public domain, Sean Barrett)
/// - NanoDet-m-416 model (Apache-2.0, RangiLyu)
///
/// Only compiled when THETIS_HAS_NCNN is defined (Android NDK builds).

#include "protocol.hpp"

#include <cstdint>
#include <cstddef>

#ifdef THETIS_HAS_NCNN

#include <ncnn/net.h>

#ifdef __ANDROID__
#include <android/asset_manager.h>
#endif

namespace demo {

class ncnn_detector {
public:
    ncnn_detector();
    ~ncnn_detector() = default;

    /// Load model from Android AssetManager.
    bool load(AAssetManager* mgr);

    /// Load model from filesystem path (for desktop testing).
    bool load(const char* model_dir);

    /// Detect objects in a JPEG image.
    /// Returns number of detections written to dets[] (up to max_dets).
    /// JPEG is decoded internally via stb_image.
    uint8_t detect(const uint8_t* jpeg_data, std::size_t jpeg_len,
                   detection_entry* dets, uint8_t max_dets);

    /// Check if model is loaded and ready.
    bool loaded() const { return loaded_; }

private:
    struct bbox {
        float x0, y0, x1, y1;
        int label;
        float score;
    };

    void generate_proposals(const ncnn::Mat& cls_pred, const ncnn::Mat& dis_pred,
                            int stride, const ncnn::Mat& in_pad,
                            float prob_threshold);
    void nms(float nms_threshold);

    static constexpr int kTargetSize = 416;
    static constexpr float kMeanVals[3] = {103.53f, 116.28f, 123.675f};
    static constexpr float kNormVals[3] = {1.f / 57.375f, 1.f / 57.12f, 1.f / 58.395f};
    static constexpr float kProbThreshold = 0.35f;
    static constexpr float kNmsThreshold = 0.5f;

    ncnn::Net net_;
    ncnn::UnlockedPoolAllocator blob_alloc_;
    ncnn::PoolAllocator workspace_alloc_;
    bool loaded_{false};

    // Reusable proposal buffer (avoids per-frame allocation)
    std::vector<bbox> proposals_;
    std::vector<int> picked_;
};

} // namespace demo

#endif // THETIS_HAS_NCNN
