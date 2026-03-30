#!/usr/bin/env bash
# Profile test binaries and generate flamegraphs.
# Usage: ./scripts/profile_tests.sh [--target <test_name>] [--frequency <hz>]
set -euo pipefail
source "$(dirname "$0")/support/build_helpers.sh"

TARGET=""
FREQUENCY=400

while [[ $# -gt 0 ]]; do
    case "$1" in
        --target) TARGET="$2"; shift 2 ;;
        --frequency) FREQUENCY="$2"; shift 2 ;;
        *) echo "Unknown option: $1" >&2; exit 1 ;;
    esac
done

BUILD_DIR="${THETIS_ROOT}/build"

# Ensure we have a RelWithDebInfo build
ensure_build_dir "$BUILD_DIR" -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build "$BUILD_DIR" -j "$(build_jobs)"

# Output directory
TIMESTAMP=$(date +%Y%m%d_%H%M%S)
OUTPUT_BASE="${THETIS_ROOT}/output/profiles/${TIMESTAMP}"

# Collect test binaries
BINARIES=()
if [ -n "$TARGET" ]; then
    BINARIES=("${BUILD_DIR}/tests/${TARGET}")
    if [ ! -x "${BINARIES[0]}" ]; then
        echo "Error: test binary not found: ${BINARIES[0]}" >&2
        exit 1
    fi
else
    for bin in "${BUILD_DIR}"/tests/test_*; do
        [ -x "$bin" ] && BINARIES+=("$bin")
    done
fi

if [ ${#BINARIES[@]} -eq 0 ]; then
    echo "No test binaries found. Run scripts/compile.sh first." >&2
    exit 1
fi

# Use platform detection from build_helpers.sh (already sourced above)
# THETIS_OS is "linux", "darwin", or "freebsd"

# Guard: profiling requires Linux (perf) or macOS (sample/dtrace)
if [ "$THETIS_OS" != "linux" ] && [ "$THETIS_OS" != "darwin" ]; then
    echo "Error: profiling is only supported on Linux (perf) and macOS (sample/dtrace)" >&2
    echo "Detected platform: ${THETIS_OS}/${THETIS_ARCH}" >&2
    exit 1
fi

profile_linux() {
    local bin="$1"
    local name
    name=$(basename "$bin")
    local outdir="${OUTPUT_BASE}/${name}"
    mkdir -p "$outdir"

    echo "--- Profiling $name (perf, ${FREQUENCY}Hz) ---"

    perf record -g -F "$FREQUENCY" -o "${outdir}/perf.data" -- "$bin" 2>/dev/null

    perf script -i "${outdir}/perf.data" > "${outdir}/perf.script"

    # Generate flamegraph if tools are available
    if command -v stackcollapse-perf.pl &>/dev/null && command -v flamegraph.pl &>/dev/null; then
        stackcollapse-perf.pl "${outdir}/perf.script" > "${outdir}/perf.folded"
        flamegraph.pl "${outdir}/perf.folded" > "${outdir}/flamegraph.svg"
        echo "  Flamegraph: ${outdir}/flamegraph.svg"
    else
        echo "  FlameGraph tools not found. Raw data at: ${outdir}/perf.script"
        echo "  Install: git clone https://github.com/brendangregg/FlameGraph.git"
    fi
}

profile_macos() {
    local bin="$1"
    local name
    name=$(basename "$bin")
    local outdir="${OUTPUT_BASE}/${name}"
    mkdir -p "$outdir"

    echo "--- Profiling $name (sample, macOS) ---"

    # Run binary in background, sample it, then collect
    "$bin" &
    local pid=$!

    # Brief pause to let it start
    sleep 0.1

    # Check if still running (some tests are very fast)
    if kill -0 "$pid" 2>/dev/null; then
        sample "$pid" 3 -f "${outdir}/sample.txt" 2>/dev/null || true
        wait "$pid" 2>/dev/null || true
    else
        wait "$pid" 2>/dev/null || true
        echo "  $name finished too quickly for sampling. Running with dtrace..."

        # Fallback: dtrace CPU profiling
        if command -v dtrace &>/dev/null; then
            dtrace -x ustackframes=100 \
                -n "profile-${FREQUENCY} /pid == \$target/ { @[ustack()] = count(); }" \
                -c "$bin" \
                -o "${outdir}/dtrace.stacks" 2>/dev/null || true

            if [ -f "${outdir}/dtrace.stacks" ] && command -v stackcollapse.pl &>/dev/null; then
                stackcollapse.pl "${outdir}/dtrace.stacks" > "${outdir}/perf.folded"
                flamegraph.pl "${outdir}/perf.folded" > "${outdir}/flamegraph.svg"
                echo "  Flamegraph: ${outdir}/flamegraph.svg"
            else
                echo "  Raw data: ${outdir}/dtrace.stacks"
            fi
        else
            echo "  Skipped (no profiler available for short-lived process)"
        fi
        return
    fi

    echo "  Sample output: ${outdir}/sample.txt"
}

echo "=== Thetis26 Profiling ==="
echo "Platform: ${THETIS_OS}/${THETIS_ARCH}"
echo "Output:   ${OUTPUT_BASE}"

for bin in "${BINARIES[@]}"; do
    case "$THETIS_OS" in
        linux)  profile_linux "$bin" ;;
        darwin) profile_macos "$bin" ;;
    esac
done

echo "=== Profiling complete ==="
