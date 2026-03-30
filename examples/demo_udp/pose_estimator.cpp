/// @file pose_estimator.cpp
/// @brief MoveNet Lightning pose estimation via NCNN.

#ifdef THETIS_HAS_NCNN

#include "pose_estimator.hpp"

#include <cstdio>
#include <cstring>

// stb_image (implementation in ncnn_detector.cpp)
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "stb_image.h"

namespace demo {

// ── Load model (Android) ────────────────────────────────────────────────────

bool pose_estimator::load(AAssetManager* mgr) {
    net_.clear();
    net_.opt = ncnn::Option();
    net_.opt.num_threads = 2;
    net_.opt.use_local_pool_allocator = false;

    if (net_.load_param(mgr, "movenet_lightning.param") != 0) {
        std::fprintf(stderr, "pose: failed to load param\n");
        return false;
    }
    if (net_.load_model(mgr, "movenet_lightning.bin") != 0) {
        std::fprintf(stderr, "pose: failed to load model\n");
        return false;
    }

    loaded_ = true;
    std::fprintf(stderr, "pose: MoveNet Lightning loaded\n");
    return true;
}

// ── Load model (filesystem) ─────────────────────────────────────────────────

bool pose_estimator::load(const char* model_dir) {
    net_.clear();
    net_.opt = ncnn::Option();
    net_.opt.num_threads = 2;

    std::string base(model_dir);
    if (net_.load_param((base + "/movenet_lightning.param").c_str()) != 0)
        return false;
    if (net_.load_model((base + "/movenet_lightning.bin").c_str()) != 0)
        return false;

    loaded_ = true;
    return true;
}

// ── Estimate pose ───────────────────────────────────────────────────────────

pose_result pose_estimator::estimate(const uint8_t* jpeg_data,
                                      std::size_t jpeg_len) const {
    pose_result result{};
    if (!loaded_) return result;

    // Decode JPEG
    int w = 0, h = 0, c = 0;
    unsigned char* rgb = stbi_load_from_memory(
        jpeg_data, static_cast<int>(jpeg_len), &w, &h, &c, 3);
    if (!rgb) return result;

    // Resize to kInputSize × kInputSize
    ncnn::Mat in = ncnn::Mat::from_pixels_resize(
        rgb, ncnn::Mat::PIXEL_RGB, w, h, kInputSize, kInputSize);
    stbi_image_free(rgb);

    // Normalize to [0, 1]
    const float mean[3] = {0.0f, 0.0f, 0.0f};
    const float norm[3] = {1.0f / 255.0f, 1.0f / 255.0f, 1.0f / 255.0f};
    in.substract_mean_normalize(mean, norm);

    // Run inference
    ncnn::Extractor ex = net_.create_extractor();
    ex.set_light_mode(true);
    ex.input("input", in);

    ncnn::Mat out;
    ex.extract("output", out);

    // Parse output: 1 × 17 × 3 (y, x, confidence per keypoint)
    // MoveNet output shape varies by export format; handle flat [1,1,17,3]
    const float* data = reinterpret_cast<const float*>(out.data);
    int total_floats = out.w * out.h * out.c;
    if (total_floats < kNumKeypoints * 3) return result;

    float total_conf = 0.0f;
    int valid = 0;

    for (int i = 0; i < kNumKeypoints; i++) {
        float ky = data[i * 3 + 0];  // normalized y [0,1]
        float kx = data[i * 3 + 1];  // normalized x [0,1]
        float kc = data[i * 3 + 2];  // confidence

        result.keypoints[static_cast<std::size_t>(i)].x = kx * static_cast<float>(w);
        result.keypoints[static_cast<std::size_t>(i)].y = ky * static_cast<float>(h);
        result.keypoints[static_cast<std::size_t>(i)].confidence = kc;

        if (kc > kConfThreshold) {
            total_conf += kc;
            valid++;
        }
    }

    result.num_valid = valid;
    result.overall_confidence = valid > 0 ? total_conf / static_cast<float>(valid) : 0.0f;
    return result;
}

} // namespace demo

#endif // THETIS_HAS_NCNN
