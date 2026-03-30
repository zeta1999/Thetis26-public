#pragma once

/// @file plate_ocr.hpp
/// @brief Korean license plate OCR via NCNN (PaddleOCR PP-OCRv3 CRNN).
///
/// ## Pipeline
///
/// 1. NanoDet detects vehicles in camera frame (ncnn_detector, A7)
/// 2. Heuristic crop: plate region = lower 40% of vehicle bbox
/// 3. CRNN text recognition runs on the cropped plate region
/// 4. CTC greedy decode maps network output → Korean plate text
///
/// ## Korean plate format
///
///   Old: `12가3456`  (2 digits + syllable + 4 digits)
///   New: `123가4567` (3 digits + syllable + 4 digits)
///
///   ~40 valid syllables: 가나다라마 거너더러머 버서어저 고노도로모
///   보소오조 구누두루무 부수우주 아바사자 하허호 배
///
/// ## Models
///
///   - ch_PP-OCRv3_rec_infer.{param,bin} — CRNN recognizer (10 MB, Apache-2.0)
///   - ppocr_keys_v1.txt — character dictionary (6624 chars, Chinese+digits)
///   - plate_keys_kr.txt — Korean plate subset (41 chars, for validation)
///
/// ## Dependencies
///
///   - NCNN 20260113 (BSD-3), stb_image (public domain)
///   - PaddleOCR PP-OCRv3 (Apache-2.0, PaddlePaddle)

#include "dbnet_detector.hpp"
#include "protocol.hpp"

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

#ifdef THETIS_HAS_NCNN

#include <ncnn/net.h>

#ifdef __ANDROID__
#include <android/asset_manager.h>
#endif

namespace demo {

/// Result of plate OCR on one detected region.
struct plate_result {
    std::string text;       ///< Recognized plate text (UTF-8)
    float confidence;       ///< Average character confidence (0-1)
    uint16_t cx, cy, w, h;  ///< Plate region in frame coordinates
};

class plate_ocr {
public:
    plate_ocr() = default;

    /// Load CRNN model from Android assets.
    bool load(AAssetManager* mgr);

    /// Load CRNN model from filesystem.
    bool load(const char* model_dir);

    /// Recognize text in a cropped plate image (BGR pixels, width × height × 3).
    /// Returns recognized text and confidence.
    plate_result recognize(const uint8_t* bgr, int width, int height) const;

    /// Full pipeline: extract plate region from JPEG frame using vehicle bbox,
    /// run OCR, return result. bbox is the vehicle detection in frame coords.
    plate_result detect_and_read(const uint8_t* jpeg, std::size_t jpeg_len,
                                  uint16_t veh_cx, uint16_t veh_cy,
                                  uint16_t veh_w, uint16_t veh_h) const;

    bool loaded() const { return loaded_; }

    /// Validate Korean plate format: 2-3 digits + Korean syllable + 4 digits.
    /// Returns true if text matches the expected format.
    static bool validate_korean_plate(const std::string& text);

    /// Full pipeline with DBNet: detect text regions first, then OCR each.
    /// More accurate than heuristic crop. Requires dbnet_detector to be loaded.
    std::vector<plate_result> detect_and_read_dbnet(
        const uint8_t* jpeg, std::size_t jpeg_len,
        const dbnet_detector& dbnet,
        uint16_t veh_cx, uint16_t veh_cy,
        uint16_t veh_w, uint16_t veh_h) const;

private:
    /// CTC greedy decode: find best character per timestep, skip blanks/duplicates.
    std::pair<std::string, float> ctc_decode(const float* output,
                                              int timesteps, int num_classes) const;

    /// Load character dictionary from file or asset.
    bool load_keys(const char* path);
    bool load_keys_asset(AAssetManager* mgr, const char* name);

    ncnn::Net rec_net_;
    std::vector<std::string> keys_;
    bool loaded_{false};

    static constexpr int kRecHeight = 48;  // PP-OCRv3 rec input height
    static constexpr float kMean[3] = {127.5f, 127.5f, 127.5f};
    static constexpr float kNorm[3] = {1.0f / 127.5f, 1.0f / 127.5f, 1.0f / 127.5f};
};

} // namespace demo

#endif // THETIS_HAS_NCNN
