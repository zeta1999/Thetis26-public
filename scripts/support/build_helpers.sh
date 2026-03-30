#!/usr/bin/env bash
# Shared build helpers for Thetis26 scripts.
# Source this file; do not execute directly.

set -euo pipefail

# --- Project root auto-detection ---
THETIS_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

# --- Platform detection ---
# Source detect_platform.sh if not already loaded (sets THETIS_OS, THETIS_ARCH,
# THETIS_HAS_KVM, THETIS_HAS_HVF, THETIS_NPROC).
if [ -z "${THETIS_OS:-}" ]; then
    source "$(dirname "${BASH_SOURCE[0]}")/detect_platform.sh"
fi

# --- Core count detection (capped at 8) ---
detect_core_count() {
    local cores="${THETIS_NPROC:-4}"
    if [ "$cores" -gt 8 ]; then
        cores=8
    fi
    echo "$cores"
}

build_jobs() { detect_core_count; }
ctest_jobs() { detect_core_count; }

# Sanitizer builds use ~3x more memory per process; halve parallelism
# to avoid OOM / resource-exhaustion flakes.
ctest_sanitizer_jobs() {
    local cores
    cores="$(detect_core_count)"
    local half=$(( (cores + 1) / 2 ))
    [ "$half" -lt 1 ] && half=1
    echo "$half"
}

# --- Ensure build directory exists and configure ---
# Usage: ensure_build_dir <dir> [extra cmake args...]
ensure_build_dir() {
    local build_dir="$1"; shift
    local extra_args=("$@")

    mkdir -p "$build_dir"

    local ccache_args=()
    if command -v ccache &>/dev/null; then
        ccache_args=(
            -DCMAKE_C_COMPILER_LAUNCHER=ccache
            -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
        )
    fi

    cmake -B "$build_dir" -S "$THETIS_ROOT" \
        ${ccache_args[@]+"${ccache_args[@]}"} \
        ${extra_args[@]+"${extra_args[@]}"}
}

# --- Sanitizer environment defaults ---
# Usage: sanitize_env_default asan|tsan
sanitize_env_default() {
    case "$1" in
        asan)
            export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0:halt_on_error=1}"
            ;;
        tsan)
            export TSAN_OPTIONS="${TSAN_OPTIONS:-halt_on_error=1:second_deadlock_stack=1}"
            ;;
        *)
            echo "Unknown sanitizer: $1" >&2
            return 1
            ;;
    esac
}

# --- Compiler ID detection ---
# Usage: find_compiler_id <build_dir>
# Prints "GNU" or "Clang"
find_compiler_id() {
    local build_dir="$1"
    local compiler_id=""

    # Try CMake cache variable (may not always be exposed)
    compiler_id=$(cmake -LA "$build_dir" 2>/dev/null \
        | grep 'CMAKE_CXX_COMPILER_ID' \
        | cut -d= -f2)

    if [ -z "$compiler_id" ]; then
        # Fallback: ask the compiler what it is
        local compiler
        compiler=$(cmake -LA "$build_dir" 2>/dev/null \
            | grep 'CMAKE_CXX_COMPILER:' \
            | cut -d= -f2)
        if [ -n "$compiler" ] && "$compiler" --version 2>&1 | grep -qi clang; then
            compiler_id="Clang"
        elif [[ "$compiler" == *clang* ]]; then
            compiler_id="Clang"
        else
            compiler_id="GNU"
        fi
    fi
    echo "$compiler_id"
}
