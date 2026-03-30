#!/usr/bin/env python3
"""
Convert Korean PP-OCRv3 recognition model to NCNN format.

Downloads the korean_PP-OCRv3_mobile_rec model from PaddleOCR,
converts Paddle → ONNX → NCNN, and generates a Korean character dictionary.

Usage:
    source tools/setup_ml_venv.sh
    python tools/convert_korean_rec.py
    python tools/convert_korean_rec.py --output-dir /path/to/assets

Prerequisites (installed by setup_ml_venv.sh):
    pip install paddlepaddle paddleocr paddle2onnx onnx

You also need ncnn's onnx2ncnn tool in your PATH:
    git clone https://github.com/Tencent/ncnn && cd ncnn
    mkdir build && cd build && cmake .. && make -j onnx2ncnn
    export PATH=$PATH:$(pwd)/tools/onnx2ncnn
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def find_tool(name):
    """Find a tool in PATH."""
    path = shutil.which(name)
    if path:
        return path
    # Check common locations
    for d in ["/usr/local/bin", os.path.expanduser("~/ncnn/build/tools/onnx2ncnn")]:
        p = os.path.join(d, name)
        if os.path.isfile(p) and os.access(p, os.X_OK):
            return p
    return None


def download_korean_model(tmpdir):
    """Download Korean PP-OCRv3 rec model."""
    print("==> Downloading korean_PP-OCRv3_mobile_rec...")

    try:
        from paddleocr import PaddleOCR
    except ImportError:
        print("ERROR: paddleocr not installed. Run: source tools/setup_ml_venv.sh")
        sys.exit(1)

    # PaddleOCR downloads models automatically
    # We use the Korean rec model specifically
    import urllib.request
    url = ("https://paddleocr.bj.bcebos.com/PP-OCRv3/multilingual/"
           "korean_PP-OCRv3_rec_infer.tar")
    tar_path = os.path.join(tmpdir, "korean_rec.tar")
    print(f"    URL: {url}")
    urllib.request.urlretrieve(url, tar_path)

    import tarfile
    with tarfile.open(tar_path) as tar:
        tar.extractall(tmpdir)

    model_dir = os.path.join(tmpdir, "korean_PP-OCRv3_rec_infer")
    if not os.path.isdir(model_dir):
        # Try to find extracted dir
        for d in os.listdir(tmpdir):
            if "korean" in d.lower() and os.path.isdir(os.path.join(tmpdir, d)):
                model_dir = os.path.join(tmpdir, d)
                break

    print(f"    Model dir: {model_dir}")
    return model_dir


def paddle_to_onnx(model_dir, onnx_path):
    """Convert Paddle inference model to ONNX."""
    print("==> Converting Paddle → ONNX...")

    try:
        import paddle2onnx
    except ImportError:
        print("ERROR: paddle2onnx not installed. Run: pip install paddle2onnx")
        sys.exit(1)

    cmd = [
        sys.executable, "-m", "paddle2onnx",
        "--model_dir", model_dir,
        "--model_filename", "inference.pdmodel",
        "--params_filename", "inference.pdiparams",
        "--save_file", onnx_path,
        "--opset_version", "11",
        "--enable_onnx_checker", "True",
    ]
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        print(f"ERROR: paddle2onnx failed:\n{result.stderr}")
        sys.exit(1)
    print(f"    ONNX: {onnx_path}")


def onnx_to_ncnn(onnx_path, param_path, bin_path):
    """Convert ONNX to NCNN using onnx2ncnn tool."""
    print("==> Converting ONNX → NCNN...")

    tool = find_tool("onnx2ncnn")
    if not tool:
        print("ERROR: onnx2ncnn not found in PATH.")
        print("Build it from ncnn:")
        print("  git clone https://github.com/Tencent/ncnn")
        print("  cd ncnn && mkdir build && cd build")
        print("  cmake .. && make -j onnx2ncnn")
        print("  export PATH=$PATH:$(pwd)/tools/onnx2ncnn")
        sys.exit(1)

    cmd = [tool, onnx_path, param_path, bin_path]
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        print(f"ERROR: onnx2ncnn failed:\n{result.stderr}")
        sys.exit(1)
    print(f"    param: {param_path}")
    print(f"    bin: {bin_path}")


def generate_korean_dict(output_dir):
    """Generate Korean plate character dictionary."""
    print("==> Generating Korean dictionary...")

    # Download the Korean PP-OCRv3 dict
    import urllib.request
    url = ("https://raw.githubusercontent.com/PaddlePaddle/PaddleOCR/"
           "release/2.6/ppocr/utils/dict/korean_dict.txt")
    dict_path = os.path.join(output_dir, "korean_PP-OCRv3_keys.txt")

    try:
        urllib.request.urlretrieve(url, dict_path)
        with open(dict_path) as f:
            lines = f.readlines()
        print(f"    Dictionary: {len(lines)} chars → {dict_path}")
    except Exception as e:
        print(f"    WARNING: Could not download Korean dict: {e}")
        print("    Using existing ppocr_keys_v1.txt as fallback")


def main():
    parser = argparse.ArgumentParser(
        description="Convert Korean PP-OCRv3 rec model to NCNN format")
    parser.add_argument("--output-dir", default=None,
                        help="Output directory (default: android/app/src/main/assets/)")
    args = parser.parse_args()

    # Determine output directory
    script_dir = Path(__file__).resolve().parent
    project_root = script_dir.parent
    if args.output_dir:
        output_dir = args.output_dir
    else:
        output_dir = str(project_root / "android/app/src/main/assets")

    os.makedirs(output_dir, exist_ok=True)

    with tempfile.TemporaryDirectory() as tmpdir:
        # 1. Download Korean model
        model_dir = download_korean_model(tmpdir)

        # 2. Paddle → ONNX
        onnx_path = os.path.join(tmpdir, "korean_rec.onnx")
        paddle_to_onnx(model_dir, onnx_path)

        # 3. ONNX → NCNN
        param_path = os.path.join(output_dir, "korean_PP-OCRv3_rec.param")
        bin_path = os.path.join(output_dir, "korean_PP-OCRv3_rec.bin")
        onnx_to_ncnn(onnx_path, param_path, bin_path)

    # 4. Generate dictionary
    generate_korean_dict(output_dir)

    # Print sizes
    for name in ["korean_PP-OCRv3_rec.param", "korean_PP-OCRv3_rec.bin",
                 "korean_PP-OCRv3_keys.txt"]:
        path = os.path.join(output_dir, name)
        if os.path.exists(path):
            size = os.path.getsize(path)
            print(f"    {name}: {size/1024:.1f} KB")

    print(f"\n=== Done. Files in: {output_dir} ===")
    print("\nTo use in plate_ocr.cpp, update load() to use:")
    print("  korean_PP-OCRv3_rec.param / .bin")
    print("  korean_PP-OCRv3_keys.txt")


if __name__ == "__main__":
    main()
