#!/usr/bin/env bash
# Thetis26 CI/CD — single command to run the full validation pipeline.
#
# Stages (in order):
#   1. Release build + CTest           (~3 min)
#   2. AddressSanitizer build + test   (~5 min)
#   3. ThreadSanitizer build + test    (~10 min, scaling tests slow)
#   4. Fuzz tests (20 rounds, 20K ops) (~5 min)
#   5. Formal verification models      (~15 min, requires Docker)
#   6. DPDK/XDP backend tests          (~3 min, requires Docker)
#   7. AFL++ fuzzing                   (~2 min, requires Docker)
#
# Usage:
#   ./scripts/ci.sh                  # run all stages
#   ./scripts/ci.sh --skip-docker    # skip formal verification (no Docker)
#   ./scripts/ci.sh --fuzz-only      # run only fuzz tests
#   ./scripts/ci.sh --models-only    # run only formal verification
#   ./scripts/ci.sh --quick          # release build + CTest only
#
# Environment:
#   THETIS_FUZZ_ROUNDS=20   (default, override with env var)
#   THETIS_FUZZ_OPS=20000   (default, override with env var)
#   THETIS_CI_TSAN=1        (default 1, set 0 to skip TSAN)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

# Platform detection (sets THETIS_OS, THETIS_ARCH, THETIS_HAS_KVM, THETIS_HAS_HVF, THETIS_NPROC)
source "$SCRIPT_DIR/support/detect_platform.sh"

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
CYAN='\033[0;36m'
BOLD='\033[1m'
NC='\033[0m'

stage_pass=0
stage_fail=0
stage_skip=0
failures=()

STARTED_AT=$(date +%s)

log_stage() { echo -e "\n${BOLD}${CYAN}════════════════════════════════════════${NC}"; echo -e "${BOLD}${CYAN} STAGE: $1${NC}"; echo -e "${BOLD}${CYAN}════════════════════════════════════════${NC}\n"; }
log_pass()  { echo -e "${GREEN}[PASS]${NC} $1"; stage_pass=$((stage_pass + 1)); }
log_fail()  { echo -e "${RED}[FAIL]${NC} $1"; stage_fail=$((stage_fail + 1)); failures+=("$1"); }
log_skip()  { echo -e "${YELLOW}[SKIP]${NC} $1"; stage_skip=$((stage_skip + 1)); }

run_stage() {
    local name="$1"; shift
    log_stage "$name"
    if "$@"; then
        log_pass "$name"
    else
        log_fail "$name"
    fi
}

# ── Parse args ─────────────────────────────────────────────────────────

RUN_BUILD=1
RUN_ASAN=1
RUN_TSAN="${THETIS_CI_TSAN:-1}"
RUN_FUZZ=1
RUN_MODELS=1
RUN_BACKENDS=1
RUN_AFL=1

for arg in "$@"; do
    case "$arg" in
        --skip-docker) RUN_MODELS=0; RUN_BACKENDS=0; RUN_AFL=0 ;;
        --fuzz-only)   RUN_BUILD=0; RUN_ASAN=0; RUN_TSAN=0; RUN_FUZZ=1; RUN_MODELS=0; RUN_BACKENDS=0; RUN_AFL=0 ;;
        --models-only) RUN_BUILD=0; RUN_ASAN=0; RUN_TSAN=0; RUN_FUZZ=0; RUN_MODELS=1; RUN_BACKENDS=0; RUN_AFL=0 ;;
        --quick)       RUN_ASAN=0; RUN_TSAN=0; RUN_FUZZ=0; RUN_MODELS=0; RUN_BACKENDS=0; RUN_AFL=0 ;;
        --no-tsan)     RUN_TSAN=0 ;;
        *) echo "Unknown argument: $arg"; exit 1 ;;
    esac
done

# ── Stage 1: Release build + CTest ────────────────────────────────────

do_release() {
    local build_dir="$PROJECT_ROOT/build"
    echo "Configuring Release build..."
    cmake -B "$build_dir" -S "$PROJECT_ROOT" \
        -DCMAKE_BUILD_TYPE=Release 2>&1 | tail -3
    echo "Building..."
    cmake --build "$build_dir" -j"$THETIS_NPROC" 2>&1 | tail -5
    echo "Running CTest..."
    ctest --test-dir "$build_dir" --output-on-failure -j"$THETIS_NPROC"
}

# ── Stage 2: ASAN ─────────────────────────────────────────────────────

do_asan() {
    "$SCRIPT_DIR/run_ctest_asan.sh"
}

# ── Stage 3: TSAN ─────────────────────────────────────────────────────

do_tsan() {
    "$SCRIPT_DIR/run_ctest_tsan.sh"
}

# ── Stage 4: Extended fuzz ─────────────────────────────────────────────

do_fuzz() {
    local build_dir="$PROJECT_ROOT/build"
    export THETIS_FUZZ_ROUNDS="${THETIS_FUZZ_ROUNDS:-20}"
    export THETIS_FUZZ_OPS="${THETIS_FUZZ_OPS:-20000}"

    echo "Fuzz config: rounds=$THETIS_FUZZ_ROUNDS ops=$THETIS_FUZZ_OPS"

    local fuzz_pass=0
    local fuzz_fail=0
    local tests=(
        test_fuzz_dense_hashmap
        test_fuzz_ordered_dict
        test_fuzz_ring_buffer
        test_fuzz_stack
        test_fuzz_priority_queue
    )

    for t in "${tests[@]}"; do
        echo -e "\n${CYAN}--- $t ---${NC}"
        if "$build_dir/tests/$t"; then
            fuzz_pass=$((fuzz_pass + 1))
        else
            fuzz_fail=$((fuzz_fail + 1))
        fi
    done

    echo ""
    echo "Fuzz: $fuzz_pass pass, $fuzz_fail fail"
    [ "$fuzz_fail" -eq 0 ]
}

# ── Stage 5: Formal verification ──────────────────────────────────────

do_models() {
    if ! command -v docker &>/dev/null; then
        echo "Docker not found — skipping formal verification"
        log_skip "Formal verification (Docker not installed)"
        return 0
    fi
    "$SCRIPT_DIR/run_models.sh" --build
}

# ── Stage 6: DPDK/XDP backend tests (Docker) ──────────────────────────

do_backends() {
    if ! command -v docker &>/dev/null; then
        echo "Docker not found — skipping backend tests"
        log_skip "Backend tests (Docker not installed)"
        return 0
    fi

    local fail=0

    echo "Building DPDK backend..."
    if docker build -f "$PROJECT_ROOT/docker/Dockerfile.dpdk" -t thetis26-dpdk "$PROJECT_ROOT" >/dev/null 2>&1; then
        echo "Running DPDK tests..."
        if docker run --rm thetis26-dpdk 2>&1 | tail -5; then
            echo -e "${GREEN}DPDK: PASS${NC}"
        else
            echo -e "${RED}DPDK: FAIL${NC}"
            fail=1
        fi
    else
        echo -e "${RED}DPDK: build failed${NC}"
        fail=1
    fi

    echo "Building XDP backend..."
    if docker build -f "$PROJECT_ROOT/docker/Dockerfile.xdp" -t thetis26-xdp "$PROJECT_ROOT" >/dev/null 2>&1; then
        echo "Running XDP tests..."
        if docker run --rm --privileged thetis26-xdp 2>&1 | tail -5; then
            echo -e "${GREEN}XDP: PASS${NC}"
        else
            echo -e "${RED}XDP: FAIL${NC}"
            fail=1
        fi
    else
        echo -e "${RED}XDP: build failed${NC}"
        fail=1
    fi

    [ "$fail" -eq 0 ]
}

# ── Stage 7: AFL++ fuzzing (Docker) ───────────────────────────────────

do_afl() {
    if ! command -v docker &>/dev/null; then
        echo "Docker not found — skipping AFL++ fuzzing"
        log_skip "AFL++ fuzzing (Docker not installed)"
        return 0
    fi

    echo "Building AFL++ image..."
    if docker build -f "$PROJECT_ROOT/docker/Dockerfile.fuzz" -t thetis26-fuzz "$PROJECT_ROOT" >/dev/null 2>&1; then
        echo "Running AFL++ fuzz (30s per target)..."
        docker run --rm -e FUZZ_SECONDS=30 thetis26-fuzz 2>&1 | grep -E "RESULT:|Crashes:|Smoke|OK:|FAIL:"
    else
        echo -e "${RED}AFL++ build failed${NC}"
        return 1
    fi
}

# ── Run stages ─────────────────────────────────────────────────────────

echo -e "${BOLD}Thetis26 CI Pipeline${NC}"
echo "Started:  $(date)"
echo "Platform: ${THETIS_OS}/${THETIS_ARCH} (${THETIS_NPROC} CPUs, KVM=${THETIS_HAS_KVM})"
echo ""

if [ "$RUN_BUILD" -eq 1 ]; then
    run_stage "Release build + CTest" do_release
fi

if [ "$RUN_ASAN" -eq 1 ]; then
    run_stage "AddressSanitizer" do_asan
fi

if [ "$RUN_TSAN" -eq 1 ]; then
    run_stage "ThreadSanitizer" do_tsan
else
    log_skip "ThreadSanitizer (disabled)"
fi

if [ "$RUN_FUZZ" -eq 1 ]; then
    run_stage "Extended fuzz (${THETIS_FUZZ_ROUNDS:-20}r × ${THETIS_FUZZ_OPS:-20000}ops)" do_fuzz
fi

if [ "$RUN_MODELS" -eq 1 ]; then
    run_stage "Formal verification (61 models)" do_models
fi

if [ "$RUN_BACKENDS" -eq 1 ]; then
    run_stage "DPDK/XDP backend tests (Docker)" do_backends
fi

if [ "$RUN_AFL" -eq 1 ]; then
    run_stage "AFL++ fuzzing (Docker)" do_afl
fi

# ── Summary ────────────────────────────────────────────────────────────

ENDED_AT=$(date +%s)
ELAPSED=$((ENDED_AT - STARTED_AT))
MINUTES=$((ELAPSED / 60))
SECS=$((ELAPSED % 60))

echo ""
echo -e "${BOLD}════════════════════════════════════════════════════${NC}"
echo -e " ${GREEN}PASS: $stage_pass${NC}  ${RED}FAIL: $stage_fail${NC}  ${YELLOW}SKIP: $stage_skip${NC}  Time: ${MINUTES}m${SECS}s"
echo -e "${BOLD}════════════════════════════════════════════════════${NC}"

if [ "$stage_fail" -gt 0 ]; then
    echo -e "\n${RED}Failed stages:${NC}"
    for f in "${failures[@]}"; do
        echo -e "  ${RED}•${NC} $f"
    done
    echo ""
fi

[ "$stage_fail" -eq 0 ]
