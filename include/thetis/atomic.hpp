#pragma once

/// @file atomic.hpp
/// @brief Assembly-tuned atomic primitives for lock-free programming.
///
/// Provides:
///   - cas2() / cas2_weak()  — 128-bit double-width compare-and-swap
///   - load2() / load2_atomic() — 128-bit load (split / truly atomic)
///   - store2() / store2_atomic() — 128-bit store
///   - fetch_and2() / fetch_or2() — 128-bit read-modify-write
///   - cpu_pause() / backoff      — spin-wait helpers
///   - THETIS_SPIN_WAIT(cond)     — convenience macro
///
/// Types:
///   - atom_t       (uint64_t / uint32_t on RV32)  — native-width operand
///   - atom_big_t   (__uint128_t / uint64_t on RV32) — double-width operand
///   - atom_big_aligned           — properly-aligned wrapper
///   - cacheline_pad              — false-sharing guard (128B / 64B on RV32)
///
/// Helpers:
///   - atom_join(high, low)  — build a 128-bit value from two halves
///   - atom_low(v) / atom_high(v) — extract halves
///   - kHasDWCAS             — true when DWCAS is hardware lock-free
///
/// Supported architectures:
///   - x86_64  (Linux, macOS)  — lock cmpxchg16b
///   - AArch64 (Linux, macOS)  — ldaxp / stlxp
///   - RISC-V 64 (Linux)       — libatomic fallback (NOT lock-free)
///   - RISC-V 32 (Linux, FreeRTOS) — 32-bit native, 64-bit via libatomic
///   - Xtensa  (ESP32/S2/S3, FreeRTOS) — lock-based via libatomic
///
/// Compilers: GCC 10+, Clang 10+ (C++20 required).

// __uint128_t is a GCC/Clang extension — suppress -Wpedantic globally
// for all thetis atomic headers.
#if defined(__GNUC__) || defined(__clang__)
# pragma GCC diagnostic push
# pragma GCC diagnostic ignored "-Wpedantic"
#endif

#include "detail/atomic_types.hpp"
#include "detail/atomic_backoff.hpp"

#if defined(__x86_64__)
# include "detail/atomic_x86_64.hpp"
#elif defined(__aarch64__)
# include "detail/atomic_aarch64.hpp"
#elif defined(__riscv) && (__riscv_xlen == 64)
# include "detail/atomic_riscv64.hpp"
#elif defined(__riscv) && (__riscv_xlen == 32)
# include "detail/atomic_riscv32.hpp"
#elif defined(__XTENSA__)
# include "detail/atomic_xtensa.hpp"
#else
# error "thetis::atomic: unsupported architecture (need x86_64, aarch64, riscv64, riscv32, or xtensa)"
#endif

#include "detail/atomic_rdcss.hpp"

#if defined(__GNUC__) || defined(__clang__)
# pragma GCC diagnostic pop
#endif
