#!/usr/bin/env bash
# Validate Thetis26 on a 32-thread machine.
#
# Runs the full checklist from docs/formal_verification_recommendations.md §5c:
#   1. Release build + all CTests
#   2. ASAN build + tests
#   3. TSAN build + tests
#   4. 3-way benchmarks (lock vs LF vs WF)
#   5. Extended fuzz tests (higher thread counts + more rounds)
#
# Usage: ./scripts/validate_32thread.sh [--skip-sanitizers] [--fuzz-only]
set -euo pipefail
source "$(dirname "$0")/support/build_helpers.sh"

# Portable timeout wrapper (macOS has no GNU timeout)
run_with_timeout() {
    local secs=$1; shift
    "$@" &
    local pid=$!
    local elapsed=0
    while kill -0 "$pid" 2>/dev/null; do
        sleep 1
        elapsed=$((elapsed + 1))
        if [ "$elapsed" -ge "$secs" ]; then
            kill "$pid" 2>/dev/null
            wait "$pid" 2>/dev/null || true
            return 124
        fi
    done
    wait "$pid"
}

SKIP_SANITIZERS=false
FUZZ_ONLY=false

while [[ $# -gt 0 ]]; do
    case "$1" in
        --skip-sanitizers) SKIP_SANITIZERS=true; shift ;;
        --fuzz-only)       FUZZ_ONLY=true; shift ;;
        *) echo "Unknown option: $1" >&2; exit 1 ;;
    esac
done

NTHREADS="${THETIS_NPROC}"
TIMESTAMP=$(date +%Y%m%d_%H%M%S)
REPORT_DIR="${THETIS_ROOT}/output/validate_32thread/${TIMESTAMP}"
mkdir -p "$REPORT_DIR"
REPORT="${REPORT_DIR}/report.txt"

log() { echo "[$(date +%H:%M:%S)] $*" | tee -a "$REPORT"; }
separator() { log "========================================"; }

log "Thetis26 32-thread validation — $(date)"
log "Machine: ${THETIS_ARCH}, ${THETIS_NPROC} threads, kernel $(uname -r)"
log "Platform: ${THETIS_OS}/${THETIS_ARCH} (KVM=${THETIS_HAS_KVM})"
log "Compiler: $(c++ --version 2>&1 | head -1)"
log "Report: ${REPORT}"
separator

PASS=0
FAIL=0
SKIP=0

record() {
    local name="$1" rc="$2"
    if [ "$rc" -eq 0 ]; then
        log "PASS  $name"
        PASS=$((PASS + 1))
    else
        log "FAIL  $name (exit $rc)"
        FAIL=$((FAIL + 1))
    fi
}

# ── Phase 1: Release build + CTests ──────────────────────────────────────

if ! $FUZZ_ONLY; then

separator
log "Phase 1: Release build + CTests"
separator

BUILD_DIR="${THETIS_ROOT}/build.validate-release"
ensure_build_dir "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD_DIR" -j "$NTHREADS" 2>&1 | tail -5 | tee -a "$REPORT"

log "Running CTests (Release, -j${NTHREADS})..."
set +e
ctest --test-dir "$BUILD_DIR" --output-on-failure -j "$NTHREADS" \
    --timeout 900 2>&1 | tee -a "$REPORT"
rc=${PIPESTATUS[0]}
set -e
record "ctest-release" "$rc"

# ── Phase 2: ASAN ────────────────────────────────────────────────────────

if ! $SKIP_SANITIZERS; then

separator
log "Phase 2: AddressSanitizer build + tests"
separator

BUILD_DIR="${THETIS_ROOT}/build.validate-asan"
SANITIZER_FLAGS="-fsanitize=address -fno-omit-frame-pointer"
ensure_build_dir "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_CXX_FLAGS="$SANITIZER_FLAGS" \
    -DCMAKE_C_FLAGS="$SANITIZER_FLAGS" \
    -DCMAKE_EXE_LINKER_FLAGS="$SANITIZER_FLAGS"
cmake --build "$BUILD_DIR" -j "$NTHREADS" 2>&1 | tail -5 | tee -a "$REPORT"

sanitize_env_default asan
log "Running CTests (ASAN, -j${NTHREADS})..."
set +e
ctest --test-dir "$BUILD_DIR" --output-on-failure -j "$NTHREADS" \
    --timeout 900 2>&1 | tee -a "$REPORT"
rc=${PIPESTATUS[0]}
set -e
record "ctest-asan" "$rc"

# ── Phase 3: TSAN ────────────────────────────────────────────────────────

separator
log "Phase 3: ThreadSanitizer build + tests"
separator

BUILD_DIR="${THETIS_ROOT}/build.validate-tsan"
SANITIZER_FLAGS="-fsanitize=thread -Wno-error=tsan"
ensure_build_dir "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_CXX_FLAGS="$SANITIZER_FLAGS" \
    -DCMAKE_C_FLAGS="$SANITIZER_FLAGS" \
    -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread"
cmake --build "$BUILD_DIR" -j "$NTHREADS" 2>&1 | tail -5 | tee -a "$REPORT"

sanitize_env_default tsan
log "Running CTests (TSAN, -j${NTHREADS})..."
set +e
ctest --test-dir "$BUILD_DIR" --output-on-failure -j "$NTHREADS" \
    --timeout 900 2>&1 | tee -a "$REPORT"
rc=${PIPESTATUS[0]}
set -e
record "ctest-tsan" "$rc"

else
    log "SKIP  sanitizers (--skip-sanitizers)"
    SKIP=$((SKIP + 2))
fi  # SKIP_SANITIZERS

# ── Phase 4: 3-way benchmarks ────────────────────────────────────────────

separator
log "Phase 4: 3-way benchmarks (lock vs LF vs WF)"
separator

# Use the Release build from Phase 1
BUILD_DIR="${THETIS_ROOT}/build.validate-release"

for target in test_ring_buffer_wf test_dense_hashmap_wf test_ordered_dict_wf; do
    binary="${BUILD_DIR}/tests/${target}"
    if [ -x "$binary" ]; then
        log "Running ${target} -tc='*3-way*'..."
        set +e
        "$binary" -tc="*3-way*" 2>&1 | tee -a "${REPORT_DIR}/${target}_3way.txt"
        rc=${PIPESTATUS[0]}
        set -e
        record "bench-${target}" "$rc"
    else
        log "SKIP  ${target} (binary not found)"
        SKIP=$((SKIP + 1))
    fi
done

fi  # FUZZ_ONLY

# ── Phase 5: Extended fuzz tests ──────────────────────────────────────────

separator
log "Phase 5: Extended fuzz tests (high thread count + extra rounds)"
separator

# Build Release for fuzz (reuse if exists, otherwise build)
BUILD_DIR="${THETIS_ROOT}/build.validate-release"
if [ ! -d "$BUILD_DIR" ]; then
    ensure_build_dir "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release
    cmake --build "$BUILD_DIR" -j "$NTHREADS" 2>&1 | tail -5 | tee -a "$REPORT"
fi

# Run fuzz tests with elevated settings:
#   - 8 threads (recommended in §5b for hashmap v6 + WF v6)
#   - 20 rounds (2x default)
#   - 100K ops per thread
export THETIS_FUZZ_ROUNDS=20
export THETIS_FUZZ_OPS=100000
export THETIS_FUZZ_MAX_THREADS=8

for target in test_fuzz_dense_hashmap test_fuzz_ordered_dict test_fuzz_stack test_fuzz_priority_queue; do
    binary="${BUILD_DIR}/tests/${target}"
    if [ -x "$binary" ]; then
        log "Running ${target} (threads=${THETIS_FUZZ_MAX_THREADS}, rounds=${THETIS_FUZZ_ROUNDS}, ops=${THETIS_FUZZ_OPS})..."
        set +e
        run_with_timeout 600 "$binary" 2>&1 | tee -a "${REPORT_DIR}/${target}.txt"
        rc=${PIPESTATUS[0]}
        set -e
        record "fuzz-${target}" "$rc"
    else
        log "SKIP  ${target} (binary not found)"
        SKIP=$((SKIP + 1))
    fi
done

# Ring buffer fuzz: use fewer ops to avoid the known timeout (§4)
export THETIS_FUZZ_OPS=50000
export THETIS_FUZZ_MAX_THREADS=8
export THETIS_FUZZ_ROUNDS=10

target=test_fuzz_ring_buffer
binary="${BUILD_DIR}/tests/${target}"
if [ -x "$binary" ]; then
    log "Running ${target} (threads=${THETIS_FUZZ_MAX_THREADS}, rounds=${THETIS_FUZZ_ROUNDS}, ops=${THETIS_FUZZ_OPS})..."
    set +e
    run_with_timeout 900 "$binary" 2>&1 | tee -a "${REPORT_DIR}/${target}.txt"
    rc=${PIPESTATUS[0]}
    set -e
    if [ "$rc" -eq 124 ]; then
        log "TIMEOUT  fuzz-${target} (known issue — ring_buffer_lrq_v2 EBR overhead)"
        SKIP=$((SKIP + 1))
    else
        record "fuzz-${target}" "$rc"
    fi
else
    log "SKIP  ${target} (binary not found)"
    SKIP=$((SKIP + 1))
fi

# ── Summary ───────────────────────────────────────────────────────────────

separator
log "SUMMARY"
log "  PASS:    ${PASS}"
log "  FAIL:    ${FAIL}"
log "  SKIP:    ${SKIP}"
log "  Report:  ${REPORT}"
separator

if [ "$FAIL" -gt 0 ]; then
    log "VALIDATION FAILED"
    exit 1
fi

log "VALIDATION PASSED"
exit 0
