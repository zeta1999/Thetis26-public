#!/usr/bin/env bash
# Cross-compile + test Thetis26 for ARM64 Linux via Docker + QEMU user-mode.
#
# Usage:
#   ./scripts/cross_arm64.sh              # build Docker image + run tests
#   ./scripts/cross_arm64.sh --build-only # build Docker image only
#   ./scripts/cross_arm64.sh --run-only   # run tests (image must exist)
set -euo pipefail
source "$(dirname "$0")/support/build_helpers.sh"

IMAGE_NAME="thetis26-arm64"
DOCKERFILE="docker/Dockerfile.arm64"

BUILD=1
RUN=1

for arg in "$@"; do
    case "$arg" in
        --build-only) RUN=0 ;;
        --run-only)   BUILD=0 ;;
        *) echo "Unknown option: $arg" >&2; exit 1 ;;
    esac
done

# Docker is required for cross-compilation
if ! command -v docker &>/dev/null; then
    echo "Error: Docker is required for ARM64 cross-compilation" >&2
    exit 1
fi

# Informational: on aarch64 hosts this is a native build, not a cross-compile
if [ "$THETIS_ARCH" = "aarch64" ]; then
    echo "Note: host is already aarch64 — Docker build will run natively (not cross-compiled)"
fi

echo "=== Thetis26 ARM64 Cross-Platform Test ==="
echo "Host:  ${THETIS_OS}/${THETIS_ARCH}"
echo "Image: ${IMAGE_NAME}"
echo ""

if [ "$BUILD" -eq 1 ]; then
    echo "--- Building Docker image ---"
    docker build -f "${THETIS_ROOT}/${DOCKERFILE}" -t "${IMAGE_NAME}" "${THETIS_ROOT}"
    echo "--- Docker image built ---"
fi

if [ "$RUN" -eq 1 ]; then
    echo "--- Running ARM64 tests (QEMU user-mode) ---"
    docker run --rm "${IMAGE_NAME}"
    echo "=== ARM64: PASS ==="
fi
