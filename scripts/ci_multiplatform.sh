#!/usr/bin/env bash
# Thetis26 multi-platform CI — build and test on all supported targets.
#
# Orchestrates Docker-based cross-compilation and testing across:
#   1. Native Linux x86_64 (Release + CTest)
#   2. ARM64 Linux (cross-compile + QEMU user-mode)
#   3. RISC-V 32 Linux (cross-compile)
#   4. FreeBSD (cross-compile + QEMU full-VM)
#   5. NetBSD (cross-compile + QEMU full-VM)
#   6. OpenBSD (cross-compile + QEMU miniroot)
#   7. ESP32-C3 (ESP-IDF + QEMU runtime)
#   8. ESP32-S3 (ESP-IDF compile-only)
#
# Usage:
#   ./scripts/ci_multiplatform.sh              # all platforms
#   ./scripts/ci_multiplatform.sh --quick      # native + ARM64 only
#   ./scripts/ci_multiplatform.sh --native     # native x86_64 only
#   ./scripts/ci_multiplatform.sh --cross-only # cross-platform only (skip native)
#   ./scripts/ci_multiplatform.sh --arm64      # ARM64 only
#   ./scripts/ci_multiplatform.sh --rv32       # RISC-V 32 only
#   ./scripts/ci_multiplatform.sh --freebsd    # FreeBSD only
#   ./scripts/ci_multiplatform.sh --netbsd     # NetBSD only
#   ./scripts/ci_multiplatform.sh --openbsd    # OpenBSD only
#   ./scripts/ci_multiplatform.sh --bsd        # all BSDs (FreeBSD + NetBSD + OpenBSD)
#   ./scripts/ci_multiplatform.sh --esp32      # ESP32 (C3 + S3) only
#   ./scripts/ci_multiplatform.sh --no-freebsd # all except FreeBSD (fastest)
#
# Requires Docker for cross-platform targets. Native tests run without Docker.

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

log_stage() { echo -e "\n${BOLD}${CYAN}════════════════════════════════════════${NC}"; echo -e "${BOLD}${CYAN} $1${NC}"; echo -e "${BOLD}${CYAN}════════════════════════════════════════${NC}\n"; }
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

DO_NATIVE=1
DO_ARM64=1
DO_RV32=1
DO_FREEBSD=1
DO_NETBSD=1
DO_OPENBSD=1
DO_ESP32=1
EXPLICIT=0

reset_all() {
    DO_NATIVE=0; DO_ARM64=0; DO_RV32=0; DO_FREEBSD=0; DO_NETBSD=0; DO_OPENBSD=0; DO_ESP32=0; EXPLICIT=1
}

for arg in "$@"; do
    case "$arg" in
        --quick)
            DO_NATIVE=1; DO_ARM64=1; DO_RV32=0; DO_FREEBSD=0; DO_NETBSD=0; DO_OPENBSD=0; DO_ESP32=0
            ;;
        --native)
            DO_NATIVE=1; DO_ARM64=0; DO_RV32=0; DO_FREEBSD=0; DO_NETBSD=0; DO_OPENBSD=0; DO_ESP32=0
            ;;
        --cross-only)
            DO_NATIVE=0
            ;;
        --arm64)
            [ "$EXPLICIT" -eq 0 ] && reset_all
            DO_ARM64=1
            ;;
        --rv32)
            [ "$EXPLICIT" -eq 0 ] && reset_all
            DO_RV32=1
            ;;
        --freebsd)
            [ "$EXPLICIT" -eq 0 ] && reset_all
            DO_FREEBSD=1
            ;;
        --netbsd)
            [ "$EXPLICIT" -eq 0 ] && reset_all
            DO_NETBSD=1
            ;;
        --openbsd)
            [ "$EXPLICIT" -eq 0 ] && reset_all
            DO_OPENBSD=1
            ;;
        --bsd)
            [ "$EXPLICIT" -eq 0 ] && reset_all
            DO_FREEBSD=1; DO_NETBSD=1; DO_OPENBSD=1
            ;;
        --esp32)
            [ "$EXPLICIT" -eq 0 ] && reset_all
            DO_ESP32=1
            ;;
        --no-freebsd)
            DO_FREEBSD=0
            ;;
        *)
            echo "Unknown argument: $arg" >&2; exit 1
            ;;
    esac
done

# Check Docker availability for cross-platform targets
HAS_DOCKER=0
if command -v docker &>/dev/null; then
    HAS_DOCKER=1
fi

# ── Native x86_64 ─────────────────────────────────────────────────────

do_native() {
    local build_dir="$PROJECT_ROOT/build"
    echo "Configuring Release build..."
    cmake -B "$build_dir" -S "$PROJECT_ROOT" \
        -DCMAKE_BUILD_TYPE=Release 2>&1 | tail -3
    echo "Building..."
    cmake --build "$build_dir" -j"$THETIS_NPROC" 2>&1 | tail -5
    echo "Running CTest..."
    ctest --test-dir "$build_dir" --output-on-failure -j"$THETIS_NPROC"
}

# ── Cross-platform via Docker ─────────────────────────────────────────

do_arm64() {
    if [ "$HAS_DOCKER" -eq 0 ]; then
        log_skip "ARM64 Linux (Docker not available)"
        return 0
    fi
    "$SCRIPT_DIR/cross_arm64.sh"
}

do_rv32() {
    if [ "$HAS_DOCKER" -eq 0 ]; then
        log_skip "RISC-V 32 (Docker not available)"
        return 0
    fi
    "$SCRIPT_DIR/cross_rv32.sh"
}

do_freebsd() {
    if [ "$HAS_DOCKER" -eq 0 ]; then
        log_skip "FreeBSD (Docker not available)"
        return 0
    fi
    "$SCRIPT_DIR/cross_freebsd.sh"
}

do_netbsd() {
    if [ "$HAS_DOCKER" -eq 0 ]; then
        log_skip "NetBSD (Docker not available)"
        return 0
    fi
    "$SCRIPT_DIR/cross_netbsd.sh"
}

do_openbsd() {
    if [ "$HAS_DOCKER" -eq 0 ]; then
        log_skip "OpenBSD (Docker not available)"
        return 0
    fi
    "$SCRIPT_DIR/cross_openbsd.sh"
}

do_esp32() {
    if [ "$HAS_DOCKER" -eq 0 ]; then
        log_skip "ESP32 (Docker not available)"
        return 0
    fi
    "$SCRIPT_DIR/cross_esp32.sh"
}

# ── Run stages ─────────────────────────────────────────────────────────

echo -e "${BOLD}Thetis26 Multi-Platform CI${NC}"
echo "Started:  $(date)"
echo "Platform: ${THETIS_OS}/${THETIS_ARCH} (${THETIS_NPROC} CPUs, KVM=${THETIS_HAS_KVM})"
echo "Docker:   $([ "$HAS_DOCKER" -eq 1 ] && echo "available" || echo "not found")"
echo ""

if [ "$DO_NATIVE" -eq 1 ]; then
    run_stage "Native ${THETIS_OS}/${THETIS_ARCH} (Release + CTest)" do_native
fi

if [ "$DO_ARM64" -eq 1 ]; then
    run_stage "ARM64 Linux (Docker + QEMU user-mode)" do_arm64
fi

if [ "$DO_RV32" -eq 1 ]; then
    run_stage "RISC-V 32 Linux (Docker cross-compile)" do_rv32
fi

if [ "$DO_FREEBSD" -eq 1 ]; then
    if [ "$THETIS_HAS_KVM" -eq 1 ]; then
        run_stage "FreeBSD (Docker + QEMU full-VM, KVM accel)" do_freebsd
    else
        echo -e "${YELLOW}Note: KVM not available — FreeBSD QEMU VM will be slow${NC}"
        run_stage "FreeBSD (Docker + QEMU full-VM, no KVM)" do_freebsd
    fi
fi

if [ "$DO_NETBSD" -eq 1 ]; then
    if [ "$THETIS_HAS_KVM" -eq 1 ]; then
        run_stage "NetBSD (Docker + QEMU full-VM, KVM accel)" do_netbsd
    else
        echo -e "${YELLOW}Note: KVM not available — NetBSD QEMU VM will be slow${NC}"
        run_stage "NetBSD (Docker + QEMU full-VM, no KVM)" do_netbsd
    fi
fi

if [ "$DO_OPENBSD" -eq 1 ]; then
    if [ "$THETIS_HAS_KVM" -eq 1 ]; then
        run_stage "OpenBSD (Docker + QEMU miniroot, KVM accel)" do_openbsd
    else
        echo -e "${YELLOW}Note: KVM not available — OpenBSD QEMU VM will be slow${NC}"
        run_stage "OpenBSD (Docker + QEMU miniroot, no KVM)" do_openbsd
    fi
fi

if [ "$DO_ESP32" -eq 1 ]; then
    run_stage "ESP32-C3 / ESP32-S3 (Docker + ESP-IDF)" do_esp32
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
    echo -e "\n${RED}Failed platforms:${NC}"
    for f in "${failures[@]}"; do
        echo -e "  ${RED}•${NC} $f"
    done
    echo ""
fi

[ "$stage_fail" -eq 0 ]
