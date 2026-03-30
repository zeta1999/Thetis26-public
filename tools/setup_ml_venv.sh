#!/bin/bash
# Setup Python venv for ML model testing.
# Usage: source tools/setup_ml_venv.sh

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
VENV_DIR="$SCRIPT_DIR/.venv"

if [ ! -d "$VENV_DIR" ]; then
    echo "Creating venv at $VENV_DIR..."
    python3 -m venv "$VENV_DIR"
fi

source "$VENV_DIR/bin/activate"

echo "Installing ML dependencies..."
pip install --quiet --upgrade pip
pip install --quiet paddleocr paddlepaddle Pillow paddle2onnx onnx

echo ""
echo "Venv ready: $VENV_DIR"
echo ""
echo "Usage:"
echo "  python tools/test_ml.py ocr image.jpg          # Korean plate OCR"
echo "  python tools/test_ml.py ocr images/             # OCR all images in dir"
echo "  python tools/test_ml.py plate image.jpg         # Full pipeline"
echo ""
echo "Models are downloaded automatically on first run."
