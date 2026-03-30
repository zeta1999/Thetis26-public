#!/bin/bash
set -e

DURATION=${FUZZ_SECONDS:-60}
echo "=== Thetis26 AFL++ Fuzzing (${DURATION}s per target) ==="
echo ""

PASS=0
FAIL=0

run_fuzz() {
    local name="$1"
    local binary="$2"
    local corpus="$3"

    echo "--- Fuzzing: $name (${DURATION}s) ---"

    local findings="/tmp/fuzz_${name}"
    mkdir -p "$findings"

    # Run AFL++ with timeout
    timeout "${DURATION}s" afl-fuzz \
        -i "$corpus" \
        -o "$findings" \
        -V "$DURATION" \
        -- "$binary" 2>/dev/null || true

    # Check results
    local crashes=$(find "$findings" -name "id:*" -path "*/crashes/*" 2>/dev/null | wc -l)
    local hangs=$(find "$findings" -name "id:*" -path "*/hangs/*" 2>/dev/null | wc -l)

    # Get stats
    local total_execs=0
    if [ -f "$findings/default/fuzzer_stats" ]; then
        total_execs=$(grep "execs_done" "$findings/default/fuzzer_stats" 2>/dev/null | awk '{print $3}')
    fi

    echo "  Executions: ${total_execs:-0}"
    echo "  Crashes: $crashes"
    echo "  Hangs: $hangs"

    if [ "$crashes" -gt 0 ]; then
        echo "  RESULT: FAIL (crashes found!)"
        FAIL=$((FAIL + 1))
        # Show first crash details
        local first_crash=$(find "$findings" -name "id:*" -path "*/crashes/*" | head -1)
        if [ -n "$first_crash" ]; then
            echo "  First crash input: $first_crash"
            echo "  Hex dump:"
            xxd "$first_crash" | head -5
        fi
    else
        echo "  RESULT: PASS (no crashes in ${DURATION}s)"
        PASS=$((PASS + 1))
    fi
    echo ""
}

# Smoke test: verify harnesses run without crashing on seed inputs
echo "--- Smoke test: WS parser ---"
for seed in fuzz/corpus/ws_parse/*; do
    /src/ws_parse_fuzz < "$seed" 2>/dev/null && echo "  OK: $(basename $seed)" || echo "  FAIL: $(basename $seed)"
done
echo ""

echo "--- Smoke test: TLS record ---"
for seed in fuzz/corpus/tls_record/*; do
    /src/tls_record_fuzz < "$seed" 2>/dev/null && echo "  OK: $(basename $seed)" || echo "  FAIL: $(basename $seed)"
done
echo ""

# Run AFL++ fuzzing
run_fuzz "ws_parse" "/src/ws_parse_fuzz" "/src/fuzz/corpus/ws_parse"
run_fuzz "tls_record" "/src/tls_record_fuzz" "/src/fuzz/corpus/tls_record"

echo "=== Summary ==="
echo "  PASS: $PASS"
echo "  FAIL: $FAIL"

if [ "$FAIL" -gt 0 ]; then
    echo "RESULT: FAILURE ($FAIL targets had crashes)"
    exit 1
else
    echo "RESULT: SUCCESS (no crashes found)"
    exit 0
fi
