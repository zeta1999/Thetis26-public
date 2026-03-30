#!/usr/bin/env bash
# Build with AddressSanitizer and run tests.
set -euo pipefail
source "$(dirname "$0")/support/build_helpers.sh"

BUILD_DIR="${THETIS_ROOT}/build.debug-asan"
SANITIZER_FLAGS="-fsanitize=address -fno-omit-frame-pointer"

echo "=== Thetis26 ASAN Build + Test ==="

ensure_build_dir "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_CXX_FLAGS="$SANITIZER_FLAGS" \
    -DCMAKE_C_FLAGS="$SANITIZER_FLAGS" \
    -DCMAKE_EXE_LINKER_FLAGS="$SANITIZER_FLAGS"

cmake --build "$BUILD_DIR" -j "$(build_jobs)"

sanitize_env_default asan

echo "--- Running tests with ASAN ---"
ctest --test-dir "$BUILD_DIR" --output-on-failure -j "$(ctest_sanitizer_jobs)"

echo "=== ASAN: All tests passed ==="
