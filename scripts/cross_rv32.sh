#!/usr/bin/env bash
# Cross-compile Thetis26 for RISC-V 32-bit Linux via Docker.
#
# Uses the riscv-gnu-toolchain built from source (rv32gc/ilp32d).
# QEMU user-mode tests are supported but not enabled by default
# (the Dockerfile only cross-compiles; QEMU requires additional setup).
#
# Usage:
#   ./scripts/cross_rv32.sh              # build Docker image
#   ./scripts/cross_rv32.sh --build-only # build Docker image only
set -euo pipefail
source "$(dirname "$0")/support/build_helpers.sh"

IMAGE_NAME="thetis26-rv32"
DOCKERFILE="docker/Dockerfile.rv32"

# Docker is required for cross-compilation
if ! command -v docker &>/dev/null; then
    echo "Error: Docker is required for RISC-V cross-compilation" >&2
    exit 1
fi

echo "=== Thetis26 RISC-V 32-bit Cross-Compile ==="
echo "Host:  ${THETIS_OS}/${THETIS_ARCH}"
echo "Image: ${IMAGE_NAME}"
echo "Note: toolchain build takes 20-40 min on first run (cached after)"
echo ""

echo "--- Building Docker image (cross-compile) ---"
docker build -f "${THETIS_ROOT}/${DOCKERFILE}" -t "${IMAGE_NAME}" "${THETIS_ROOT}"
echo "=== RV32: PASS (compile) ==="
