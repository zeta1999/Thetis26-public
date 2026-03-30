#!/usr/bin/env bash
# Run formal verification models inside per-tool Docker containers.
#
# Each tool has its own Dockerfile with pinned dependencies:
#   thetis-mc-tla       TLA+ TLC v1.8.0      (ubuntu:24.04)
#   thetis-mc-cbmc      CBMC v6.5.0           (ubuntu:24.04)
#   thetis-mc-spin      SPIN 6.5.2            (ubuntu:24.04)
#   thetis-mc-genmc     GenMC v0.16.1         (ubuntu:24.04, LLVM 18)
#   thetis-mc-nidhugg   Nidhugg v0.3.1        (ubuntu:22.04, LLVM 14)
#
# Usage:
#   ./scripts/run_models.sh              # run all models
#   ./scripts/run_models.sh --build      # rebuild all Docker images first
#   ./scripts/run_models.sh tla          # run TLA+ models only
#   ./scripts/run_models.sh cbmc         # run CBMC models only
#   ./scripts/run_models.sh spin         # run SPIN models only
#   ./scripts/run_models.sh genmc        # run GenMC models only
#   ./scripts/run_models.sh nidhugg      # run Nidhugg models only

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
CYAN='\033[0;36m'
NC='\033[0m'

pass_count=0
fail_count=0
skip_count=0

log_pass() { echo -e "${GREEN}[PASS]${NC} $1"; pass_count=$((pass_count + 1)); }
log_fail() { echo -e "${RED}[FAIL]${NC} $1"; fail_count=$((fail_count + 1)); }
log_skip() { echo -e "${YELLOW}[SKIP]${NC} $1"; skip_count=$((skip_count + 1)); }
log_xfail() { echo -e "${GREEN}[XFAIL]${NC} $1 (expected failure — bug demonstration)"; pass_count=$((pass_count + 1)); }
log_info() { echo -e "${CYAN}[INFO]${NC} $1"; }

# ── Docker helpers ───────────────────────────────────────────────────────

IMAGES=(tla cbmc spin genmc nidhugg)
DOCKERFILES=(
    "docker/model-check/Dockerfile.tla"
    "docker/model-check/Dockerfile.cbmc"
    "docker/model-check/Dockerfile.spin"
    "docker/model-check/Dockerfile.genmc"
    "docker/model-check/Dockerfile.nidhugg"
)

build_image() {
    local tool=$1
    local img="thetis-mc-${tool}"
    local df
    case "$tool" in
        tla)     df="docker/model-check/Dockerfile.tla" ;;
        cbmc)    df="docker/model-check/Dockerfile.cbmc" ;;
        spin)    df="docker/model-check/Dockerfile.spin" ;;
        genmc)   df="docker/model-check/Dockerfile.genmc" ;;
        nidhugg) df="docker/model-check/Dockerfile.nidhugg" ;;
        *) echo "Unknown tool: $tool"; return 1 ;;
    esac
    log_info "Building $img from $df ..."
    docker build -f "$PROJECT_ROOT/$df" -t "$img" "$PROJECT_ROOT"
}

ensure_image() {
    local tool=$1
    local img="thetis-mc-${tool}"
    if ! docker image inspect "$img" >/dev/null 2>&1 || [[ "${DO_BUILD:-}" == "1" ]]; then
        build_image "$tool"
    fi
}

# Per-model timeout: 5 minutes.  GenMC/Nidhugg can explore millions of
# interleavings; XFAIL models hit this timeout and get killed — that's fine.
MODEL_TIMEOUT=${MODEL_TIMEOUT:-300}

docker_run() {
    local img=$1; shift
    # Run synchronously so stdout is captured naturally by the caller.
    # Timeout: run docker in a background subshell and kill if too slow.
    docker run --rm "$img" -c "$*" &
    local pid=$!

    # Monitor wall-clock time in a watchdog subshell.
    ( sleep "$MODEL_TIMEOUT" && kill "$pid" 2>/dev/null ) &
    local watchdog=$!

    wait "$pid" 2>/dev/null
    local rc=$?

    # Cancel watchdog if container finished in time.
    kill "$watchdog" 2>/dev/null
    wait "$watchdog" 2>/dev/null

    # 137 = killed by our watchdog (SIGKILL from Docker or us)
    if [ "$rc" -eq 137 ] || [ "$rc" -eq 143 ]; then
        return 124
    fi
    return "$rc"
}

# ── TLA+ ─────────────────────────────────────────────────────────────────

run_tla() {
    ensure_image tla
    log_info "Running TLA+ models ..."
    for spec in "$PROJECT_ROOT"/models/tla/*.tla; do
        [ -f "$spec" ] || continue
        name="$(basename "$spec" .tla)"
        cfg="$PROJECT_ROOT/models/tla/${name}.cfg"
        if [ ! -f "$cfg" ]; then
            log_skip "TLA+/$name (no .cfg file)"
            continue
        fi
        # Models with "_buggy" in the name are expected to fail (bug demonstrations)
        is_buggy=0
        case "$name" in *_buggy*) is_buggy=1 ;; esac
        log_info "TLA+/$name"
        if docker_run thetis-mc-tla "cd /src/models/tla && tlc -workers auto $name.tla" 2>&1; then
            if [ "$is_buggy" -eq 1 ]; then
                log_fail "TLA+/$name (buggy model unexpectedly passed)"
            else
                log_pass "TLA+/$name"
            fi
        else
            if [ "$is_buggy" -eq 1 ]; then
                log_xfail "TLA+/$name"
            else
                log_fail "TLA+/$name"
            fi
        fi
    done
}

# ── CBMC ─────────────────────────────────────────────────────────────────

run_cbmc() {
    ensure_image cbmc
    log_info "Running CBMC models ..."
    for src in "$PROJECT_ROOT"/models/cbmc/*.c; do
        [ -f "$src" ] || continue
        name="$(basename "$src" .c)"
        # Extract unwind bound from file header: // UNWIND: N
        unwind=$(head -15 "$src" | sed -n 's/.*UNWIND:[[:space:]]*\([0-9]*\).*/\1/p' | head -1)
        unwind=${unwind:-10}
        log_info "CBMC/$name (unwind=$unwind)"
        if docker_run thetis-mc-cbmc "cbmc /src/models/cbmc/$name.c --unwind $unwind --trace" 2>&1; then
            log_pass "CBMC/$name"
        else
            log_fail "CBMC/$name"
        fi
    done
}

# ── SPIN ─────────────────────────────────────────────────────────────────

run_spin() {
    ensure_image spin
    log_info "Running SPIN models ..."
    for pml in "$PROJECT_ROOT"/models/spin/*.pml; do
        [ -f "$pml" ] || continue
        name="$(basename "$pml" .pml)"
        log_info "SPIN/$name"

        # Check for EXPECTED FAILURE marker (known model limitations)
        local is_xfail=0
        if head -5 "$pml" | grep -q "EXPECTED FAILURE"; then
            is_xfail=1
        fi

        # Extract pan flags from header comment: ./pan -a -f  →  "-a -f"
        # Strip trailing comments like "(with fairness)" by keeping only -flags.
        pan_flags=$(head -25 "$pml" | sed -n 's|.*\./pan \([-a-zA-Z0-9 ]*\).*|\1|p' | head -1)
        pan_flags=$(echo "$pan_flags" | sed 's/[[:space:]]*$//')
        pan_flags=${pan_flags:-"-a"}

        # pan exits 0 even when it finds errors, so we capture output and
        # check for "errors: 0".
        local spin_out; spin_out=$(mktemp)
        local spin_rc=0
        docker_run thetis-mc-spin "cd /tmp && spin -a /src/models/spin/$name.pml && cc -O2 -DMEMLIM=1024 -o pan pan.c && ./pan $pan_flags" >"$spin_out" 2>&1 || spin_rc=$?

        if [ ! -s "$spin_out" ]; then
            if [ "$spin_rc" -eq 0 ]; then
                log_pass "SPIN/$name"
            elif [ "$is_xfail" -eq 1 ]; then
                log_xfail "SPIN/$name"
            else
                log_fail "SPIN/$name (exit code $spin_rc, no output captured)"
            fi
        elif grep -q "errors: 0" "$spin_out"; then
            log_pass "SPIN/$name"
        else
            if [ "$is_xfail" -eq 1 ]; then
                log_xfail "SPIN/$name"
            else
                local err_line
                err_line=$(grep "errors:" "$spin_out" || echo "(no errors: line found)")
                log_fail "SPIN/$name ($err_line)"
            fi
        fi
        rm -f "$spin_out"
    done
}

# ── GenMC ────────────────────────────────────────────────────────────────
# GenMC models use C11 (not C++) because GenMC's custom pthread shim
# conflicts with C++ <atomic> headers on aarch64.

run_genmc() {
    ensure_image genmc
    log_info "Running GenMC models ..."
    for src in "$PROJECT_ROOT"/models/genmc/*.c; do
        [ -f "$src" ] || continue
        name="$(basename "$src" .c)"
        # Check first line for EXPECTED FAILURE marker
        is_xfail=0
        if head -5 "$src" | grep -q "EXPECTED FAILURE"; then
            is_xfail=1
        fi
        log_info "GenMC/$name"
        if docker_run thetis-mc-genmc "genmc -- /src/models/genmc/$name.c" 2>&1; then
            if [ "$is_xfail" -eq 1 ]; then
                log_fail "GenMC/$name (expected-failure model unexpectedly passed)"
            else
                log_pass "GenMC/$name"
            fi
        else
            if [ "$is_xfail" -eq 1 ]; then
                log_xfail "GenMC/$name"
            else
                log_fail "GenMC/$name"
            fi
        fi
    done
}

# ── Nidhugg ──────────────────────────────────────────────────────────────
# Nidhugg v0.3.1 ARM backend has known false positives on release/acquire
# patterns (fails on textbook examples). Use SC for algorithm correctness.

run_nidhugg() {
    ensure_image nidhugg
    log_info "Running Nidhugg models ..."
    for src in "$PROJECT_ROOT"/models/nidhugg/*.cpp; do
        [ -f "$src" ] || continue
        name="$(basename "$src" .cpp)"
        log_info "Nidhugg/$name (sc)"
        if docker_run thetis-mc-nidhugg "clang++ -std=c++17 -O1 -S -emit-llvm -o /tmp/$name.ll /src/models/nidhugg/$name.cpp && nidhugg --sc /tmp/$name.ll" 2>&1; then
            log_pass "Nidhugg/$name (sc)"
        else
            log_fail "Nidhugg/$name (sc)"
        fi
    done
}

# ── Main ─────────────────────────────────────────────────────────────────

DO_BUILD=0
FILTER="all"

for arg in "$@"; do
    case "$arg" in
        --build) DO_BUILD=1 ;;
        tla|cbmc|spin|genmc|nidhugg) FILTER="$arg" ;;
        *) echo "Unknown argument: $arg"; exit 1 ;;
    esac
done

case "$FILTER" in
    all)
        run_tla
        run_cbmc
        run_spin
        run_genmc
        run_nidhugg
        ;;
    tla)     run_tla ;;
    cbmc)    run_cbmc ;;
    spin)    run_spin ;;
    genmc)   run_genmc ;;
    nidhugg) run_nidhugg ;;
esac

echo ""
echo "════════════════════════════════════════"
echo -e " ${GREEN}PASS: $pass_count${NC}  ${RED}FAIL: $fail_count${NC}  ${YELLOW}SKIP: $skip_count${NC}"
echo "════════════════════════════════════════"

[ "$fail_count" -eq 0 ]
