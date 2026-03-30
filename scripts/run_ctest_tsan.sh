#!/usr/bin/env bash
# Build with ThreadSanitizer and run tests.
#
# Uses clang if available — GCC 13/14 TSAN crashes on kernels with
# vm.mmap_rnd_bits=32 (Ubuntu 24.04+, kernel 6.x) because its libsanitizer
# predates the LLVM fix (0784b1e, Jan 2024) that auto-disables ASLR when
# the shadow memory layout is incompatible. Clang 18+ has this fix.
# Fallback: GCC + setarch -R (per-process ASLR disable).
set -euo pipefail
source "$(dirname "$0")/support/build_helpers.sh"

BUILD_DIR="${THETIS_ROOT}/build.debug-tsan"
SANITIZER_FLAGS="-fsanitize=thread"

echo "=== Thetis26 TSAN Build + Test ==="

# Prefer clang for TSAN — its runtime handles high-entropy ASLR.
COMPILER_ARGS=()
CTEST_PREFIX=()
if command -v clang++ &>/dev/null; then
    echo "Using clang for TSAN (ASLR-compatible runtime)"
    COMPILER_ARGS=(
        -DCMAKE_C_COMPILER=clang
        -DCMAKE_CXX_COMPILER=clang++
    )
else
    echo "Warning: clang not found, using GCC (requires setarch -R for ASLR workaround)"
    CTEST_PREFIX=(setarch "$(uname -m)" -R)
fi

ensure_build_dir "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_CXX_FLAGS="$SANITIZER_FLAGS" \
    -DCMAKE_C_FLAGS="$SANITIZER_FLAGS" \
    -DCMAKE_EXE_LINKER_FLAGS="$SANITIZER_FLAGS" \
    ${COMPILER_ARGS[@]+"${COMPILER_ARGS[@]}"}

cmake --build "$BUILD_DIR" -j "$(build_jobs)"

sanitize_env_default tsan

# Add suppression file for CAS2 false positives (inline-asm cmpxchg16b)
SUPP_FILE="${THETIS_ROOT}/tsan.supp"
if [[ -f "$SUPP_FILE" ]]; then
    export TSAN_OPTIONS="${TSAN_OPTIONS:+${TSAN_OPTIONS}:}suppressions=${SUPP_FILE}"
    echo "Using TSAN suppressions: ${SUPP_FILE}"
fi

echo "--- Running tests with TSAN ---"
${CTEST_PREFIX[@]+"${CTEST_PREFIX[@]}"} ctest --test-dir "$BUILD_DIR" --output-on-failure -j "$(ctest_sanitizer_jobs)"

echo "=== TSAN: All tests passed ==="
