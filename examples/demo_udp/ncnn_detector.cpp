/// @file ncnn_detector.cpp
/// @brief NCNN NanoDet-m object detector implementation.
///
/// Decodes JPEG via stb_image, runs NanoDet inference via NCNN,
/// maps COCO classes to Thetis detect_class, returns detection_entry[].

#ifdef THETIS_HAS_NCNN

#include "ncnn_detector.hpp"

#include <ncnn/cpu.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

// stb_image for JPEG decoding (implementation in this TU)
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "stb_image.h"

namespace demo {

// ── COCO class → detect_class mapping ────────────────────────────────────────

static constexpr int COCO_PERSON     = 0;
static constexpr int COCO_BICYCLE    = 1;
static constexpr int COCO_CAR        = 2;
static constexpr int COCO_MOTORCYCLE = 3;
static constexpr int COCO_BUS        = 5;
static constexpr int COCO_TRUCK      = 7;

static int map_coco_class(int coco_label) {
    if (coco_label == COCO_PERSON) return static_cast<int>(detect_class::person);
    if (coco_label == COCO_BICYCLE || coco_label == COCO_CAR ||
        coco_label == COCO_MOTORCYCLE || coco_label == COCO_BUS ||
        coco_label == COCO_TRUCK)
        return static_cast<int>(detect_class::vehicle);
    return -1;  // not a class we care about
}

// ── Constructor ──────────────────────────────────────────────────────────────

ncnn_detector::ncnn_detector() {
    blob_alloc_.set_size_compare_ratio(0.f);
    workspace_alloc_.set_size_compare_ratio(0.f);
}

// ── Load model (Android AssetManager) ────────────────────────────────────────

bool ncnn_detector::load(AAssetManager* mgr) {
    net_.clear();
    blob_alloc_.clear();
    workspace_alloc_.clear();

    ncnn::set_cpu_powersave(2);  // use big cores
    ncnn::set_omp_num_threads(ncnn::get_big_cpu_count());

    net_.opt = ncnn::Option();
    net_.opt.num_threads = ncnn::get_big_cpu_count();
    net_.opt.blob_allocator = &blob_alloc_;
    net_.opt.workspace_allocator = &workspace_alloc_;
    net_.opt.use_local_pool_allocator = false;

    if (net_.load_param(mgr, "nanodet-m-416.param") != 0) {
        std::fprintf(stderr, "ncnn_detector: failed to load param\n");
        return false;
    }
    if (net_.load_model(mgr, "nanodet-m-416.bin") != 0) {
        std::fprintf(stderr, "ncnn_detector: failed to load model\n");
        return false;
    }

    loaded_ = true;
    std::fprintf(stderr, "ncnn_detector: NanoDet-m-416 loaded (threads=%d)\n",
                 net_.opt.num_threads);
    return true;
}

// ── Load model (filesystem) ──────────────────────────────────────────────────

bool ncnn_detector::load(const char* model_dir) {
    net_.clear();
    blob_alloc_.clear();
    workspace_alloc_.clear();

    net_.opt = ncnn::Option();
    net_.opt.num_threads = 2;
    net_.opt.blob_allocator = &blob_alloc_;
    net_.opt.workspace_allocator = &workspace_alloc_;

    std::string param_path = std::string(model_dir) + "/nanodet-m-416.param";
    std::string model_path = std::string(model_dir) + "/nanodet-m-416.bin";

    if (net_.load_param(param_path.c_str()) != 0) return false;
    if (net_.load_model(model_path.c_str()) != 0) return false;

    loaded_ = true;
    return true;
}

// ── Generate proposals from one feature stride ───────────────────────────────

void ncnn_detector::generate_proposals(
    const ncnn::Mat& cls_pred, const ncnn::Mat& dis_pred,
    int stride, const ncnn::Mat& in_pad, float prob_threshold)
{
    const int num_grid = cls_pred.h;
    const int num_class = cls_pred.w;
    const int reg_max_1 = dis_pred.w / 4;

    int num_grid_x, num_grid_y;
    if (in_pad.w > in_pad.h) {
        num_grid_x = in_pad.w / stride;
        num_grid_y = num_grid / num_grid_x;
    } else {
        num_grid_y = in_pad.h / stride;
        num_grid_x = num_grid / num_grid_y;
    }

    for (int i = 0; i < num_grid_y; i++) {
        for (int j = 0; j < num_grid_x; j++) {
            const int idx = i * num_grid_x + j;
            const float* scores = cls_pred.row(idx);

            // Find best class
            int label = -1;
            float score = -1e30f;
            for (int k = 0; k < num_class; k++) {
                if (scores[k] > score) {
                    label = k;
                    score = scores[k];
                }
            }

            // Skip low-confidence and classes we don't care about
            if (score < prob_threshold) continue;
            if (map_coco_class(label) < 0) continue;

            // Decode bbox distances via softmax
            ncnn::Mat bbox_pred(reg_max_1, 4, (void*)dis_pred.row(idx));
            {
                ncnn::Layer* softmax = ncnn::create_layer("Softmax");
                ncnn::ParamDict pd;
                pd.set(0, 1);  // axis
                pd.set(1, 1);
                softmax->load_param(pd);

                ncnn::Option opt;
                opt.num_threads = 1;
                opt.use_packing_layout = false;

                softmax->create_pipeline(opt);
                softmax->forward_inplace(bbox_pred, opt);
                softmax->destroy_pipeline(opt);
                delete softmax;
            }

            float pred_ltrb[4];
            for (int k = 0; k < 4; k++) {
                float dis = 0.f;
                const float* dis_sm = bbox_pred.row(k);
                for (int l = 0; l < reg_max_1; l++)
                    dis += l * dis_sm[l];
                pred_ltrb[k] = dis * stride;
            }

            float cx = (j + 0.5f) * stride;
            float cy = (i + 0.5f) * stride;

            proposals_.push_back({
                cx - pred_ltrb[0], cy - pred_ltrb[1],
                cx + pred_ltrb[2], cy + pred_ltrb[3],
                label, score
            });
        }
    }
}

// ── NMS ──────────────────────────────────────────────────────────────────────

void ncnn_detector::nms(float nms_threshold) {
    picked_.clear();

    // Sort by score (descending)
    std::sort(proposals_.begin(), proposals_.end(),
              [](const bbox& a, const bbox& b) { return a.score > b.score; });

    const int n = static_cast<int>(proposals_.size());
    std::vector<float> areas(n);
    for (int i = 0; i < n; i++) {
        auto& b = proposals_[i];
        areas[i] = (b.x1 - b.x0) * (b.y1 - b.y0);
    }

    for (int i = 0; i < n; i++) {
        const auto& a = proposals_[i];
        bool keep = true;

        for (int j : picked_) {
            const auto& b = proposals_[j];

            // IoU
            float ix0 = std::max(a.x0, b.x0);
            float iy0 = std::max(a.y0, b.y0);
            float ix1 = std::min(a.x1, b.x1);
            float iy1 = std::min(a.y1, b.y1);
            float inter = std::max(0.f, ix1 - ix0) * std::max(0.f, iy1 - iy0);
            float iou = inter / (areas[i] + areas[j] - inter);

            if (iou > nms_threshold) { keep = false; break; }
        }

        if (keep) picked_.push_back(i);
    }
}

// ── Main detect entry point ──────────────────────────────────────────────────

uint8_t ncnn_detector::detect(const uint8_t* jpeg_data, std::size_t jpeg_len,
                               detection_entry* dets, uint8_t max_dets)
{
    if (!loaded_) return 0;

    // Decode JPEG → RGB pixels
    int img_w = 0, img_h = 0, img_c = 0;
    unsigned char* rgb = stbi_load_from_memory(
        jpeg_data, static_cast<int>(jpeg_len),
        &img_w, &img_h, &img_c, 3);
    if (!rgb) return 0;

    // Resize maintaining aspect ratio
    int w = img_w, h = img_h;
    float scale = 1.f;
    if (w > h) {
        scale = static_cast<float>(kTargetSize) / w;
        w = kTargetSize;
        h = static_cast<int>(img_h * scale);
    } else {
        scale = static_cast<float>(kTargetSize) / h;
        h = kTargetSize;
        w = static_cast<int>(img_w * scale);
    }

    // NCNN: RGB→BGR + resize
    ncnn::Mat in = ncnn::Mat::from_pixels_resize(
        rgb, ncnn::Mat::PIXEL_RGB2BGR, img_w, img_h, w, h);

    stbi_image_free(rgb);

    // Pad to 32-multiple
    int wpad = (w + 31) / 32 * 32 - w;
    int hpad = (h + 31) / 32 * 32 - h;
    ncnn::Mat in_pad;
    ncnn::copy_make_border(in, in_pad,
                           hpad / 2, hpad - hpad / 2,
                           wpad / 2, wpad - wpad / 2,
                           ncnn::BORDER_CONSTANT, 0.f);

    // Normalize
    const float mean[3] = {kMeanVals[0], kMeanVals[1], kMeanVals[2]};
    const float norm[3] = {kNormVals[0], kNormVals[1], kNormVals[2]};
    in_pad.substract_mean_normalize(mean, norm);

    // Run inference
    ncnn::Extractor ex = net_.create_extractor();
    ex.set_light_mode(true);
    ex.input("input.1", in_pad);

    proposals_.clear();

    // Extract at 3 strides
    for (int stride : {8, 16, 32}) {
        ncnn::Mat cls_pred, dis_pred;
        char cls_name[32], dis_name[32];
        std::snprintf(cls_name, sizeof(cls_name), "cls_pred_stride_%d", stride);
        std::snprintf(dis_name, sizeof(dis_name), "dis_pred_stride_%d", stride);
        ex.extract(cls_name, cls_pred);
        ex.extract(dis_name, dis_pred);
        generate_proposals(cls_pred, dis_pred, stride, in_pad, kProbThreshold);
    }

    if (proposals_.empty()) return 0;

    // NMS
    nms(kNmsThreshold);

    // Convert to detection_entry format
    uint8_t n = 0;
    for (int idx : picked_) {
        if (n >= max_dets) break;

        const auto& b = proposals_[idx];
        int mapped = map_coco_class(b.label);
        if (mapped < 0) continue;

        // Undo padding and scaling to get original image coordinates
        float x0 = (b.x0 - wpad / 2) / scale;
        float y0 = (b.y0 - hpad / 2) / scale;
        float x1 = (b.x1 - wpad / 2) / scale;
        float y1 = (b.y1 - hpad / 2) / scale;

        // Clamp to image bounds
        x0 = std::max(0.f, std::min(x0, static_cast<float>(img_w - 1)));
        y0 = std::max(0.f, std::min(y0, static_cast<float>(img_h - 1)));
        x1 = std::max(0.f, std::min(x1, static_cast<float>(img_w - 1)));
        y1 = std::max(0.f, std::min(y1, static_cast<float>(img_h - 1)));

        float w_det = x1 - x0;
        float h_det = y1 - y0;
        if (w_det < 1 || h_det < 1) continue;

        dets[n].class_id   = static_cast<uint8_t>(mapped);
        dets[n].confidence = static_cast<uint8_t>(std::min(99.f, b.score * 100.f));
        dets[n].cx = static_cast<uint16_t>(x0 + w_det / 2);
        dets[n].cy = static_cast<uint16_t>(y0 + h_det / 2);
        dets[n].w  = static_cast<uint16_t>(w_det);
        dets[n].h  = static_cast<uint16_t>(h_det);
        ++n;
    }

    return n;
}

} // namespace demo

#endif // THETIS_HAS_NCNN
