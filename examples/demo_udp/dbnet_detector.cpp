/// @file dbnet_detector.cpp
/// @brief DBNet text detection via NCNN, with union-find CCL (no OpenCV).

#ifdef THETIS_HAS_NCNN

#include "dbnet_detector.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <string>

// stb_image (implementation in ncnn_detector.cpp)
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "stb_image.h"

namespace demo {

// ── Load model (Android) ────────────────────────────────────────────────────

bool dbnet_detector::load(AAssetManager* mgr) {
    net_.clear();
    net_.opt = ncnn::Option();
    net_.opt.num_threads = 2;
    net_.opt.use_local_pool_allocator = false;

    if (net_.load_param(mgr, "ch_PP-OCRv3_det_infer.param") != 0) {
        std::fprintf(stderr, "dbnet: failed to load param\n");
        return false;
    }
    if (net_.load_model(mgr, "ch_PP-OCRv3_det_infer.bin") != 0) {
        std::fprintf(stderr, "dbnet: failed to load model\n");
        return false;
    }

    loaded_ = true;
    std::fprintf(stderr, "dbnet: PP-OCRv3 det loaded\n");
    return true;
}

// ── Load model (filesystem) ─────────────────────────────────────────────────

bool dbnet_detector::load(const char* model_dir) {
    net_.clear();
    net_.opt = ncnn::Option();
    net_.opt.num_threads = 2;

    std::string base(model_dir);
    if (net_.load_param((base + "/ch_PP-OCRv3_det_infer.param").c_str()) != 0)
        return false;
    if (net_.load_model((base + "/ch_PP-OCRv3_det_infer.bin").c_str()) != 0)
        return false;

    loaded_ = true;
    return true;
}

// ── Union-Find helpers ──────────────────────────────────────────────────────

namespace {

struct union_find {
    std::vector<int> parent;
    std::vector<int> rank;

    explicit union_find(int n) : parent(static_cast<std::size_t>(n)),
                                  rank(static_cast<std::size_t>(n), 0) {
        std::iota(parent.begin(), parent.end(), 0);
    }

    int find(int x) {
        while (parent[static_cast<std::size_t>(x)] != x) {
            parent[static_cast<std::size_t>(x)] =
                parent[static_cast<std::size_t>(
                    parent[static_cast<std::size_t>(x)])];  // path halving
            x = parent[static_cast<std::size_t>(x)];
        }
        return x;
    }

    void unite(int a, int b) {
        a = find(a);
        b = find(b);
        if (a == b) return;
        if (rank[static_cast<std::size_t>(a)] < rank[static_cast<std::size_t>(b)])
            std::swap(a, b);
        parent[static_cast<std::size_t>(b)] = a;
        if (rank[static_cast<std::size_t>(a)] == rank[static_cast<std::size_t>(b)])
            rank[static_cast<std::size_t>(a)]++;
    }
};

} // anonymous namespace

// ── Connected Component Labeling (2-pass union-find / Hoshen-Kopelman) ──────
//
// Classic 2-pass algorithm:
//   Pass 1: For each foreground pixel, check left and top neighbors.
//           If no neighbor is labeled, assign a new label.
//           If one neighbor is labeled, copy its label.
//           If both are labeled and different, merge via union-find.
//   Pass 2: Flatten all labels via find().
//
// Returns the number of distinct components (excluding background).

int dbnet_detector::connected_components(const uint8_t* binary, int w, int h,
                                          std::vector<int>& labels) {
    int npixels = w * h;
    labels.assign(static_cast<std::size_t>(npixels), 0);

    int next_label = 1;
    union_find uf(npixels + 1);  // +1 because label 0 = background

    // Pass 1: assign provisional labels
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int idx = y * w + x;
            if (binary[idx] == 0) continue;  // background

            int left_label = (x > 0) ? labels[static_cast<std::size_t>(idx - 1)] : 0;
            int top_label = (y > 0) ? labels[static_cast<std::size_t>(idx - w)] : 0;

            if (left_label == 0 && top_label == 0) {
                // New component
                labels[static_cast<std::size_t>(idx)] = next_label++;
            } else if (left_label != 0 && top_label == 0) {
                labels[static_cast<std::size_t>(idx)] = left_label;
            } else if (left_label == 0 && top_label != 0) {
                labels[static_cast<std::size_t>(idx)] = top_label;
            } else {
                // Both neighbors labeled — merge if different
                labels[static_cast<std::size_t>(idx)] = left_label;
                if (left_label != top_label) {
                    uf.unite(left_label, top_label);
                }
            }
        }
    }

    // Pass 2: flatten labels
    // Build a mapping from root labels to sequential IDs
    std::vector<int> root_to_id(static_cast<std::size_t>(next_label), 0);
    int num_components = 0;

    for (int i = 0; i < npixels; i++) {
        if (labels[static_cast<std::size_t>(i)] == 0) continue;
        int root = uf.find(labels[static_cast<std::size_t>(i)]);
        if (root_to_id[static_cast<std::size_t>(root)] == 0) {
            root_to_id[static_cast<std::size_t>(root)] = ++num_components;
        }
        labels[static_cast<std::size_t>(i)] = root_to_id[static_cast<std::size_t>(root)];
    }

    return num_components;
}

// ── Extract bounding boxes from label map ───────────────────────────────────

std::vector<text_region> dbnet_detector::extract_boxes(
    const std::vector<int>& labels, const float* prob_map,
    int w, int h, float scale_x, float scale_y, int min_area) {

    // Find bounding box and score for each component
    struct component_info {
        int min_x{INT32_MAX}, min_y{INT32_MAX};
        int max_x{0}, max_y{0};
        int area{0};
        float total_prob{0.0f};
    };

    // First pass: count max label
    int max_label = 0;
    for (auto l : labels) max_label = std::max(max_label, l);
    if (max_label == 0) return {};

    std::vector<component_info> comps(static_cast<std::size_t>(max_label + 1));

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int idx = y * w + x;
            int label = labels[static_cast<std::size_t>(idx)];
            if (label == 0) continue;

            auto& c = comps[static_cast<std::size_t>(label)];
            c.min_x = std::min(c.min_x, x);
            c.min_y = std::min(c.min_y, y);
            c.max_x = std::max(c.max_x, x);
            c.max_y = std::max(c.max_y, y);
            c.area++;
            c.total_prob += prob_map[idx];
        }
    }

    std::vector<text_region> result;
    for (int i = 1; i <= max_label; i++) {
        const auto& c = comps[static_cast<std::size_t>(i)];
        if (c.area < min_area) continue;

        text_region tr;
        tr.x = static_cast<uint16_t>(static_cast<float>(c.min_x) * scale_x);
        tr.y = static_cast<uint16_t>(static_cast<float>(c.min_y) * scale_y);
        tr.w = static_cast<uint16_t>(static_cast<float>(c.max_x - c.min_x + 1) * scale_x);
        tr.h = static_cast<uint16_t>(static_cast<float>(c.max_y - c.min_y + 1) * scale_y);
        tr.score = c.total_prob / static_cast<float>(c.area);
        result.push_back(tr);
    }

    return result;
}

// ── Detect text regions in JPEG ─────────────────────────────────────────────

std::vector<text_region> dbnet_detector::detect(const uint8_t* jpeg_data,
                                                  std::size_t jpeg_len) const {
    if (!loaded_) return {};

    // Decode JPEG
    int img_w = 0, img_h = 0, img_c = 0;
    unsigned char* rgb = stbi_load_from_memory(
        jpeg_data, static_cast<int>(jpeg_len), &img_w, &img_h, &img_c, 3);
    if (!rgb) return {};

    // Compute resize dimensions (max side = kMaxSide, pad to 32)
    float ratio = 1.0f;
    int long_side = std::max(img_w, img_h);
    if (long_side > kMaxSide) {
        ratio = static_cast<float>(kMaxSide) / static_cast<float>(long_side);
    }
    int rsz_w = static_cast<int>(img_w * ratio);
    int rsz_h = static_cast<int>(img_h * ratio);
    // Pad to multiple of 32
    rsz_w = (rsz_w + 31) / 32 * 32;
    rsz_h = (rsz_h + 31) / 32 * 32;

    float scale_x = static_cast<float>(img_w) / static_cast<float>(rsz_w);
    float scale_y = static_cast<float>(img_h) / static_cast<float>(rsz_h);

    // Create NCNN input
    ncnn::Mat in = ncnn::Mat::from_pixels_resize(
        rgb, ncnn::Mat::PIXEL_RGB, img_w, img_h, rsz_w, rsz_h);
    stbi_image_free(rgb);

    const float mean[3] = {kMean[0], kMean[1], kMean[2]};
    const float norm[3] = {kNorm[0], kNorm[1], kNorm[2]};
    in.substract_mean_normalize(mean, norm);

    // Inference
    ncnn::Extractor ex = net_.create_extractor();
    ex.set_light_mode(true);
    ex.input("input", in);

    ncnn::Mat out;
    ex.extract("output", out);

    // out is the probability map (1 channel, rsz_h × rsz_w)
    int map_w = out.w;
    int map_h = out.h;
    const float* prob = reinterpret_cast<const float*>(out.data);

    // Binarize
    std::vector<uint8_t> binary(static_cast<std::size_t>(map_w * map_h));
    for (int i = 0; i < map_w * map_h; i++) {
        binary[static_cast<std::size_t>(i)] =
            (prob[i] > kBinaryThreshold) ? 1 : 0;
    }

    // CCL
    std::vector<int> labels;
    int num_components = connected_components(binary.data(), map_w, map_h, labels);
    if (num_components == 0) return {};

    // Scale factors from prob map coords to original image coords
    float box_scale_x = static_cast<float>(img_w) / static_cast<float>(map_w);
    float box_scale_y = static_cast<float>(img_h) / static_cast<float>(map_h);

    auto boxes = extract_boxes(labels, prob, map_w, map_h,
                                box_scale_x, box_scale_y, kMinArea);

    std::fprintf(stderr, "dbnet: %d components, %zu text regions\n",
                 num_components, boxes.size());
    return boxes;
}

} // namespace demo

#endif // THETIS_HAS_NCNN
