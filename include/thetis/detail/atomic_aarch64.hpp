#pragma once

/// @file atomic_aarch64.hpp
/// @brief AArch64 DWCAS via ldaxp/stlxp (GCC & Clang).
///
/// Works on all ARMv8-A cores (Apple Silicon, Graviton, Cortex-A series).
///
/// Memory ordering: ldaxp provides acquire, stlxp provides release.
/// This is slightly stronger than relaxed but weaker than seq_cst.
/// The memory_order parameters are accepted for API uniformity.
///
/// Assembly primitives derived from lfqueue by Ruslan Nikolaev
/// (Dual 2-BSD/MIT license).

#include "atomic_types.hpp"

namespace thetis {

// ── cas2 (strong) ───────────────────────────────────────────────────────────
//
// Loops on spurious STLXP failure (LL/SC can fail spuriously on ARM).
// Guaranteed to return true if *obj == expected, false otherwise.

[[nodiscard]] inline bool
cas2(atom_big_t* obj, atom_big_t& expected, atom_big_t desired,
     [[maybe_unused]] std::memory_order succ = std::memory_order_seq_cst,
     [[maybe_unused]] std::memory_order fail = std::memory_order_seq_cst) noexcept
{
    const atom_t exp_lo = atom_low(expected);
    const atom_t exp_hi = atom_high(expected);
    const atom_t des_lo = atom_low(desired);
    const atom_t des_hi = atom_high(desired);
    atom_t cur_lo, cur_hi;
    atom_t* ptr = reinterpret_cast<atom_t*>(obj);

    for (;;) {
        __asm__ volatile(
            "ldaxp %0, %1, [%2]"
            : "=&r"(cur_lo), "=&r"(cur_hi)
            : "r"(ptr)
            : "memory"
        );

        if (cur_lo != exp_lo || cur_hi != exp_hi) {
            // Mismatch — clear the exclusive monitor and report current value.
            __asm__ volatile("clrex" ::: "memory");
            expected = atom_join(cur_hi, cur_lo);
            return false;
        }

        unsigned long status;
        __asm__ volatile(
            "stlxp %w0, %1, %2, [%3]"
            : "=&r"(status)
            : "r"(des_lo), "r"(des_hi), "r"(ptr)
            : "memory"
        );

        if (status == 0)
            return true;
        // Spurious STLXP failure — retry the whole LL/SC.
    }
}

// ── cas2_weak ───────────────────────────────────────────────────────────────
//
// Single LL/SC attempt.  May return false even when *obj == expected
// (spurious failure from cache-line eviction / contention).
// Prefer in CAS loops where you retry anyway.

[[nodiscard]] inline bool
cas2_weak(atom_big_t* obj, atom_big_t& expected, atom_big_t desired,
          [[maybe_unused]] std::memory_order succ = std::memory_order_seq_cst,
          [[maybe_unused]] std::memory_order fail = std::memory_order_seq_cst) noexcept
{
    const atom_t exp_lo = atom_low(expected);
    const atom_t exp_hi = atom_high(expected);
    atom_t cur_lo, cur_hi;
    atom_t* ptr = reinterpret_cast<atom_t*>(obj);

    __asm__ volatile(
        "ldaxp %0, %1, [%2]"
        : "=&r"(cur_lo), "=&r"(cur_hi)
        : "r"(ptr)
        : "memory"
    );

    if (cur_lo != exp_lo || cur_hi != exp_hi) {
        __asm__ volatile("clrex" ::: "memory");
        expected = atom_join(cur_hi, cur_lo);
        return false;
    }

    unsigned long status;
    __asm__ volatile(
        "stlxp %w0, %1, %2, [%3]"
        : "=&r"(status)
        : "r"(atom_low(desired)), "r"(atom_high(desired)), "r"(ptr)
        : "memory"
    );

    return status == 0;
}

// ── load2 (split, non-atomic) ───────────────────────────────────────────────

[[nodiscard]] inline atom_big_t
load2(const atom_big_t* obj,
      [[maybe_unused]] std::memory_order order = std::memory_order_acquire) noexcept
{
    return *reinterpret_cast<const volatile atom_big_t*>(obj);
}

// ── load2_atomic ────────────────────────────────────────────────────────────
//
// Truly atomic 128-bit load via a dummy CAS(0→0).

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
