#pragma once

/// @file atomic_types.hpp
/// @brief Core types, alignment constants, and helpers for thetis atomics.
///
/// ── Architecture-dependent sizing ─────────────────────────────────
///
///   Arch          atom_t    atom_big_t    CAS2 width    Lock-free CAS2?
///   ──────────    ──────    ──────────    ──────────    ───────────────
///   x86_64        64-bit    128-bit       128-bit       Yes (cmpxchg16b)
///   AArch64       64-bit    128-bit       128-bit       Yes (ldaxp/stlxp)
///   RISC-V 64     64-bit    128-bit       128-bit       No  (libatomic)
///   RISC-V 32     32-bit     64-bit        64-bit       No  (libatomic)
///   Xtensa        32-bit     64-bit        64-bit       No  (libatomic)
///
/// On RV32, atom_t is the native 32-bit word.  atom_big_t is 64-bit
/// (double-width), matching the same "two halves" pattern used on
/// 64-bit arches.  CAS2 on 64 bits is NOT lock-free on RV32 (only
/// lr.w/sc.w exist — 32-bit exclusive access).
///
/// Data structures that use only atom_t (stacks, ordered dicts, ring
/// buffers, priority queues) work natively on RV32.  The dense hashmap
/// family (which packs [tag, key] into atom_big_t) needs a different
/// approach on RV32 — see dense_hashmap_v6 (pointer-to-pair + EBR).

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace thetis {

// ── Word-width atomic types ─────────────────────────────────────────────────
//
// atom_t  = native word width (64-bit on LP64 arches, 32-bit on ILP32/RV32).
// satom_t = signed counterpart.
//
// On RV32: atom_t = uint32_t, matching lr.w/sc.w (32-bit atomics).
// On all 64-bit targets: atom_t = uint64_t.

#if (defined(__riscv) && (__riscv_xlen == 32)) || defined(__XTENSA__)

using atom_t  = std::uint32_t;          ///< 32-bit word on RV32.
using satom_t = std::int32_t;           ///< Signed 32-bit word on RV32.

#else

using atom_t  = std::uint64_t;          ///< 64-bit word on 64-bit arches.
using satom_t = std::int64_t;           ///< Signed 64-bit word on 64-bit arches.

#endif

// ── Double-width type ─────────────────────────────────────────────────────
//
// Required for DWCAS / CAS2.  Must be properly aligned when passed to cas2().
//
// On 64-bit arches: __uint128_t (GCC/Clang extension).
// On RV32:          uint64_t (two 32-bit halves).

#if (defined(__riscv) && (__riscv_xlen == 32)) || defined(__XTENSA__)

using atom_big_t = std::uint64_t;       ///< 64-bit double-width on RV32.

#else

#if defined(__GNUC__) || defined(__clang__)
# pragma GCC diagnostic push
# pragma GCC diagnostic ignored "-Wpedantic"
#endif

using atom_big_t = __uint128_t;         ///< 128-bit double-width on 64-bit arches.

#if defined(__GNUC__) || defined(__clang__)
# pragma GCC diagnostic pop
#endif

#endif // __riscv_xlen == 32 || __XTENSA__

// ── Width constants ─────────────────────────────────────────────────────────

#if (defined(__riscv) && (__riscv_xlen == 32)) || defined(__XTENSA__)

inline constexpr unsigned kAtomWidth    = 32;   ///< Bits in atom_t.
inline constexpr unsigned kAtomBigWidth = 64;   ///< Bits in atom_big_t.
inline constexpr unsigned kAtomLog2     = 2;    ///< log2(sizeof(atom_t)).

#else

inline constexpr unsigned kAtomWidth    = 64;   ///< Bits in atom_t.
inline constexpr unsigned kAtomBigWidth = 128;  ///< Bits in atom_big_t.
inline constexpr unsigned kAtomLog2     = 3;    ///< log2(sizeof(atom_t)).

#endif

// ── Cache-line geometry ─────────────────────────────────────────────────────
//
// On x86_64 / AArch64: 64-byte cache lines, spatial prefetcher pulls pairs
// (128 bytes).  On RV32 embedded (ESP32-C3 etc.): typically 32-byte or no
// cache.  We use 64 bytes on RV32 as a reasonable middle ground — wastes
// some RAM on tiny targets but prevents false sharing on SMP-capable chips.

#if (defined(__riscv) && (__riscv_xlen == 32)) || defined(__XTENSA__)

inline constexpr std::size_t kCacheShift = 6u;
inline constexpr std::size_t kCacheBytes = 1u << kCacheShift;  ///< 64

#else

inline constexpr std::size_t kCacheShift = 7u;
inline constexpr std::size_t kCacheBytes = 1u << kCacheShift;  ///< 128

#endif

/// Pad to a full cache-line pair (or single line on RV32).  Place between
/// hot fields owned by different threads.
struct alignas(kCacheBytes) cacheline_pad {
    char data[kCacheBytes];
};

// ── Aligned double-width storage ────────────────────────────────────────────
//
// On 64-bit arches: 16-byte aligned (cmpxchg16b / ldaxp require it).
// On RV32:          8-byte aligned (natural alignment for uint64_t).

inline constexpr std::size_t kAtomBigAlign = sizeof(atom_big_t);

struct alignas(kAtomBigAlign) atom_big_aligned {
    atom_big_t value{};
};

// ── Compile-time feature detection ──────────────────────────────────────────

/// True when the architecture has a hardware DWCAS (double-width CAS).
/// On RISC-V (32 and 64) this is false: cas2() falls back to libatomic.
inline constexpr bool kHasDWCAS =
#if defined(__x86_64__) || defined(__aarch64__)
    true;
#else
    false;
#endif

/// True when double-width loads can be split into two independent atomic
/// half-loads.  On RV32, 64-bit values are NOT atomically loadable as
/// two independent 32-bit halves (the pair is not atomic).
inline constexpr bool kLoadSplit =
#if defined(__x86_64__) || defined(__aarch64__)
    true;
#else
    false;
#endif

// ── Double-width helpers ────────────────────────────────────────────────────
//
// Join two atom_t halves into an atom_big_t, or extract halves.
// On 64-bit: join(hi64, lo64) → 128-bit; low/high extract 64-bit halves.
// On RV32:   join(hi32, lo32) → 64-bit;  low/high extract 32-bit halves.

/// Join two halves into a double-width value (high:low).
[[nodiscard]] constexpr atom_big_t
atom_join(atom_t high, atom_t low) noexcept {
    return (static_cast<atom_big_t>(high) << kAtomWidth) |
            static_cast<atom_big_t>(low);
}

/// Extract the low half of a double-width value.
[[nodiscard]] constexpr atom_t atom_low(atom_big_t v) noexcept {
    return static_cast<atom_t>(v);
}

/// Extract the high half of a double-width value.
[[nodiscard]] constexpr atom_t atom_high(atom_big_t v) noexcept {
    return static_cast<atom_t>(v >> kAtomWidth);
}

// ── Compiler hints ──────────────────────────────────────────────────────────

/// Tell the optimiser that @p cond is always true.
#if defined(__GNUC__) || defined(__clang__)
# define THETIS_ASSUME(cond) \
    do { if (!(cond)) __builtin_unreachable(); } while (0)
#else
# define THETIS_ASSUME(cond) ((void)0)
#endif

/// Compiler-only memory barrier (no hardware fence).
#define THETIS_COMPILER_BARRIER() __asm__ volatile("" ::: "memory")

/// CPU-level pause/yield hint for spin-wait loops.
/// Reduces power consumption and pipeline contention during busy-waits.
#if defined(__x86_64__) || defined(__i386__)
#  define THETIS_CPU_RELAX() __asm__ volatile("pause" ::: "memory")
#elif defined(__aarch64__)
#  define THETIS_CPU_RELAX() __asm__ volatile("yield" ::: "memory")
#elif defined(__riscv)
#  define THETIS_CPU_RELAX() __asm__ volatile("" ::: "memory")
#else
#  define THETIS_CPU_RELAX() __asm__ volatile("" ::: "memory")
#endif

} // namespace thetis
