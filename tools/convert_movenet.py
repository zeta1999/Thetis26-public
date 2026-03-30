#!/usr/bin/env python3
"""
Convert MoveNet Lightning to NCNN format.

Downloads MoveNet SinglePose Lightning v4 (TFLite) from TF Hub and converts
to NCNN format using ncnn's tflite2ncnn tool.

Usage:
    python tools/convert_movenet.py
    python tools/convert_movenet.py --output-dir /path/to/assets

Prerequisites:
    ncnn's tflite2ncnn tool must be in PATH:
        git clone https://github.com/Tencent/ncnn
        cd ncnn && mkdir build && cd build
        cmake .. && make -j tflite2ncnn
        export PATH=$PATH:$(pwd)/tools/tflite2ncnn

    No Python ML packages needed — this script only downloads and converts.
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import urllib.request
from pathlib import Path


# MoveNet Lightning v4 TFLite model URL
MOVENET_URL = ("https://tfhub.dev/google/lite-model/"
               "movenet/singlepose/lightning/tflite/int8/4?lite-format=tflite")

# Alternative direct download URL
MOVENET_URL_ALT = ("https://storage.googleapis.com/tfhub-lite-models/google/"
                    "lite-model/movenet/singlepose/lightning/tflite/int8/4.tflite")


def find_tool(name):
    """Find a tool in PATH."""
    path = shutil.which(name)
    if path:
        return path
    for d in ["/usr/local/bin", os.path.expanduser("~/ncnn/build/tools/tflite2ncnn")]:
        p = os.path.join(d, name)
        if os.path.isfile(p) and os.access(p, os.X_OK):
            return p
    return None


def download_movenet(tmpdir):
    """Download MoveNet Lightning TFLite model."""
    print("==> Downloading MoveNet Lightning v4 (TFLite)...")

    tflite_path = os.path.join(tmpdir, "movenet_lightning.tflite")

    for url in [MOVENET_URL_ALT, MOVENET_URL]:
        try:
            print(f"    Trying: {url[:80]}...")
            req = urllib.request.Request(url, headers={
                "User-Agent": "Mozilla/5.0"
            })
            with urllib.request.urlopen(req) as resp:
                data = resp.read()
            with open(tflite_path, "wb") as f:
                f.write(data)

            size = os.path.getsize(tflite_path)
            if size < 1000:
                print(f"    WARNING: File too small ({size} bytes), trying next URL")
                continue

            print(f"    Downloaded: {size/1024:.1f} KB")
            return tflite_path
        except Exception as e:
            print(f"    Failed: {e}")
            continue

    print("ERROR: Could not download MoveNet model from any URL.")
    print("Manual download:")
    print("  1. Go to https://tfhub.dev/google/movenet/singlepose/lightning/4")
    print("  2. Download the TFLite (int8) model")
    print("  3. Place as: movenet_lightning.tflite")
    print(f"  4. Run: tflite2ncnn movenet_lightning.tflite "
          "movenet_lightning.param movenet_lightning.bin")
    sys.exit(1)


def tflite_to_ncnn(tflite_path, param_path, bin_path):
    """Convert TFLite to NCNN using tflite2ncnn."""
    print("==> Converting TFLite → NCNN...")

    tool = find_tool("tflite2ncnn")
    if not tool:
        print("ERROR: tflite2ncnn not found in PATH.")
        print("Build it from ncnn:")
        print("  git clone https://github.com/Tencent/ncnn")
        print("  cd ncnn && mkdir build && cd build")
        print("  cmake .. && make -j tflite2ncnn")
        print("  export PATH=$PATH:$(pwd)/tools/tflite2ncnn")
        print("")
        print("Or convert manually:")
        print(f"  tflite2ncnn {tflite_path} {param_path} {bin_path}")
        sys.exit(1)

    cmd = [tool, tflite_path, param_path, bin_path]
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        print(f"ERROR: tflite2ncnn failed:\n{result.stderr}")
        # Try showing the command for manual execution
        print(f"\nManual command: {' '.join(cmd)}")
        sys.exit(1)

    print(f"    param: {param_path}")
    print(f"    bin: {bin_path}")


def main():
    parser = argparse.ArgumentParser(
        description="Convert MoveNet Lightning to NCNN format")
    parser.add_argument("--output-dir", default=None,
                        help="Output directory (default: android/app/src/main/assets/)")
    args = parser.parse_args()

    script_dir = Path(__file__).resolve().parent
    project_root = script_dir.parent
    if args.output_dir:
        output_dir = args.output_dir
    else:
        output_dir = str(project_root / "android/app/src/main/assets")

    os.makedirs(output_dir, exist_ok=True)

    with tempfile.TemporaryDirectory() as tmpdir:
        # 1. Download TFLite model
        tflite_path = download_movenet(tmpdir)

        # 2. Convert to NCNN
        param_path = os.path.join(output_dir, "movenet_lightning.param")
        bin_path = os.path.join(output_dir, "movenet_lightning.bin")
        tflite_to_ncnn(tflite_path, param_path, bin_path)

    # Print sizes
    for name in ["movenet_lightning.param", "movenet_lightning.bin"]:
        path = os.path.join(output_dir, name)
        if os.path.exists(path):
            size = os.path.getsize(path)
            print(f"    {name}: {size/1024:.1f} KB")

    print(f"\n=== Done. Files in: {output_dir} ===")
    print("\nThe model is ready. Sensor node will auto-load it on first frame.")
    print("Verify with: adb logcat -s ThetisSensor | grep 'pose\\|MoveNet'")


if __name__ == "__main__":
    main()
