#!/usr/bin/env bash
# run_ctest_valgrind.sh — Build without sanitizers and run under valgrind memcheck.
#
# Usage:
#   scripts/run_ctest_valgrind.sh              # all tests
#   scripts/run_ctest_valgrind.sh -R test_foo  # specific test
#
# Environment:
#   THETIS_FUZZ_ROUNDS=2 THETIS_FUZZ_OPS=1000 scripts/run_ctest_valgrind.sh
#     (reduce fuzz iterations — valgrind is ~50-100x slower)
set -euo pipefail

BUILD_DIR="build-valgrind"
echo "=== Valgrind memcheck build ==="
cmake -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Debug
cmake --build "$BUILD_DIR" -j"$(nproc 2>/dev/null || sysctl -n hw.ncpu)"

VALGRIND=$(command -v valgrind 2>/dev/null || true)
if [[ -z "$VALGRIND" ]]; then
    echo "ERROR: valgrind not found in PATH"
    exit 1
fi

echo "=== Running tests under valgrind ==="
ctest --test-dir "$BUILD_DIR" \
    --overwrite MemoryCheckCommand="$VALGRIND" \
    --overwrite MemoryCheckCommandOptions="--leak-check=full --error-exitcode=1 --suppressions=/dev/null" \
    -T MemCheck --output-on-failure "$@"

echo "=== Valgrind: done ==="
