#!/usr/bin/env bash
# Build (+ optionally test) Thetis26 on FreeBSD via anyvm.
#
# Default: build + test. Use --build-only to skip tests.
#
# Usage:
#   ./scripts/cross_freebsd.sh              # build + run tests
#   ./scripts/cross_freebsd.sh --build-only # build only (no tests)
set -euo pipefail
source "$(dirname "$0")/support/build_helpers.sh"

ANYVM_IMAGE="ghcr.io/anyvm-org/anyvm:latest"
RUN_TESTS=1
KVM_FLAG=""
[ "$THETIS_HAS_KVM" -eq 1 ] && KVM_FLAG="--device /dev/kvm:/dev/kvm:rw"

for arg in "$@"; do
    case "$arg" in
        --run)        RUN_TESTS=1 ;;
        --build-only) RUN_TESTS=0 ;;
        --kvm)        KVM_FLAG="--device /dev/kvm:/dev/kvm:rw" ;;
        --no-kvm)     KVM_FLAG="" ;;
        *) echo "Unknown option: $arg" >&2; exit 1 ;;
    esac
done

echo "=== Thetis26 FreeBSD (anyvm) ==="
echo "KVM:   ${KVM_FLAG:-disabled}"
echo "Tests: $([ "$RUN_TESTS" -eq 1 ] && echo yes || echo 'no (use --run)')"
echo ""

TEST_CMD=""
[ "$RUN_TESTS" -eq 1 ] && TEST_CMD="&& ctest --test-dir /tmp/build --output-on-failure"

TMPOUT=$(mktemp)
trap "rm -f $TMPOUT" EXIT

# shellcheck disable=SC2086
docker run --rm \
    ${KVM_FLAG} \
    -v "${THETIS_ROOT}":/mnt/host \
    "${ANYVM_IMAGE}" \
    --os freebsd --release 14.2 \
    --mem 4096 --snapshot \
    -- "env ASSUME_ALWAYS_YES=yes pkg bootstrap && pkg install -y cmake ninja && cmake -B /tmp/build -S /mnt/host -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build /tmp/build -- -k 0 ${TEST_CMD} && echo ANYVM_BUILD_OK" 2>&1 | tee "$TMPOUT" || true

if grep -q "ANYVM_BUILD_OK" "$TMPOUT"; then
    echo "=== FreeBSD: PASS ==="
else
    echo "=== FreeBSD: FAIL ===" >&2
    exit 1
fi
