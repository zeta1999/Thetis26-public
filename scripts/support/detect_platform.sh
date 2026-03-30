#!/usr/bin/env bash
# detect_platform.sh — Detect host platform and capabilities.
#
# Source this file in other scripts:
#   source "$(dirname "$0")/support/detect_platform.sh"
#
# Sets these variables:
#   THETIS_OS       — linux, darwin, freebsd
#   THETIS_ARCH     — x86_64, aarch64, riscv32, riscv64
#   THETIS_HAS_KVM  — 1 if /dev/kvm is accessible, 0 otherwise
#   THETIS_HAS_HVF  — 1 if macOS Hypervisor.framework available, 0 otherwise
#   THETIS_NPROC    — number of CPU cores

THETIS_OS="unknown"
case "$(uname -s)" in
    Linux)   THETIS_OS="linux" ;;
    Darwin)  THETIS_OS="darwin" ;;
    FreeBSD) THETIS_OS="freebsd" ;;
esac

THETIS_ARCH="$(uname -m)"
# Normalize ARM variants
case "$THETIS_ARCH" in
    arm64) THETIS_ARCH="aarch64" ;;
    armv7l) THETIS_ARCH="armv7" ;;
esac

# KVM detection (Linux only)
THETIS_HAS_KVM=0
if [ "$THETIS_OS" = "linux" ] && [ -r /dev/kvm ] && [ -w /dev/kvm ]; then
    THETIS_HAS_KVM=1
fi

# HVF detection (macOS only)
THETIS_HAS_HVF=0
if [ "$THETIS_OS" = "darwin" ]; then
    # Hypervisor.framework is available on Apple Silicon and Intel Macs
    if sysctl -n kern.hv_support 2>/dev/null | grep -q 1; then
        THETIS_HAS_HVF=1
    fi
fi

# CPU count
THETIS_NPROC=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)

# Summary (only when sourced with THETIS_DETECT_VERBOSE=1)
if [ "${THETIS_DETECT_VERBOSE:-0}" = "1" ]; then
    echo "Platform: $THETIS_OS/$THETIS_ARCH"
    echo "CPUs: $THETIS_NPROC"
    echo "KVM: $THETIS_HAS_KVM, HVF: $THETIS_HAS_HVF"
fi

export THETIS_OS THETIS_ARCH THETIS_HAS_KVM THETIS_HAS_HVF THETIS_NPROC
