#pragma once

/// @file atomic_backoff.hpp
/// @brief CPU pause hints, exponential spin-backoff, and spin-wait macros.

#include <cstdint>

namespace thetis {

// ── CPU pause hint ──────────────────────────────────────────────────────────
//
// In spin-wait loops this reduces power consumption and avoids memory-order
// pipeline stalls.  On x86_64 it emits PAUSE; on AArch64 YIELD; on RISC-V
// the Zihintpause encoding (NOP on cores without the extension).

inline void cpu_pause() noexcept {
#if defined(__x86_64__)
    __asm__ volatile("pause" ::: "memory");
#elif defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#elif defined(__riscv)
    // Zihintpause — encodes as a special FENCE hint.
    // Decodes as NOP on cores that lack the extension.
    __asm__ volatile(".4byte 0x0100000f" ::: "memory");
#elif defined(__XTENSA__)
    // Xtensa: NOP with memory barrier.  WAITI would be too aggressive
    // for spin loops (it halts the core until an interrupt).
    __asm__ volatile("nop" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");   // compiler barrier only
#endif
}

/// C-style macro form of cpu_pause(), for use inside other macros.
#define THETIS_CPU_PAUSE() ::thetis::cpu_pause()

// ── Exponential spin-backoff ────────────────────────────────────────────────
//
// Each call to operator() spins for `count` pause iterations then doubles
// `count` up to `max_spins`.  Call reset() to restart the ramp.
//
//   thetis::backoff bo;
//   while (!try_lock()) bo();

class backoff {
public:
    static constexpr std::uint32_t kMinSpins   = 4;
    static constexpr std::uint32_t kDefaultMax = 1024;

    explicit constexpr backoff(std::uint32_t max_spins = kDefaultMax) noexcept
        : count_{kMinSpins}, max_{max_spins} {}

    void operator()() noexcept {
        for (std::uint32_t i = 0; i < count_; ++i)
            cpu_pause();
        if (count_ < max_)
            count_ <<= 1;
    }

    void reset() noexcept { count_ = kMinSpins; }

private:
    std::uint32_t count_;
    std::uint32_t max_;
};

/// Spin-wait until @p cond becomes true, with exponential backoff.
#define THETIS_SPIN_WAIT(cond)                \
    do {                                      \
        ::thetis::backoff thetis_bo_;         \
        while (!(cond)) thetis_bo_();         \
    } while (0)

} // namespace thetis
