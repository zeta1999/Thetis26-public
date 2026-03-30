#pragma once

/// @file atomic_riscv32.hpp
/// @brief RISC-V 32 atomic primitives.
///
/// ── Architecture ───────────────────────────────────────────────────
///
/// RV32 has lr.w / sc.w for 32-bit exclusive load/store (lock-free).
/// Native 32-bit atomics (atom_t = uint32_t) are handled by the
/// compiler and are truly lock-free.
///
/// For 64-bit CAS2 (atom_big_t = uint64_t), there is no hardware
/// double-width atomic.  We fall back to GCC/Clang __atomic builtins,
/// which call libatomic (lock-based on RV32).  This is NOT lock-free.
/// Check thetis::kHasDWCAS at compile time if lock-freedom matters.
///
/// ── Implications for data structures ───────────────────────────────
///
/// Data structures using only atom_t (stacks, ordered dicts, ring
/// buffers, priority queues) are fully lock-free on RV32.
///
/// Dense hashmaps (which pack [tag, key] into atom_big_t via cas2())
/// are NOT lock-free on RV32 because cas2() uses libatomic spinlocks.
/// For a truly lock-free hashmap on RV32, use dense_hashmap_v6
/// (pointer-to-pair + EBR — does not require CAS2).
///
/// ── RDCSS ──────────────────────────────────────────────────────────
///
/// RDCSS (atomic_rdcss.hpp) uses single-width CAS on atom_t, which
/// is lock-free on RV32 via lr.w/sc.w.  No changes needed.

#include "atomic_types.hpp"

namespace thetis {

// ── cas2 (strong) ───────────────────────────────────────────────────────────
//
// Falls back to __atomic_compare_exchange (libatomic, lock-based on RV32).
// atom_big_t = uint64_t on RV32.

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
//
// On RV32, a 64-bit load is NOT atomic (two separate 32-bit loads).
// Use only as a hint value before a validating CAS.

[[nodiscard]] inline atom_big_t
load2(const atom_big_t* obj,
      [[maybe_unused]] std::memory_order order = std::memory_order_acquire) noexcept
{
    return *reinterpret_cast<const volatile atom_big_t*>(obj);
}

// ── load2_atomic ────────────────────────────────────────────────────────────
//
// Truly atomic 64-bit load via __atomic_load (libatomic on RV32).

[[nodiscard]] inline atom_big_t
load2_atomic(atom_big_t* obj,
             std::memory_order order = std::memory_order_seq_cst) noexcept
{
    atom_big_t value;
    __atomic_load(obj, &value, static_cast<int>(order));
    return value;
}

// ── store2 (non-atomic) ────────────────────────────────────────────────────

inline void
store2(atom_big_t* obj, atom_big_t val) noexcept
{
    *reinterpret_cast<volatile atom_big_t*>(obj) = val;
}

// ── store2_atomic ───────────────────────────────────────────────────────────
//
// Truly atomic 64-bit store via __atomic_store (libatomic on RV32).

inline void
store2_atomic(atom_big_t* obj, atom_big_t val,
              std::memory_order order = std::memory_order_seq_cst) noexcept
{
    __atomic_store(obj, &val, static_cast<int>(order));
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
