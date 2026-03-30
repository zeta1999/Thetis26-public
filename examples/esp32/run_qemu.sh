#!/bin/bash
# Run Thetis26 ESP-IDF tests in QEMU ESP32-C3 emulator.
#
# Prerequisites:
#   - ESP-IDF v5.3+ installed and sourced
#   - QEMU RISC-V installed: python $IDF_PATH/tools/idf_tools.py install qemu-riscv32
#   - Project built: idf.py set-target esp32c3 && idf.py build
#
# Usage:
#   ./run_qemu.sh              # 5-minute timeout
#   ./run_qemu.sh 600          # custom timeout in seconds
set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="$SCRIPT_DIR/build"

if [ ! -f "$BUILD_DIR/flash_args" ]; then
    echo "Error: project not built. Run: idf.py set-target esp32c3 && idf.py build"
    exit 1
fi

# Create merged flash image if it doesn't exist
if [ ! -f "$BUILD_DIR/flash_image.bin" ]; then
    echo "Creating merged flash image..."
    cd "$BUILD_DIR"
    esptool.py --chip esp32c3 merge_bin --fill-flash-size 4MB \
        -o flash_image.bin @flash_args
    cd "$SCRIPT_DIR"
fi

TIMEOUT=${1:-300}
echo "Running ESP32-C3 QEMU tests (timeout: ${TIMEOUT}s)..."

timeout "$TIMEOUT" qemu-system-riscv32 -nographic \
    -machine esp32c3 \
    -drive "file=$BUILD_DIR/flash_image.bin,if=mtd,format=raw" \
    -no-reboot \
    2>&1 | tee /tmp/thetis_qemu_output.txt

if grep -q "ALL TESTS PASS" /tmp/thetis_qemu_output.txt; then
    echo "=== QEMU RUNTIME TESTS: PASS ==="
    exit 0
else
    echo "=== QEMU RUNTIME TESTS: FAIL ==="
    exit 1
fi
