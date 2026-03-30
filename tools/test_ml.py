#!/usr/bin/env python3
"""
Quick CLI to test ML models on images.

Usage:
    # Install dependencies (one-time)
    pip install paddleocr ncnn opencv-python-headless

    # Run NanoDet object detection
    python tools/test_ml.py detect image.jpg

    # Run PaddleOCR Korean text recognition
    python tools/test_ml.py ocr image.jpg

    # Run both (detect plates, then OCR each plate crop)
    python tools/test_ml.py plate image.jpg

    # Run on all images in a directory
    python tools/test_ml.py ocr images/

Models are downloaded automatically on first run.
"""

import sys
import os
import glob

def detect(image_paths: list[str]):
    """Run NanoDet-m object detection via ncnn Python bindings."""
    try:
        import ncnn
        import numpy as np
        from PIL import Image
    except ImportError:
        print("Install: pip install ncnn numpy Pillow")
        sys.exit(1)

    # Find model files
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    assets = os.path.join(repo_root, "android", "app", "src", "main", "assets")
    param = os.path.join(assets, "nanodet-m-416.param")
    model = os.path.join(assets, "nanodet-m-416.bin")

    if not os.path.exists(param):
        print(f"Model not found: {param}")
        sys.exit(1)

    net = ncnn.Net()
    net.load_param(param)
    net.load_model(model)

    COCO_NAMES = [
        "person", "bicycle", "car", "motorcycle", "airplane", "bus", "train",
        "truck", "boat", "traffic light", "fire hydrant", "stop sign",
        "parking meter", "bench", "bird", "cat", "dog", "horse", "sheep",
        "cow", "elephant", "bear", "zebra", "giraffe", "backpack", "umbrella",
        "handbag", "tie", "suitcase", "frisbee", "skis", "snowboard",
        "sports ball", "kite", "baseball bat", "baseball glove", "skateboard",
        "surfboard", "tennis racket", "bottle", "wine glass", "cup", "fork",
        "knife", "spoon", "bowl", "banana", "apple", "sandwich", "orange",
        "broccoli", "carrot", "hot dog", "pizza", "donut", "cake", "chair",
        "couch", "potted plant", "bed", "dining table", "toilet", "tv",
        "laptop", "mouse", "remote", "keyboard", "cell phone", "microwave",
        "oven", "toaster", "sink", "refrigerator", "book", "clock", "vase",
        "scissors", "teddy bear", "hair drier", "toothbrush"
    ]

    for path in image_paths:
        img = Image.open(path).convert("RGB")
        w, h = img.size
        pixels = np.array(img)

        # Resize maintaining aspect ratio
        target = 416
        scale = target / max(w, h)
        nw, nh = int(w * scale), int(h * scale)
        img_resized = img.resize((nw, nh), Image.BILINEAR)
        pixels_resized = np.array(img_resized)

        mat_in = ncnn.Mat.from_pixels_resize(
            pixels_resized, ncnn.Mat.PixelType.PIXEL_RGB2BGR, nw, nh, nw, nh
        )

        # Pad to 32-multiple
        wpad = (nw + 31) // 32 * 32 - nw
        hpad = (nh + 31) // 32 * 32 - nh
        mat_pad = ncnn.copy_make_border(
            mat_in, hpad // 2, hpad - hpad // 2,
            wpad // 2, wpad - wpad // 2,
            ncnn.BorderType.BORDER_CONSTANT, 0.0
        )

        mean = [103.53, 116.28, 123.675]
        norm = [1/57.375, 1/57.12, 1/58.395]
        mat_pad.substract_mean_normalize(mean, norm)

        ex = net.create_extractor()
        ex.input("input.1", mat_pad)

        print(f"\n=== {path} ({w}x{h}) ===")

        for stride in [8, 16, 32]:
            cls_pred = ncnn.Mat()
            dis_pred = ncnn.Mat()
            ex.extract(f"cls_pred_stride_{stride}", cls_pred)
            ex.extract(f"dis_pred_stride_{stride}", dis_pred)

            num_grid = cls_pred.h
            num_class = cls_pred.w

            for idx in range(num_grid):
                scores = [cls_pred[idx, k] for k in range(num_class)]
                label = max(range(num_class), key=lambda k: scores[k])
                score = scores[label]

                if score > 0.35:
                    name = COCO_NAMES[label] if label < len(COCO_NAMES) else f"class_{label}"
                    print(f"  {name}: {score:.1%} (stride {stride}, grid {idx})")

        print()


def ocr(image_paths: list[str], lang: str = "korean"):
    """Run PaddleOCR on images."""
    try:
        from paddleocr import PaddleOCR
    except ImportError:
        print("Install: pip install paddleocr")
        print("  (includes paddlepaddle, may take a minute)")
        sys.exit(1)

    ocr_engine = PaddleOCR(use_angle_cls=True, lang=lang, show_log=False)

    for path in image_paths:
        print(f"\n=== {path} ===")
        result = ocr_engine.ocr(path, cls=True)

        if not result or not result[0]:
            print("  (no text detected)")
            continue

        for line in result[0]:
            bbox, (text, confidence) = line
            # bbox is [[x1,y1],[x2,y2],[x3,y3],[x4,y4]]
            x1, y1 = bbox[0]
            x3, y3 = bbox[2]
            print(f"  [{confidence:.1%}] \"{text}\"  @ ({x1:.0f},{y1:.0f})-({x3:.0f},{y3:.0f})")
        print()


def plate(image_paths: list[str]):
    """Detect vehicles/plates with NanoDet, then OCR each detection."""
    print("=== Plate pipeline: NanoDet detect → PaddleOCR Korean ===")
    print("Running full OCR on input images (plate cropping = future)...\n")
    ocr(image_paths, lang="korean")


def resolve_paths(args: list[str]) -> list[str]:
    """Expand directories and globs to file list."""
    paths = []
    for arg in args:
        if os.path.isdir(arg):
            for ext in ("*.jpg", "*.jpeg", "*.png", "*.bmp", "*.webp"):
                paths.extend(sorted(glob.glob(os.path.join(arg, ext))))
                paths.extend(sorted(glob.glob(os.path.join(arg, ext.upper()))))
        else:
            paths.append(arg)
    return paths


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)

    cmd = sys.argv[1]
    paths = resolve_paths(sys.argv[2:])

    if not paths:
        print(f"No images found in: {sys.argv[2:]}")
        sys.exit(1)

    if cmd == "detect":
        detect(paths)
    elif cmd == "ocr":
        ocr(paths)
    elif cmd == "plate":
        plate(paths)
    else:
        print(f"Unknown command: {cmd}")
        print("Commands: detect, ocr, plate")
        sys.exit(1)


if __name__ == "__main__":
    main()
