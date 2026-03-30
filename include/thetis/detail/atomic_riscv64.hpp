#pragma once

/// @file atomic_riscv64.hpp
/// @brief RISC-V 64 atomic primitives.
///
/// RISC-V has no hardware DWCAS (128-bit atomic).  Single-width (64-bit)
/// atomics use lr.d / sc.d and are handled well by the compiler.
///
/// For 128-bit CAS2, we fall back to GCC/Clang __atomic builtins which
/// call libatomic (lock-based).  This is NOT lock-free.
/// Check thetis::kHasDWCAS at compile time if lock-freedom is required.

#include "atomic_types.hpp"

namespace thetis {

// ── cas2 (strong) ───────────────────────────────────────────────────────────
//
// Falls back to __atomic_compare_exchange (libatomic, lock-based on RV64).

[[nodiscard]] inline bool
cas2(atom_big_t* obj, atom_big_t& expected, atom_big_t desired,
     std::memory_order succ = std::memory_order_seq_cst,
     std::memory_order fail = std::memory_order_seq_cst) noexcept
{
    return __atomic_compare_exchange(
        obj, &expected, &desired, /*weak=*/false,
        static_cast<int>(succ), static_cast<int>(fail));
}

// ── cas2_weak ───────────────────────────────────────────────────────────────

[[nodiscard]] inline bool
cas2_weak(atom_big_t* obj, atom_big_t& expected, atom_big_t desired,
          std::memory_order succ = std::memory_order_seq_cst,
          std::memory_order fail = std::memory_order_seq_cst) noexcept
{
    return __atomic_compare_exchange(
        obj, &expected, &desired, /*weak=*/true,
        static_cast<int>(succ), static_cast<int>(fail));
}

// ── load2 (non-atomic) ─────────────────────────────────────────────────────

[[nodiscard]] inline atom_big_t
load2(const atom_big_t* obj,
      [[maybe_unused]] std::memory_order order = std::memory_order_acquire) noexcept
{
    return *reinterpret_cast<const volatile atom_big_t*>(obj);
}

// ── load2_atomic ────────────────────────────────────────────────────────────
//
// Uses a dummy CAS(0→0) for consistency with other architectures.

[[nodiscard]] inline atom_big_t
load2_atomic(atom_big_t* obj,
             std::memory_order order = std::memory_order_seq_cst) noexcept
{
    atom_big_t value = 0;
    (void)cas2(obj, value, 0, order, order);
    return value;
}

// ── store2 (non-atomic) ────────────────────────────────────────────────────

inline void
store2(atom_big_t* obj, atom_big_t val) noexcept
{
    *reinterpret_cast<volatile atom_big_t*>(obj) = val;
}

// ── store2_atomic ───────────────────────────────────────────────────────────

inline void
store2_atomic(atom_big_t* obj, atom_big_t val,
              std::memory_order order = std::memory_order_seq_cst) noexcept
{
    atom_big_t old = load2(obj);
    while (!cas2(obj, old, val, order, order))
        ;
}

// ── fetch_and2 ──────────────────────────────────────────────────────────────

[[nodiscard]] inline atom_big_t
fetch_and2(atom_big_t* obj, atom_big_t mask,
           std::memory_order order = std::memory_order_seq_cst) noexcept
{
    atom_big_t old_val = load2(obj, order);
    atom_big_t new_val;
    do {
        new_val = old_val & mask;
    } while (!cas2_weak(obj, old_val, new_val, order, order));
    THETIS_ASSUME(new_val == (old_val & mask));
    return old_val;
}

// ── fetch_or2 ───────────────────────────────────────────────────────────────

[[nodiscard]] inline atom_big_t
fetch_or2(atom_big_t* obj, atom_big_t bits,
          std::memory_order order = std::memory_order_seq_cst) noexcept
{
    atom_big_t old_val = load2(obj, order);
    atom_big_t new_val;
    do {
        new_val = old_val | bits;
    } while (!cas2_weak(obj, old_val, new_val, order, order));
    THETIS_ASSUME(new_val == (old_val | bits));
    return old_val;
}

} // namespace thetis
