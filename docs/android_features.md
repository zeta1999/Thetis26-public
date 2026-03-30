# Android App Features & Testing Guide

## Architecture Overview

```
┌─────────────────┐     multicast UDP      ┌──────────────┐
│  Sensor Node    │ ──────────────────────> │ Decision Node│
│  (Android app)  │ <────── unicast ─────── │  (desktop)   │
│                 │                         └──────────────┘
│  Camera2 ──> frame_source ──> sensor_node     │
│  AudioRecord ──> audio_src ──> sensor_node    │
│  NCNN NanoDet ──> ml_detector_                │
│  NCNN CRNN ──> plate_ocr_                     ▼
│  DBNet ──> dbnet_ (text detect)         ┌──────────────┐
│  MoveNet ──> pose_                      │              │
│  MotionDetect ──> motion_det_           │ Analysis Node│
│  VideoBuffer ──> video_buf_             │  (server)    │
│  ForegroundService + WakeLock           │  AI agent    │
└─────────────────┘                       └──────────────┘
```

## Feature List

### A7: On-Device Object Detection (NanoDet-m-416)

**What**: Detects persons and vehicles in real camera frames using NCNN.

**Models**: `nanodet-m-416.{param,bin}` (1.8 MB, Apache-2.0)

**Testing**:
```bash
# Desktop: runs with fake_detector (no NCNN)
./build/examples/demo_udp

# Android: real NCNN inference
scripts/build-android.sh install
# Open app → Start Sensor (camera) → check logcat:
adb logcat -s ThetisSensor | grep -E "ncnn|detect"
```

**Performance**: ~10-15 ms inference on ARM Cortex-A76.

### A8: Korean Plate OCR (PP-OCRv3 CRNN)

**What**: Reads license plate text from vehicle detection crops.

**Models**:
- `ch_PP-OCRv3_rec_infer.{param,bin}` (10 MB, Apache-2.0)
- `ppocr_keys_v1.txt` (6624 chars)
- `plate_keys_kr.txt` (41 chars, Korean subset)

**Testing**:
```bash
# Python testing with PaddleOCR
source tools/setup_ml_venv.sh
python tools/test_ml.py ocr image.jpg         # OCR on single image
python tools/test_ml.py ocr images/            # OCR all images in dir
python tools/test_ml.py plate image.jpg        # Full detect + OCR pipeline

# Android logcat
adb logcat -s ThetisSensor | grep PLATE
```

**Plate format validation**: `^\\d{2,3}[가-힣]\\d{4}$`
- Old: `12가3456` (2 digits + syllable + 4 digits)
- New: `123가4567` (3 digits + syllable + 4 digits)

### Feature 1: Korean Rec Model Swap

**What**: Replace Chinese PP-OCRv3 rec with Korean-specific model for better Hangul accuracy.
The `plate_ocr` class auto-detects the Korean model: if `korean_PP-OCRv3_rec.{param,bin}`
and `korean_PP-OCRv3_keys.txt` are present in assets, it uses them; otherwise it falls
back to the Chinese `ch_PP-OCRv3_rec_infer` model.

**Conversion**:
```bash
# Setup
source tools/setup_ml_venv.sh

# Convert Korean model (downloads, converts Paddle → ONNX → NCNN)
python tools/convert_korean_rec.py

# Output files in android/app/src/main/assets/:
#   korean_PP-OCRv3_rec.param
#   korean_PP-OCRv3_rec.bin
#   korean_PP-OCRv3_keys.txt
```

**Prerequisites**: `onnx2ncnn` tool from ncnn repo must be in PATH:
```bash
git clone https://github.com/Tencent/ncnn
cd ncnn && mkdir build && cd build
cmake .. && make -j onnx2ncnn
export PATH=$PATH:$(pwd)/tools/onnx2ncnn
```

**Testing**: After conversion, rebuild APK and check logcat:
```bash
adb logcat -s ThetisSensor | grep plate_ocr
# Expected: "plate_ocr: loaded korean model (keys=...)"
# Without Korean model: "plate_ocr: loaded chinese model (keys=6624)"
```

### Feature 2: MoveNet Pose Estimation

**What**: 17 COCO keypoints (nose, eyes, ears, shoulders, elbows, wrists, hips, knees, ankles).

**Model**: `movenet_lightning.{param,bin}` (~2.9 MB, Apache-2.0, Google)
- Input: 192×192 RGB, normalized to [0,1]
- Output: 17 × [y, x, confidence]

**Conversion**:
```bash
# Convert MoveNet Lightning from TFLite → NCNN
python tools/convert_movenet.py

# Output files in android/app/src/main/assets/:
#   movenet_lightning.param
#   movenet_lightning.bin
```

**Prerequisites**: `tflite2ncnn` tool from ncnn repo:
```bash
cd ncnn/build && make -j tflite2ncnn
export PATH=$PATH:$(pwd)/tools/tflite2ncnn
```

**Testing**:
```bash
# After conversion + APK rebuild:
adb logcat -s ThetisSensor | grep POSE
# Output: "sensor 0: POSE 12 keypoints (78%)"
```

### Feature 3: DBNet Text Detection (C++, no OpenCV)

**What**: PP-OCRv3 DBNet finds precise text regions in images using connected
component labeling (union-find CCL), replacing the heuristic crop approach.

**Algorithm**:
1. Resize input to max 960px, pad to 32-multiple
2. NCNN inference → probability map (float, H×W)
3. Binarize at threshold 0.3
4. 2-pass union-find CCL (Hoshen-Kopelman) → label map
5. Extract axis-aligned bounding boxes from components
6. Filter by minimum area (100 px) and aspect ratio (1.5-8.0 for plates)

**Model**: Already bundled: `ch_PP-OCRv3_det_infer.{param,bin}` (2.2 MB)

**Integration**: Sensor node uses DBNet when available, falls back to
heuristic crop (lower 40% of vehicle bbox) if not loaded.

**Testing**:
```bash
# Android: DBNet auto-loads if model files present in assets
adb logcat -s ThetisSensor | grep -E "dbnet|PLATE"
# Expected: "dbnet: PP-OCRv3 det loaded"
# Expected: "dbnet: 3 components, 1 text regions"
# Expected: "sensor 0: PLATE "12가3456" (85% VALID) at (320,400)"

# Python: test text detection
source tools/setup_ml_venv.sh
python tools/test_ml.py ocr photo_with_plate.jpg
```

### Feature 4: Plate Format Validation

**What**: Korean plate format regex validation on OCR output.

**API**: `plate_ocr::validate_korean_plate(text) → bool`

**Testing**: Validated automatically during OCR pipeline. Logcat shows "VALID" or "raw":
```
sensor 0: PLATE "12가3456" (85% VALID) at (320,400)
sensor 0: PLATE "ABC123" (40% raw) at (200,300)
```

### Feature 5: Plate Text in Wire Protocol

**What**: Plate OCR results transmitted in geo_report messages.

**Wire format**:
```
geo_report_payload (4 bytes)
  num_detections, frame_width_div8, frame_height_div8, num_plates

detection_entry[] (10 bytes each)
  class_id, confidence, cx, cy, w, h

plate_text_entry[] (24 bytes each)
  det_index, text_len, confidence, pad, text[20]
```

**Testing**: Visible in decision_node and analysis_node logs when plates are detected.

### Feature 6: Video Ring Buffer

**What**: 60-second circular JPEG buffer (900 frames at 15 FPS, ~27 MB).

**Usage**: When a trigger fires, the analysis node sends `record_cmd` with
pre/post sequence range. The sensor looks up frames in the video buffer
and retransmits them.

**Testing**:
```bash
# Watch buffer fill in logcat
adb logcat -s ThetisSensor | grep -i "video\|buffer\|record"
```

### Feature 7: Foreground Service + WakeLock

**What**: Keeps sensor node running when screen is off or app is in background.

**Components**:
- `SensorForegroundService.kt`: Android foreground service
- `PARTIAL_WAKE_LOCK`: CPU stays awake
- `MulticastLock`: Wi-Fi receives multicast UDP

**Testing**:
```bash
# Start sensor, press home (app goes to background)
# Verify notification appears in notification bar
# Verify sensor keeps running:
adb logcat -s ThetisSensor | grep "sensor thread"
# Lock screen, wait 30s, verify packets still being sent
```

### Feature 8: Android CI

**Script**: `scripts/ci_android.sh`

**Usage**:
```bash
scripts/ci_android.sh           # build debug APK
scripts/ci_android.sh --lint    # build + lint

# Prerequisites:
#   ANDROID_HOME set (or ~/Library/Android/sdk)
#   Java 17
#   NDK 27
```

### Feature 9: Analysis Node + AI Agent

**What**: Server-side node that coordinates snapshot collection, zone management,
and AI-assisted zone generation.

**Desktop launch**:
```bash
# Standalone analysis node
./build/examples/demo_udp analysis [--group 224.1.1.1] [--port 6000]

# All-in-one (3 sensors + decision + analysis)
./build/examples/demo_udp all
```

**Usage (C++ API)**:
```bash
# 1. Start analysis node (listens on multicast group)
# 2. Wait for sensor to connect and send geo_reports
# 3. Request snapshot:
#    analysis.request_snapshot(0, 85);  // sensor 0, JPEG quality 85
# 4. Generate AI report:
#    std::string report = analysis.generate_ai_report(0);
# 5. Feed report + snapshot to AI agent with prompt:
#    "Given this photo and detection data, generate zone polygons that
#     trigger on <person/vehicle> for <security/monitoring purpose>.
#     Use the zone_format schema in the report."
# 6. Apply AI-generated zones:
#    analysis.apply_zone_suggestions(0, zones);
```

**AI Agent CLI Tool**:
```bash
# Generate prompt for AI agent from a snapshot image
python tools/zone_from_snapshot.py snapshot.jpg

# With detection report (from generate_ai_report)
python tools/zone_from_snapshot.py snapshot.jpg --report report.json

# Print example zone JSON
python tools/zone_from_snapshot.py --example

# Validate AI-generated zone JSON
python tools/zone_from_snapshot.py --parse-zones zones.json
```

**AI Report Format** (JSON):
```json
{
  "sensor_id": 0,
  "active": true,
  "recent_detections": [
    {"timestamp_ms": 123456, "detections": [
      {"class": "person", "confidence": 85, "cx": 320, "cy": 240, "w": 100, "h": 200}
    ], "plates": [
      {"text": "12가3456", "confidence": 90}
    ]}
  ],
  "zone_format": {
    "schema": {
      "zone_id": "0-15",
      "trigger_class": "0=person, 1=vehicle, 2=plate, 255=any",
      "vertices": [{"x": "uint16", "y": "uint16"}],
      "pre_seconds": "float",
      "post_seconds": "float"
    }
  }
}
```

### Feature 10: Snapshot Request/Response

**Wire protocol**:
- `snapshot_request` (msg_type 14): `{request_id, max_quality}`
- `snapshot_response` (msg_type 15): `{request_id, frame_width, frame_height, total_bytes}`
- Photo data follows as chunked camera_payload packets

**Testing**:
```bash
# From analysis/decision node: call request_snapshot(sensor_id)
# Watch logcat:
adb logcat -s ThetisSensor | grep -i snapshot
```

### Feature 11: Motion Detection

**What**: Simple pixel-diff motion detection with zone masking.
On Android (THETIS_HAS_NCNN), JPEG frames are decoded to grayscale via stb_image
and downscaled to 160x120 for the pixel-diff. On desktop, motion detection
is available via the `motion_detect` API with raw grayscale input.

**Algorithm**:
1. JPEG → grayscale decode + downscale to 160×120 (Android via stb_image)
2. Per-pixel absolute difference against previous frame
3. Count pixels exceeding threshold (default: 25)
4. Fire trigger if changed ratio > sensitivity (default: 2%)
5. Optional zone mask: per-zone activity ratios

**Testing**:
```bash
# Android: motion detection runs automatically on camera frames
adb logcat -s ThetisSensor | grep MOTION
# Expected: "sensor 0: MOTION 5.2%"
```

**API**:
```cpp
motion_detect md;
md.init();
float ratio;
bool motion = md.check(gray_pixels, gray_len, ratio);
// Or with zone masking:
float zone_activity[16];
motion = md.check_masked(gray, len, zone_mask, zone_activity, num_zones, ratio);
```

**Config**:
```cpp
motion_detect::config cfg;
cfg.width = 160;
cfg.height = 120;
cfg.pixel_threshold = 25;   // per-pixel diff threshold
cfg.sensitivity = 0.02f;     // 2% of pixels must change
```

## Testing on Real Hardware

### Sensor Node (Android phone)

```bash
# Build and install
scripts/build-android.sh install

# Monitor logs
adb logcat -s ThetisSensor

# Key log lines to look for:
#   "ML detector enabled (NCNN)"
#   "ncnn: loaded nanodet-m-416"
#   "plate_ocr: loaded (keys=6624)"
#   "sensor 0: PLATE "12가3456" (85% VALID)"
#   "sensor 0: POSE 12 keypoints (78%)"
#   "sensor 0: ZONE INTRUSION zone=0"
```

### Decision/Analysis Node (desktop)

```bash
# Build
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build

# Run desktop demo (uses fake data on desktop)
./build/examples/demo_udp

# Monitor geo_reports with plate data
# The decision node logs every 50th report including plate entries
```

### Python ML Testing

```bash
# Setup
source tools/setup_ml_venv.sh

# Test OCR on a photo
python tools/test_ml.py ocr photo_of_plate.jpg

# Test full pipeline
python tools/test_ml.py plate photo_with_car.jpg

# Batch test
python tools/test_ml.py ocr test_images/
```

## Model Files

See `docs/ml_versions.md` for complete version matrix.

| Model | Files | Size | Location | Status |
|-------|-------|------|----------|--------|
| NanoDet-m-416 | .param + .bin | 1.8 MB | `android/.../assets/` | Bundled |
| PP-OCRv3 Rec (Chinese) | .param + .bin | 10 MB | `android/.../assets/` | Bundled |
| PP-OCRv3 Det (DBNet) | .param + .bin | 2.2 MB | `android/.../assets/` | Bundled |
| Korean PP-OCRv3 Rec | .param + .bin | ~10 MB | `android/.../assets/` | `python tools/convert_korean_rec.py` |
| MoveNet Lightning | .param + .bin | ~2.9 MB | `android/.../assets/` | `python tools/convert_movenet.py` |

## Build Configuration

```
# Desktop: NCNN disabled, uses fake_detector
cmake -B build -DCMAKE_BUILD_TYPE=Release

# Android: NCNN enabled automatically when prebuilt found
# Set in android/app/build.gradle.kts: ndkVersion = "27.3.13750724"
# Compile flag: -DTHETIS_HAS_NCNN=1
# OpenMP: -fopenmp -static-openmp (for NCNN multi-threaded inference)
```
