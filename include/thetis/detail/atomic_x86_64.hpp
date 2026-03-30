#pragma once

/// @file atomic_x86_64.hpp
/// @brief x86_64 DWCAS via lock cmpxchg16b (GCC & Clang).
///
/// Requires: any x86_64 CPU produced since ~2005 (cmpxchg16b support).
/// Compile with @c -mcx16 to let std::atomic<__int128> also be lock-free.
///
/// Memory ordering: lock cmpxchg16b is a full barrier (seq_cst).
/// The memory_order parameters are accepted for API uniformity but
/// cannot weaken the fence on x86.
///
/// Assembly primitives derived from lfqueue by Ruslan Nikolaev
/// (Dual 2-BSD/MIT license).

#include "atomic_types.hpp"

namespace thetis {

// ── cas2 (strong) ───────────────────────────────────────────────────────────
//
// Atomically: if (*obj == expected) { *obj = desired; return true; }
//             else { expected = *obj; return false; }
//
// Single `lock cmpxchg16b`.  Never spuriously fails.

[[nodiscard]] inline bool
cas2(atom_big_t* obj, atom_big_t& expected, atom_big_t desired,
     [[maybe_unused]] std::memory_order succ = std::memory_order_seq_cst,
     [[maybe_unused]] std::memory_order fail = std::memory_order_seq_cst) noexcept
{
    atom_t exp_lo = atom_low(expected);
    atom_t exp_hi = atom_high(expected);
    bool result;

    __asm__ __volatile__(
        "lock cmpxchg16b %[mem]"
        : [mem] "+m" (*obj),
          "=@ccz" (result),          // ZF → result (GCC 6+ / Clang 7+)
          "+a" (exp_lo),             // rax: expected low  (read-write)
          "+d" (exp_hi)              // rdx: expected high (read-write)
        : "b" (atom_low(desired)),   // rbx: desired low
          "c" (atom_high(desired))   // rcx: desired high
    );

    if (!result)
        expected = atom_join(exp_hi, exp_lo);

    return result;
}

// ── cas2_weak ───────────────────────────────────────────────────────────────
// On x86_64, weak == strong (cmpxchg16b cannot spuriously fail).

[[nodiscard]] inline bool
cas2_weak(atom_big_t* obj, atom_big_t& expected, atom_big_t desired,
          std::memory_order succ = std::memory_order_seq_cst,
          std::memory_order fail = std::memory_order_seq_cst) noexcept
{
    return cas2(obj, expected, desired, succ, fail);
}

// ── load2 (split, non-atomic) ───────────────────────────────────────────────
//
// Reads each 64-bit half atomically but the 128-bit pair is NOT atomic.
// Use when you only need a hint value that will be validated by a
// subsequent CAS.

[[nodiscard]] inline atom_big_t
load2(const atom_big_t* obj,
      [[maybe_unused]] std::memory_order order = std::memory_order_acquire) noexcept
{
    return *reinterpret_cast<const volatile atom_big_t*>(obj);
}

// ── load2_atomic ────────────────────────────────────────────────────────────
//
// Truly atomic 128-bit load via a dummy CAS(0→0).  Slower than load2()
// but guarantees a consistent snapshot.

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
//
// Atomic 128-bit store via CAS loop.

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
