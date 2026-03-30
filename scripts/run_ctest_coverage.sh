#!/usr/bin/env bash
# Build with coverage instrumentation, run tests, generate report.
# Supports both Clang (llvm-cov) and GNU (gcovr).
set -euo pipefail
source "$(dirname "$0")/support/build_helpers.sh"

BUILD_DIR="${THETIS_ROOT}/build.debug-coverage"

echo "=== Thetis26 Coverage Build + Test ==="

# First pass: configure to detect compiler
ensure_build_dir "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Debug

COMPILER_ID=$(find_compiler_id "$BUILD_DIR")
echo "Detected compiler: $COMPILER_ID"

# Re-configure with appropriate coverage flags
if [ "$COMPILER_ID" = "Clang" ] || [ "$COMPILER_ID" = "AppleClang" ]; then
    COV_FLAGS="-fprofile-instr-generate -fcoverage-mapping"
    ensure_build_dir "$BUILD_DIR" \
        -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_CXX_FLAGS="$COV_FLAGS" \
        -DCMAKE_C_FLAGS="$COV_FLAGS" \
        -DCMAKE_EXE_LINKER_FLAGS="$COV_FLAGS"
else
    COV_FLAGS="--coverage"
    ensure_build_dir "$BUILD_DIR" \
        -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_CXX_FLAGS="$COV_FLAGS" \
        -DCMAKE_C_FLAGS="$COV_FLAGS" \
        -DCMAKE_EXE_LINKER_FLAGS="$COV_FLAGS"
fi

cmake --build "$BUILD_DIR" -j "$(build_jobs)"

echo "--- Running tests for coverage ---"

if [ "$COMPILER_ID" = "Clang" ] || [ "$COMPILER_ID" = "AppleClang" ]; then
    # Clang: set profraw output path
    export LLVM_PROFILE_FILE="${BUILD_DIR}/coverage-%p.profraw"
fi

ctest --test-dir "$BUILD_DIR" --output-on-failure -j "$(ctest_sanitizer_jobs)"

echo "--- Generating coverage report ---"

if [ "$COMPILER_ID" = "Clang" ] || [ "$COMPILER_ID" = "AppleClang" ]; then
    # Resolve llvm tools — macOS hides them behind xcrun
    LLVM_PROFDATA="llvm-profdata"
    LLVM_COV="llvm-cov"
    if ! command -v llvm-profdata &>/dev/null && command -v xcrun &>/dev/null; then
        LLVM_PROFDATA="xcrun llvm-profdata"
        LLVM_COV="xcrun llvm-cov"
    fi

    # Merge profraw files
    PROFDATA="${BUILD_DIR}/coverage.profdata"
    $LLVM_PROFDATA merge -sparse "${BUILD_DIR}"/coverage-*.profraw -o "$PROFDATA"

    # Find test binaries for object list
    OBJECTS=()
    for bin in "${BUILD_DIR}"/tests/test_*; do
        [ -x "$bin" ] && OBJECTS+=(-object "$bin")
    done

    $LLVM_COV report "${OBJECTS[@]}" \
        -instr-profile="$PROFDATA" \
        -ignore-filename-regex='(third_party|_deps)' \
        -use-color

    echo ""
    echo "For detailed HTML report:"
    echo "  $LLVM_COV show ${OBJECTS[1]} -instr-profile=$PROFDATA -format=html -output-dir=coverage-html"
else
    # GNU gcov
    if command -v gcovr &>/dev/null; then
        gcovr --root "$THETIS_ROOT" "$BUILD_DIR" \
            --exclude 'third_party/' \
            --exclude '.*_deps.*' \
            --print-summary
    else
        echo "gcovr not found. Install with: pip install gcovr"
        exit 1
    fi
fi

echo "=== Coverage report complete ==="
