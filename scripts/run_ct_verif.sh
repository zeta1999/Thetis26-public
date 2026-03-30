#!/bin/bash
# run_ct_verif.sh — ct-verif constant-time verification via LLVM IR analysis.
#
# Compiles crypto C code to LLVM IR, then runs ct-verif to statically
# prove that no secret-dependent branches or memory accesses exist.
#
# This catches constant-time violations that dudect might miss (e.g.,
# rare branches only triggered by specific inputs) and works for any
# target architecture (including rv32 cross-compilation).
#
# Usage:
#   scripts/run_ct_verif.sh                    # default (x86_64)
#   scripts/run_ct_verif.sh --target rv32      # RISC-V 32 target
#
# Prerequisites:
#   - clang (for LLVM IR generation)
#   - ct-verif (github.com/imdea-software/verifying-constant-time)
#   - boogie (used by ct-verif)
#
# How ct-verif works:
#   1. Compile C to LLVM IR with clang -emit-llvm
#   2. ct-verif translates IR to Boogie verification conditions
#   3. Boogie (SMT-based) proves constant-time or finds counterexample

set -euo pipefail
cd "$(dirname "$0")/.."

# --- Platform detection ---
ARCH=$(uname -m)
TARGET="${1:---target}"
TARGET_TRIPLE="x86_64-unknown-linux-gnu"

case "${2:-x86_64}" in
    rv32|riscv32)
        TARGET_TRIPLE="riscv32-unknown-elf"
        echo "Target: RISC-V 32 (highest risk for constant-time violations)"
        ;;
    arm64|aarch64)
        TARGET_TRIPLE="aarch64-unknown-linux-gnu"
        echo "Target: ARM64"
        ;;
    x86_64|"")
        TARGET_TRIPLE="x86_64-unknown-linux-gnu"
        echo "Target: x86_64"
        ;;
esac

if ! command -v clang &>/dev/null; then
    echo "ERROR: clang not installed (needed for LLVM IR generation)"
    exit 1
fi

# Check for ct-verif
CT_VERIF="${CT_VERIF:-ct-verif}"
if ! command -v "$CT_VERIF" &>/dev/null; then
    echo "WARNING: ct-verif not found. Generating LLVM IR only."
    echo "Install ct-verif from: https://github.com/imdea-software/verifying-constant-time"
    echo ""
    IR_ONLY=1
else
    IR_ONLY=0
fi

echo "=== ct-verif Constant-Time Analysis ==="
echo ""

INCLUDES="-I include -I third_party -I third_party/monocypher -I third_party/pqclean/common"
OUTDIR="build/ct-verif"
mkdir -p "$OUTDIR"

# Step 1: Compile vendored C code to LLVM IR
echo "--- Generating LLVM IR ---"

compile_ir() {
    local name=$1 src=$2
    echo -n "  $name ... "
    if clang -target "$TARGET_TRIPLE" -emit-llvm -S -O1 \
        $INCLUDES -o "$OUTDIR/${name}.ll" "$src" 2>/tmp/ct_compile.log; then
        echo "OK"
    else
        echo "FAIL"
        cat /tmp/ct_compile.log
        return 1
    fi
}

compile_ir monocypher third_party/monocypher/monocypher.c
compile_ir fips202    third_party/pqclean/common/fips202.c

echo ""

if [ "$IR_ONLY" -eq 1 ]; then
    echo "LLVM IR generated in $OUTDIR/"
    echo "To run ct-verif manually:"
    echo "  ct-verif $OUTDIR/monocypher.ll --function crypto_aead_lock"
    echo "  ct-verif $OUTDIR/monocypher.ll --function crypto_blake2b"
    echo "  ct-verif $OUTDIR/fips202.ll    --function sha3_256"
    exit 0
fi

# Step 2: Run ct-verif on key functions
echo "--- ct-verif analysis ---"
pass=0
fail=0

verify_fn() {
    local ir=$1 func=$2
    echo -n "RUN   $func ... "
    if "$CT_VERIF" "$OUTDIR/${ir}.ll" --function "$func" > "/tmp/ct_${func}.log" 2>&1; then
        echo "PASS (constant-time)"
        pass=$((pass + 1))
    else
        echo "FAIL (timing leak detected)"
        fail=$((fail + 1))
        tail -10 "/tmp/ct_${func}.log"
    fi
}

# Monocypher functions (ARX design, should be constant-time)
verify_fn monocypher crypto_aead_lock
verify_fn monocypher crypto_aead_unlock
verify_fn monocypher crypto_blake2b
verify_fn monocypher crypto_blake2b_keyed
verify_fn monocypher crypto_verify16
verify_fn monocypher crypto_verify32
verify_fn monocypher crypto_verify64
verify_fn monocypher crypto_wipe

# SHA-3 (Keccak, should be constant-time)
verify_fn fips202 sha3_256
verify_fn fips202 sha3_512

echo ""
echo "=== Results: $pass passed, $fail failed ==="
