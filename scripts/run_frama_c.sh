#!/bin/bash
# run_frama_c.sh — Frama-C EVA abstract interpretation for vendored C code.
#
# Scans Monocypher and PQClean common code for:
#   - Buffer overflows
#   - Integer overflows
#   - Division by zero
#   - Uninitialized variables
#   - Undefined behavior
#
# Usage:
#   scripts/run_frama_c.sh                    # all targets
#   scripts/run_frama_c.sh --monocypher       # Monocypher only
#   scripts/run_frama_c.sh --pqclean          # PQClean common only
#
# Prerequisites:
#   apt install frama-c    (or opam install frama-c)
#
# Frama-C EVA performs value analysis (abstract interpretation) without
# executing the code. It over-approximates all possible executions,
# so any alarm is a POTENTIAL bug. False positives are possible but
# any real bug will be found.

set -euo pipefail
cd "$(dirname "$0")/.."

if ! command -v frama-c &>/dev/null; then
    echo "ERROR: frama-c not installed"
    echo ""
    echo "Install:"
    echo "  Ubuntu/Debian: apt install frama-c"
    echo "  macOS:         opam install frama-c"
    echo "  From source:   https://frama-c.com/download.html"
    exit 1
fi

echo "=== Frama-C EVA Analysis ==="
echo "Frama-C version: $(frama-c -version 2>/dev/null || echo unknown)"
echo ""

# Common includes for vendored code
INCLUDES="-I third_party/monocypher -I third_party/pqclean/common"

# EVA options:
#   -eva: run EVA (value analysis) plugin
#   -eva-precision 3: medium precision (1-11, higher = slower but fewer false alarms)
#   -warn-unsigned-overflow: flag unsigned wrap (useful for crypto)
#   -warn-signed-overflow: flag signed overflow (UB in C)

EVA_OPTS="-eva -eva-precision 3"
EVA_OPTS="$EVA_OPTS -warn-unsigned-overflow -warn-signed-overflow"

pass=0
fail=0

run_eva() {
    local name=$1
    shift
    echo -n "RUN   $name ... "
    if frama-c $EVA_OPTS "$@" > "/tmp/frama_${name}.log" 2>&1; then
        # Check for alarms in output
        alarms=$(grep -c "\\[eva:alarm\\]" "/tmp/frama_${name}.log" 2>/dev/null || echo 0)
        if [ "$alarms" -eq 0 ]; then
            echo "PASS (0 alarms)"
            pass=$((pass + 1))
        else
            echo "WARN ($alarms alarms — review /tmp/frama_${name}.log)"
            pass=$((pass + 1))  # alarms are warnings, not failures
        fi
    else
        echo "FAIL (frama-c error)"
        fail=$((fail + 1))
        tail -20 "/tmp/frama_${name}.log"
    fi
}

case "${1:-all}" in
    --monocypher)
        run_eva monocypher $INCLUDES third_party/monocypher/monocypher.c
        ;;
    --pqclean)
        run_eva pqclean_fips202 $INCLUDES third_party/pqclean/common/fips202.c
        run_eva pqclean_randombytes $INCLUDES third_party/pqclean/common/randombytes.c
        ;;
    all|"")
        echo "--- Monocypher ---"
        run_eva monocypher $INCLUDES third_party/monocypher/monocypher.c
        echo ""
        echo "--- PQClean common ---"
        run_eva pqclean_fips202 $INCLUDES third_party/pqclean/common/fips202.c
        run_eva pqclean_randombytes $INCLUDES third_party/pqclean/common/randombytes.c
        ;;
esac

echo ""
echo "=== Results: $pass passed, $fail failed ==="
echo "Detailed logs: /tmp/frama_*.log"
