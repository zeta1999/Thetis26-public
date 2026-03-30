#!/usr/bin/env bash
# Build Thetis26.
# Usage: BUILD_TYPE=Debug ./scripts/compile.sh
set -euo pipefail
source "$(dirname "$0")/support/build_helpers.sh"

BUILD_TYPE="${BUILD_TYPE:-RelWithDebInfo}"
BUILD_DIR="${THETIS_ROOT}/build"

echo "=== Thetis26 Build (${BUILD_TYPE}) ==="

ensure_build_dir "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE="$BUILD_TYPE"

cmake --build "$BUILD_DIR" -j "$(build_jobs)"

echo "=== Build complete ==="
