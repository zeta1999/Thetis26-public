#pragma once

/// @file atomic_xtensa.hpp
/// @brief Xtensa (ESP32/S2/S3) atomic primitives — lock-based via libatomic.
///
/// ── Architecture ───────────────────────────────────────────────────
///
/// Xtensa LX6 (ESP32) and LX7 (ESP32-S2/S3) are 32-bit architectures.
/// ESP32-S3 has S32C1I (32-bit compare-and-swap) but no 64-bit atomic.
/// ESP32 (LX6) has S32C1I gated by XCHAL_HAVE_S32C1I.
///
/// For 32-bit atomics (atom_t = uint32_t), the compiler uses S32C1I
/// or library fallbacks — these are effectively lock-free on S32C1I
/// cores, and interrupt-masking-based on cores without it.
///
/// For 64-bit CAS2 (atom_big_t = uint64_t), there is no hardware
/// double-width atomic.  We fall back to GCC __atomic builtins which
/// call libatomic (lock-based: interrupt masking on single-core,
/// spinlock on dual-core ESP32/S3).  This is NOT lock-free.
///
/// ── Implications for data structures ───────────────────────────────
///
/// Lock-based path is fine for all data structures on Xtensa. The user
/// explicitly opts into lock-based operation on these targets.
///
/// For the best experience on Xtensa:
///   - Use dense_hashmap_v6 (no CAS2, pointer-to-pair + EBR)
///   - Lock-based data structures work on all ESP32 Xtensa variants
///   - Dual-core ESP32/S3: contention handled by libatomic spinlocks
///   - Single-core ESP32-S2: interrupt masking (no spinlock needed)
///
/// ── FreeRTOS integration ───────────────────────────────────────────
///
/// On ESP-IDF, libatomic is part of the GCC toolchain and is linked
/// automatically.  The runtime uses portENTER_CRITICAL / portEXIT_CRITICAL
/// (interrupt masking + spinlock on SMP) under the hood.

#include "atomic_types.hpp"

namespace thetis {

// ── cas2 (strong) ───────────────────────────────────────────────────────────
//
// Falls back to __atomic_compare_exchange (libatomic, lock-based on Xtensa).
// atom_big_t = uint64_t on Xtensa.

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
// On Xtensa, a 64-bit load is NOT atomic (two separate 32-bit loads).
// Use only as a hint value before a validating CAS.

[[nodiscard]] inline atom_big_t
load2(const atom_big_t* obj,
      [[maybe_unused]] std::memory_order order = std::memory_order_acquire) noexcept
{
    return *reinterpret_cast<const volatile atom_big_t*>(obj);
}

// ── load2_atomic ────────────────────────────────────────────────────────────
//
// Truly atomic 64-bit load via __atomic_load (libatomic on Xtensa).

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
// Truly atomic 64-bit store via __atomic_store (libatomic on Xtensa).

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
