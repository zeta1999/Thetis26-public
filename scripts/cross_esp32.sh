#!/usr/bin/env bash
# Compile + test Thetis26 on ESP32-C3 (RISC-V) and ESP32-S3 (Xtensa) via Docker.
#
# ESP32-C3: full compile + QEMU runtime tests
# ESP32-S3: compile-only (Xtensa QEMU is complex to set up)
#
# Usage:
#   ./scripts/cross_esp32.sh              # both targets (C3 build+QEMU, S3 build)
#   ./scripts/cross_esp32.sh --c3-only    # ESP32-C3 only
#   ./scripts/cross_esp32.sh --s3-only    # ESP32-S3 only
#   ./scripts/cross_esp32.sh --build-only # compile validation only (no QEMU)
#   ./scripts/cross_esp32.sh --run        # (same as default — kept for consistency)
set -euo pipefail
source "$(dirname "$0")/support/build_helpers.sh"

DO_C3=1
DO_S3=1
RUN_QEMU=1
DOCKER_BUILD_ARGS=""

for arg in "$@"; do
    case "$arg" in
        --c3-only)    DO_S3=0 ;;
        --s3-only)    DO_C3=0 ;;
        --build-only) RUN_QEMU=0 ;;
        --run)        RUN_QEMU=1 ;;
        --no-cache)   DOCKER_BUILD_ARGS="--no-cache" ;;
        *) echo "Unknown option: $arg" >&2; exit 1 ;;
    esac
done

# Docker is required for ESP32 cross-compilation
if ! command -v docker &>/dev/null; then
    echo "Error: Docker is required for ESP32 cross-compilation" >&2
    exit 1
fi

PASS=0
FAIL=0

run_target() {
    local name="$1" image="$2" dockerfile="$3" run_cmd="$4"

    echo ""
    echo "--- ${name}: Building Docker image ---"
    # shellcheck disable=SC2086
    if docker build ${DOCKER_BUILD_ARGS} -f "${THETIS_ROOT}/${dockerfile}" -t "${image}" "${THETIS_ROOT}"; then
        echo "--- ${name}: Compile PASS ---"

        if [ -n "$run_cmd" ] && [ "$RUN_QEMU" -eq 1 ]; then
            echo "--- ${name}: Running QEMU tests ---"
            if docker run --rm "${image}" ${run_cmd}; then
                echo "--- ${name}: Runtime PASS ---"
                PASS=$((PASS + 1))
            else
                echo "--- ${name}: Runtime FAIL ---"
                FAIL=$((FAIL + 1))
            fi
        else
            PASS=$((PASS + 1))
        fi
    else
        echo "--- ${name}: Compile FAIL ---"
        FAIL=$((FAIL + 1))
    fi
}

echo "=== Thetis26 ESP32 Cross-Platform Test ==="
echo "Host: ${THETIS_OS}/${THETIS_ARCH}"

if [ "$DO_C3" -eq 1 ]; then
    run_target "ESP32-C3 (RV32IMC)" "thetis26-esp32" "docker/Dockerfile.esp32" "/project/run_qemu_tests.sh"
fi

if [ "$DO_S3" -eq 1 ]; then
    run_target "ESP32-S3 (Xtensa)" "thetis26-esp32s3" "docker/Dockerfile.esp32-s3" ""
fi

echo ""
echo "=== ESP32: ${PASS} pass, ${FAIL} fail ==="
[ "$FAIL" -eq 0 ]
