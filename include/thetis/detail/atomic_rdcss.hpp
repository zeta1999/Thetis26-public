#pragma once

/// @file atomic_rdcss.hpp
/// @brief RDCSS (Restricted Double Compare Single Swap) primitive.
///
/// Atomically performs:
///   if (*guard == guard_expected && *target == target_expected)
///       *target = target_desired;
///
/// Based on Harris, Fraser & Pratt (2002) "A Practical Multi-Word
/// Compare-and-Swap Operation".  Uses single-word CAS (CAS1) with
/// low-bit pointer tagging to install descriptors.
///
/// Constraint: all plain values stored in target locations must have
/// bit 0 == 0 (i.e. even values or aligned pointers).  Tagged
/// descriptor pointers have bit 0 == 1.
///
/// ── CAS2 (DWCAS) enhancements ──────────────────────────────────
///
/// When hardware DWCAS is available (cas2()), two enhancements can
/// eliminate limitations of the CAS1-based scheme:
///
///   1. {value, version} pairs — Store a monotonic version counter
///      alongside each value.  CAS2 compares both halves atomically,
///      so even if a value is recycled (A→B→A), the version number
///      will differ.  This eliminates ABA without epoch-based
///      reclamation or hazard pointers.
///
///   2. {value, descriptor_tag} pairs — Store a descriptor pointer
///      (or index) in the second half instead of using the low bit
///      of the value.  This removes the even-value restriction and
///      allows the full 64-bit value range.  A zero tag means "plain
///      value"; a non-zero tag means "descriptor in progress".
///
/// Both approaches trade a wider CAS (128-bit) for simpler
/// invariants.  They compose naturally with MCAS built on top of
/// RDCSS.
/// ────────────────────────────────────────────────────────────────

#include <atomic>

#include "atomic_types.hpp"
#include "atomic_backoff.hpp"

namespace thetis {

// ── Descriptor ───────────────────────────────────────────────────────────────

/// Describes a single RDCSS operation.  Caller owns the descriptor and must
/// keep it alive until the operation completes (i.e. until rdcss() returns).
struct alignas(16) rdcss_descriptor {
    std::atomic<atom_t>* guard;            ///< Read-only control word.
    atom_t               guard_expected;   ///< Expected value of *guard.
    std::atomic<atom_t>* target;           ///< Location to update.
    atom_t               target_expected;  ///< Expected current value of *target.
    atom_t               target_desired;   ///< Value to write if both match.
};

static_assert(alignof(rdcss_descriptor) >= 2,
              "rdcss_descriptor must be at least 2-byte aligned for pointer tagging");

// ── Pointer tagging ──────────────────────────────────────────────────────────

/// Check whether a value is a tagged descriptor pointer (bit 0 set).
[[nodiscard]] constexpr bool
is_rdcss_descriptor(atom_t v) noexcept {
    return (v & 1u) != 0;
}

/// Tag a descriptor pointer by setting bit 0.
[[nodiscard]] inline atom_t
to_tagged(rdcss_descriptor* desc) noexcept {
    return reinterpret_cast<atom_t>(desc) | 1u;
}

/// Untag a value to recover the descriptor pointer (clear bit 0).
[[nodiscard]] inline rdcss_descriptor*
to_descriptor(atom_t v) noexcept {
    return reinterpret_cast<rdcss_descriptor*>(v & ~atom_t{1});
}

// ── Core functions ───────────────────────────────────────────────────────────

/// Phase 2: complete an in-progress RDCSS whose descriptor is installed in
/// *target.  Loads the guard and either commits (guard matches) or rolls back.
/// Safe to call from any thread (helping protocol).
inline void
rdcss_complete(rdcss_descriptor* desc) noexcept {
    atom_t expected_tag = to_tagged(desc);

    // Read the guard to decide commit vs rollback.
    const atom_t g = desc->guard->load(std::memory_order_acquire);

    if (g == desc->guard_expected) {
        // Commit: replace tagged descriptor with desired value.
        // If CAS fails, another helper already completed it.
        desc->target->compare_exchange_strong(
            expected_tag,
            desc->target_desired,
            std::memory_order_release,
            std::memory_order_relaxed);
    } else {
        // Rollback: replace tagged descriptor with original value.
        desc->target->compare_exchange_strong(
            expected_tag,
            desc->target_expected,
            std::memory_order_release,
            std::memory_order_relaxed);
    }
}

/// Perform an RDCSS operation described by @p desc.
///
/// Returns the value that was in *target at the linearization point:
///   - target_expected  if the operation succeeded (target was updated)
///   - some other value if the operation failed (target was not updated)
[[nodiscard]] inline atom_t
rdcss(rdcss_descriptor* desc) noexcept {
    backoff bo;

    for (;;) {
        atom_t v = desc->target_expected;

        // Phase 1: try to install our descriptor.
        if (desc->target->compare_exchange_strong(
                v,
                to_tagged(desc),
                std::memory_order_acq_rel,
                std::memory_order_acquire))
        {
            // Descriptor installed — complete it.
            rdcss_complete(desc);
            return desc->target_expected;
        }

        // CAS failed.  v now holds the current value of *target.
        if (is_rdcss_descriptor(v)) {
            // Another RDCSS is in progress — help it, then retry.
            rdcss_complete(to_descriptor(v));
            bo();
            continue;
        }

        // Plain value but not what we expected — RDCSS fails.
        return v;
    }
}

/// Safely read an atomic location that may contain a tagged RDCSS descriptor.
/// Helps complete any in-progress operation and returns a plain value.
[[nodiscard]] inline atom_t
rdcss_read(std::atomic<atom_t>* addr) noexcept {
    for (;;) {
        atom_t v = addr->load(std::memory_order_acquire);
        if (!is_rdcss_descriptor(v))
            return v;
        // Help the in-progress RDCSS, then retry.
        rdcss_complete(to_descriptor(v));
    }
}

} // namespace thetis
