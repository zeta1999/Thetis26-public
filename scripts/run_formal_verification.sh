#!/bin/bash
# run_formal_verification.sh — Run all formal verification models locally.
#
# Usage:
#   scripts/run_formal_verification.sh           # all tools
#   scripts/run_formal_verification.sh --quick    # CBMC only (fastest)
#   scripts/run_formal_verification.sh --cbmc     # CBMC models only
#   scripts/run_formal_verification.sh --tla      # TLA+ models only
#   scripts/run_formal_verification.sh --spin     # SPIN models only
#   scripts/run_formal_verification.sh --genmc    # GenMC models only
#
# Prerequisites (install what you need):
#   CBMC:   apt install cbmc          (or brew install cbmc)
#   TLA+:   java -jar tla2tools.jar   (set TLA2TOOLS env var)
#   SPIN:   apt install spin          (or brew install spin)
#   GenMC:  build from source         (github.com/MPI-SWS/GenMC)

set -euo pipefail
cd "$(dirname "$0")/.."

# Platform detection (sets THETIS_OS, THETIS_ARCH, THETIS_HAS_KVM, THETIS_HAS_HVF, THETIS_NPROC)
source "$(dirname "$0")/support/detect_platform.sh"

echo "=== Formal Verification CI ==="
echo "Platform: ${THETIS_OS}/${THETIS_ARCH} (${THETIS_NPROC} CPUs)"
echo "Date: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
echo ""

pass=0
fail=0
skip=0

run_tool() {
    local tool=$1 name=$2
    shift 2
    if ! command -v "$tool" &>/dev/null; then
        echo "SKIP  $name ($tool not installed)"
        skip=$((skip + 1))
        return
    fi
    echo -n "RUN   $name ... "
    if "$@" > /tmp/fv_output.txt 2>&1; then
        echo "PASS"
        pass=$((pass + 1))
    else
        echo "FAIL"
        fail=$((fail + 1))
        tail -20 /tmp/fv_output.txt
    fi
}

# Run CBMC via Docker (fallback when native cbmc not in PATH)
run_cbmc_docker() {
    local name=$1 src=$2 unwind=$3
    local image="thetis-mc-cbmc"
    if ! docker image inspect "$image" &>/dev/null; then
        echo "SKIP  $name (no native cbmc, no Docker image $image)"
        skip=$((skip + 1))
        return
    fi
    echo -n "RUN   $name (docker) ... "
    if docker run --rm -v "$(pwd):/src:ro" "$image" \
        -c "cbmc --bounds-check --pointer-check --signed-overflow-check \
        --unwind $unwind /src/$src" > /tmp/fv_output.txt 2>&1; then
        echo "PASS"
        pass=$((pass + 1))
    else
        # CBMC exits 0 on PASS, 10 on FAIL, 6 on parse error
        if grep -q "VERIFICATION SUCCESSFUL" /tmp/fv_output.txt; then
            echo "PASS"
            pass=$((pass + 1))
        else
            echo "FAIL"
            fail=$((fail + 1))
            tail -20 /tmp/fv_output.txt
        fi
    fi
}

# --- Parse args ---
RUN_CBMC=0; RUN_TLA=0; RUN_SPIN=0; RUN_GENMC=0
case "${1:-all}" in
    --quick|--cbmc) RUN_CBMC=1 ;;
    --tla)          RUN_TLA=1 ;;
    --spin)         RUN_SPIN=1 ;;
    --genmc)        RUN_GENMC=1 ;;
    all|"")         RUN_CBMC=1; RUN_TLA=1; RUN_SPIN=1; RUN_GENMC=1 ;;
    *)              echo "Unknown option: $1"; exit 1 ;;
esac

# --- CBMC models ---
if [ "$RUN_CBMC" -eq 1 ]; then
    echo "--- CBMC (bounded model checking) ---"

    # Choose runner: native cbmc or Docker fallback
    if command -v cbmc &>/dev/null; then
        run_cbmc_model() { run_tool cbmc "$@"; }
    elif docker image inspect thetis-mc-cbmc &>/dev/null 2>&1; then
        echo "(using Docker image thetis-mc-cbmc)"
        run_cbmc_model() {
            local name=$1; shift
            # Extract source file (last arg) and unwind from the cbmc args
            local src="${!#}"    # last arg is the source file
            local unwind
            unwind=$(echo "$*" | grep -oP '(?<=--unwind )\d+' || echo 32)
            run_cbmc_docker "$name" "$src" "${unwind}"
        }
    else
        echo "SKIP  CBMC (neither native cbmc nor Docker image available)"
        skip=$((skip + 3))
        run_cbmc_model() { :; }
    fi

    # Security models
    run_cbmc_model "cbmc/aead_bounds" \
        cbmc --bounds-check --pointer-check --signed-overflow-check \
        --unwind 258 models/cbmc/aead_bounds.c

    run_cbmc_model "cbmc/hash_bounds" \
        cbmc --bounds-check --pointer-check --signed-overflow-check \
        --unwind 130 models/cbmc/hash_bounds.c

    run_cbmc_model "cbmc/secure_buffer_bounds" \
        cbmc --bounds-check --pointer-check --signed-overflow-check \
        --unwind 66 models/cbmc/secure_buffer_bounds.c

    # Additional models — read // UNWIND: N from first line of each file
    for f in models/cbmc/*.c; do
        name=$(basename "$f" .c)
        case "$name" in
            aead_bounds|hash_bounds|secure_buffer_bounds) continue ;;
        esac
        uw=$(head -1 "$f" | grep -oP 'UNWIND: \K\d+' || echo 32)
        run_cbmc_model "cbmc/$name" \
            cbmc --bounds-check --pointer-check --unwind "$uw" "$f"
    done
    echo ""
fi

# --- TLA+ models ---
if [ "$RUN_TLA" -eq 1 ]; then
    echo "--- TLA+ (state-space exploration) ---"
    TLA2TOOLS="${TLA2TOOLS:-}"
    if [ -z "$TLA2TOOLS" ] && [ -f /opt/tla2tools.jar ]; then
        TLA2TOOLS=/opt/tla2tools.jar
    fi

    if [ -z "$TLA2TOOLS" ] || ! [ -f "$TLA2TOOLS" ]; then
        echo "SKIP  TLA+ (TLA2TOOLS not set or tla2tools.jar not found)"
        skip=$((skip + 1))
    else
        for cfg in models/tla/*.cfg; do
            [ -f "$cfg" ] || continue
            name=$(basename "$cfg" .cfg)
            tla_file="models/tla/${name}.tla"
            [ -f "$tla_file" ] || continue
            run_tool java "tla+/$name" \
                java -jar "$TLA2TOOLS" -config "$cfg" "$tla_file"
        done
    fi
    echo ""
fi

# --- SPIN models ---
if [ "$RUN_SPIN" -eq 1 ]; then
    echo "--- SPIN (protocol verification) ---"
    for pml in models/spin/*.pml; do
        [ -f "$pml" ] || continue
        name=$(basename "$pml" .pml)
        if command -v spin &>/dev/null; then
            echo -n "RUN   spin/$name ... "
            tmpdir=$(mktemp -d)
            if (cd "$tmpdir" && spin -a "$OLDPWD/$pml" && \
                gcc -O2 -o pan pan.c && \
                ./pan -a) > /tmp/fv_output.txt 2>&1; then
                echo "PASS"
                pass=$((pass + 1))
            else
                echo "FAIL"
                fail=$((fail + 1))
                tail -20 /tmp/fv_output.txt
            fi
            rm -rf "$tmpdir"
        else
            echo "SKIP  spin/$name (spin not installed)"
            skip=$((skip + 1))
        fi
    done
    echo ""
fi

# --- GenMC models ---
if [ "$RUN_GENMC" -eq 1 ]; then
    echo "--- GenMC (memory model verification) ---"
    for c_file in models/genmc/*.c; do
        [ -f "$c_file" ] || continue
        name=$(basename "$c_file" .c)
        run_tool genmc "genmc/$name" \
            genmc -- "$c_file"
    done
    echo ""
fi

# --- Summary ---
echo "=== Results: $pass passed, $fail failed, $skip skipped ==="
if [ "$fail" -eq 0 ]; then
    echo "Formal verification: ALL PASS"
    exit 0
else
    echo "Formal verification: FAILURES DETECTED"
    exit 1
fi
