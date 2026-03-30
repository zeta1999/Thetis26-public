/// @file plate_ocr.cpp
/// @brief Korean plate OCR implementation using PaddleOCR CRNN via NCNN.

#ifdef THETIS_HAS_NCNN

#include "plate_ocr.hpp"
#include "dbnet_detector.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

// stb_image for JPEG decoding (implementation already in ncnn_detector.cpp)
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "stb_image.h"

namespace demo {

// ── Load model (Android AssetManager) ────────────────────────────────────────

bool plate_ocr::load(AAssetManager* mgr) {
    rec_net_.clear();

    rec_net_.opt = ncnn::Option();
    rec_net_.opt.num_threads = 2;
    rec_net_.opt.use_local_pool_allocator = false;

    // Try Korean model first, fall back to Chinese
    bool korean = (rec_net_.load_param(mgr, "korean_PP-OCRv3_rec.param") == 0 &&
                   rec_net_.load_model(mgr, "korean_PP-OCRv3_rec.bin") == 0);

    if (korean) {
        if (!load_keys_asset(mgr, "korean_PP-OCRv3_keys.txt")) {
            std::fprintf(stderr, "plate_ocr: korean keys missing, falling back to chinese\n");
            korean = false;
            rec_net_.clear();
            rec_net_.opt.num_threads = 2;
            rec_net_.opt.use_local_pool_allocator = false;
        }
    }

    if (!korean) {
        if (rec_net_.load_param(mgr, "ch_PP-OCRv3_rec_infer.param") != 0) {
            std::fprintf(stderr, "plate_ocr: failed to load rec param\n");
            return false;
        }
        if (rec_net_.load_model(mgr, "ch_PP-OCRv3_rec_infer.bin") != 0) {
            std::fprintf(stderr, "plate_ocr: failed to load rec model\n");
            return false;
        }

        if (!load_keys_asset(mgr, "ppocr_keys_v1.txt")) {
            std::fprintf(stderr, "plate_ocr: failed to load keys\n");
            return false;
        }
    }

    loaded_ = true;
    std::fprintf(stderr, "plate_ocr: loaded %s model (keys=%zu)\n",
                 korean ? "korean" : "chinese", keys_.size());
    return true;
}

// ── Load model (filesystem) ──────────────────────────────────────────────────

bool plate_ocr::load(const char* model_dir) {
    rec_net_.clear();

    rec_net_.opt = ncnn::Option();
    rec_net_.opt.num_threads = 2;

    std::string base = std::string(model_dir);

    // Try Korean model first, fall back to Chinese
    bool korean = (rec_net_.load_param((base + "/korean_PP-OCRv3_rec.param").c_str()) == 0 &&
                   rec_net_.load_model((base + "/korean_PP-OCRv3_rec.bin").c_str()) == 0 &&
                   load_keys((base + "/korean_PP-OCRv3_keys.txt").c_str()));

    if (!korean) {
        rec_net_.clear();
        rec_net_.opt.num_threads = 2;

        if (rec_net_.load_param((base + "/ch_PP-OCRv3_rec_infer.param").c_str()) != 0)
            return false;
        if (rec_net_.load_model((base + "/ch_PP-OCRv3_rec_infer.bin").c_str()) != 0)
            return false;
        if (!load_keys((base + "/ppocr_keys_v1.txt").c_str()))
            return false;
    }

    loaded_ = true;
    std::fprintf(stderr, "plate_ocr: loaded %s model (keys=%zu)\n",
                 korean ? "korean" : "chinese", keys_.size());
    return true;
}

// ── Load character dictionary ────────────────────────────────────────────────

bool plate_ocr::load_keys(const char* path) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return false;

    keys_.clear();
    std::string line;
    while (std::getline(ifs, line))
        keys_.push_back(line);

    return !keys_.empty();
}

bool plate_ocr::load_keys_asset(AAssetManager* mgr, const char* name) {
    AAsset* asset = AAssetManager_open(mgr, name, AASSET_MODE_BUFFER);
    if (!asset) return false;

    const char* data = static_cast<const char*>(AAsset_getBuffer(asset));
    off_t len = AAsset_getLength(asset);

    keys_.clear();
    std::istringstream iss(std::string(data, len));
    std::string line;
    while (std::getline(iss, line))
        keys_.push_back(line);

    AAsset_close(asset);
    return !keys_.empty();
}

// ── CTC greedy decode ────────────────────────────────────────────────────────

std::pair<std::string, float> plate_ocr::ctc_decode(
    const float* output, int timesteps, int num_classes) const
{
    std::string text;
    std::vector<float> scores;
    int prev_idx = -1;
    const int blank_idx = 0;  // CTC blank token

    for (int t = 0; t < timesteps; t++) {
        const float* row = output + t * num_classes;

        // Find argmax
        int best_idx = 0;
        float best_score = row[0];
        for (int c = 1; c < num_classes; c++) {
            if (row[c] > best_score) {
                best_score = row[c];
                best_idx = c;
            }
        }

        // CTC decode: skip blanks and consecutive duplicates
        if (best_idx != blank_idx && best_idx != prev_idx) {
            if (best_idx >= 0 && best_idx < static_cast<int>(keys_.size())) {
                text.append(keys_[best_idx]);
                scores.push_back(best_score);
            }
        }
        prev_idx = best_idx;
    }

    float avg_conf = 0.0f;
    if (!scores.empty()) {
        for (float s : scores) avg_conf += s;
        avg_conf /= scores.size();
    }

    return {text, avg_conf};
}

// ── Recognize text in a cropped plate image ──────────────────────────────────

plate_result plate_ocr::recognize(const uint8_t* bgr, int width, int height) const {
    if (!loaded_ || width <= 0 || height <= 0)
        return {"", 0.0f, 0, 0, 0, 0};

    // Resize to target height, maintaining aspect ratio
    float ratio = static_cast<float>(kRecHeight) / height;
    int rsz_w = static_cast<int>(width * ratio);
    if (rsz_w <= 0) rsz_w = 1;

    ncnn::Mat blob = ncnn::Mat::from_pixels_resize(
        bgr, ncnn::Mat::PIXEL_BGR, width, height, rsz_w, kRecHeight);

    const float mean[3] = {kMean[0], kMean[1], kMean[2]};
    const float norm[3] = {kNorm[0], kNorm[1], kNorm[2]};
    blob.substract_mean_normalize(mean, norm);

    // Run CRNN inference
    ncnn::Extractor ex = rec_net_.create_extractor();
    ex.set_light_mode(true);
    ex.input("input", blob);

    ncnn::Mat out;
    ex.extract("output", out);

    // CTC decode
    auto [text, confidence] = ctc_decode(
        reinterpret_cast<const float*>(out.data), out.h, out.w);

    return {text, confidence, 0, 0, 0, 0};
}

// ── Full pipeline: JPEG + vehicle bbox → plate text ──────────────────────────

plate_result plate_ocr::detect_and_read(
    const uint8_t* jpeg, std::size_t jpeg_len,
    uint16_t veh_cx, uint16_t veh_cy,
    uint16_t veh_w, uint16_t veh_h) const
{
    if (!loaded_) return {"", 0.0f, 0, 0, 0, 0};

    // Decode JPEG
    int img_w = 0, img_h = 0, img_c = 0;
    unsigned char* rgb = stbi_load_from_memory(
        jpeg, static_cast<int>(jpeg_len), &img_w, &img_h, &img_c, 3);
    if (!rgb) return {"", 0.0f, 0, 0, 0, 0};

    // Heuristic plate crop: lower 40% of vehicle bounding box,
    // centered horizontally, 80% of vehicle width
    int vx = veh_cx - veh_w / 2;
    int vy = veh_cy - veh_h / 2;
    int vw = veh_w;
    int vh = veh_h;

    // Plate region within vehicle bbox
    int plate_x = vx + vw / 10;  // 10% inset from left
    int plate_y = vy + vh * 6 / 10;  // lower 40%
    int plate_w = vw * 8 / 10;  // 80% of vehicle width
    int plate_h = vh * 35 / 100;  // 35% of vehicle height

    // Clamp to image bounds
    plate_x = std::max(0, std::min(plate_x, img_w - 1));
    plate_y = std::max(0, std::min(plate_y, img_h - 1));
    plate_w = std::min(plate_w, img_w - plate_x);
    plate_h = std::min(plate_h, img_h - plate_y);

    if (plate_w < 10 || plate_h < 5) {
        stbi_image_free(rgb);
        return {"", 0.0f, 0, 0, 0, 0};
    }

    // Extract plate crop (RGB → BGR for NCNN)
    // The image is stored row-major RGB, we need to extract a sub-rect
    std::vector<uint8_t> crop(plate_w * plate_h * 3);
    for (int y = 0; y < plate_h; y++) {
        const uint8_t* src_row = rgb + ((plate_y + y) * img_w + plate_x) * 3;
        uint8_t* dst_row = crop.data() + y * plate_w * 3;
        for (int x = 0; x < plate_w; x++) {
            // RGB → BGR
            dst_row[x * 3 + 0] = src_row[x * 3 + 2];
            dst_row[x * 3 + 1] = src_row[x * 3 + 1];
            dst_row[x * 3 + 2] = src_row[x * 3 + 0];
        }
    }

    stbi_image_free(rgb);

    // Run recognition on the crop
    auto result = recognize(crop.data(), plate_w, plate_h);
    result.cx = static_cast<uint16_t>(plate_x + plate_w / 2);
    result.cy = static_cast<uint16_t>(plate_y + plate_h / 2);
    result.w = static_cast<uint16_t>(plate_w);
    result.h = static_cast<uint16_t>(plate_h);

    return result;
}

// ── Full pipeline with DBNet text detection ─────────────────────────────────

std::vector<plate_result> plate_ocr::detect_and_read_dbnet(
    const uint8_t* jpeg, std::size_t jpeg_len,
    const dbnet_detector& dbnet,
    uint16_t veh_cx, uint16_t veh_cy,
    uint16_t veh_w, uint16_t veh_h) const
{
    std::vector<plate_result> results;
    if (!loaded_ || !dbnet.loaded()) return results;

    // Decode JPEG
    int img_w = 0, img_h = 0, img_c = 0;
    unsigned char* rgb = stbi_load_from_memory(
        jpeg, static_cast<int>(jpeg_len), &img_w, &img_h, &img_c, 3);
    if (!rgb) return results;

    // Vehicle bounding box
    int vx = veh_cx - veh_w / 2;
    int vy = veh_cy - veh_h / 2;

    // Run DBNet on the full JPEG to find text regions
    auto text_regions = dbnet.detect(jpeg, jpeg_len);

    // Filter: only keep text regions that overlap with the vehicle bbox
    for (const auto& tr : text_regions) {
        // Check if this text region is within or near the vehicle bbox
        int tcx = tr.x + tr.w / 2;
        int tcy = tr.y + tr.h / 2;

        // Must be within expanded vehicle region (lower 60%)
        int veh_bottom = vy + static_cast<int>(veh_h);
        int veh_right = vx + static_cast<int>(veh_w);
        if (tcx < vx - 20 || tcx > veh_right + 20) continue;
        if (tcy < vy + static_cast<int>(veh_h) * 3 / 10) continue;
        if (tcy > veh_bottom + 20) continue;

        // Text region aspect ratio: plates are wider than tall
        float aspect = static_cast<float>(tr.w) / std::max(1.0f, static_cast<float>(tr.h));
        if (aspect < 1.5f || aspect > 8.0f) continue;
        if (tr.w < 20 || tr.h < 8) continue;

        // Extract crop (RGB → BGR for NCNN)
        int cx = std::max(0, static_cast<int>(tr.x));
        int cy_crop = std::max(0, static_cast<int>(tr.y));
        int cw = std::min(static_cast<int>(tr.w), img_w - cx);
        int ch = std::min(static_cast<int>(tr.h), img_h - cy_crop);
        if (cw < 10 || ch < 5) continue;

        std::vector<uint8_t> crop(static_cast<std::size_t>(cw * ch * 3));
        for (int row = 0; row < ch; row++) {
            const uint8_t* src = rgb + ((cy_crop + row) * img_w + cx) * 3;
            uint8_t* dst = crop.data() + row * cw * 3;
            for (int col = 0; col < cw; col++) {
                // RGB → BGR
                dst[col * 3 + 0] = src[col * 3 + 2];
                dst[col * 3 + 1] = src[col * 3 + 1];
                dst[col * 3 + 2] = src[col * 3 + 0];
            }
        }

        auto pr = recognize(crop.data(), cw, ch);
        if (!pr.text.empty() && pr.confidence > 0.3f) {
            pr.cx = static_cast<uint16_t>(cx + cw / 2);
            pr.cy = static_cast<uint16_t>(cy_crop + ch / 2);
            pr.w = static_cast<uint16_t>(cw);
            pr.h = static_cast<uint16_t>(ch);
            results.push_back(pr);
        }
    }

    stbi_image_free(rgb);
    return results;
}

// ── Korean plate format validation ──────────────────────────────────────────
// Old format: 12가3456   (2 digits + Korean syllable + 4 digits = 7 chars)
// New format: 123가4567  (3 digits + Korean syllable + 4 digits = 8 chars)
// Valid syllables: ~31 used on Korean plates (가나다라마 etc.)

bool plate_ocr::validate_korean_plate(const std::string& text) {
    // Korean plate text is UTF-8. Korean syllables are 3 bytes each.
    // Digits are 1 byte each.
    // Total byte length: old = 2 + 3 + 4 = 9, new = 3 + 3 + 4 = 10.
    if (text.size() < 9 || text.size() > 10) return false;

    const auto* p = reinterpret_cast<const uint8_t*>(text.data());
    std::size_t len = text.size();
    std::size_t pos = 0;

    // Leading digits (2 or 3)
    int n_digits = 0;
    while (pos < len && p[pos] >= '0' && p[pos] <= '9') {
        n_digits++;
        pos++;
    }
    if (n_digits < 2 || n_digits > 3) return false;

    // Korean syllable (3 bytes in UTF-8: 0xEA-0xED range for Hangul)
    if (pos + 3 > len) return false;
    // Hangul Syllables block: U+AC00–U+D7A3
    // UTF-8: 0xEA 0xB0 0x80 to 0xED 0x9E 0xA3
    if (p[pos] < 0xEA || p[pos] > 0xED) return false;
    if ((p[pos + 1] & 0xC0) != 0x80) return false;
    if ((p[pos + 2] & 0xC0) != 0x80) return false;
    pos += 3;

    // Trailing 4 digits
    int tail_digits = 0;
    while (pos < len && p[pos] >= '0' && p[pos] <= '9') {
        tail_digits++;
        pos++;
    }
    if (tail_digits != 4) return false;
    if (pos != len) return false;

    return true;
}

} // namespace demo

#endif // THETIS_HAS_NCNN
