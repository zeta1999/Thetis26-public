#pragma once

/// @file stack_lf.hpp
/// @brief Lock-free Treiber stack.
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// The Treiber stack (1986) is the simplest useful lock-free data
/// structure.  It's a singly-linked list with a single atomic pointer
/// `top_` that always points to the head node.
///
/// push(val):
///   1. Allocate node n with n.data = val
///   2. Loop:
///      a. n.next = top_.load()
///      b. CAS(top_, n.next, n)   // swing top from old head to new node
///      c. If CAS succeeds → done. Else → retry (another thread pushed).
///
/// pop():
///   1. Loop:
///      a. t = top_.load()
///      b. If t == null → return nullopt (empty stack)
///      c. CAS(top_, t, t.next)   // swing top from current head to next
///      d. If CAS succeeds → return t.data. Else → retry.
///
/// ── Why it works ─────────────────────────────────────────────────
///
/// Lock-freedom: at least one CAS succeeds in any concurrent execution.
/// Linearization point: the successful CAS on top_. Push linearizes
/// when top_ swings to the new node; pop linearizes when top_ swings
/// to the next node.
///
/// ── Tradeoffs ────────────────────────────────────────────────────
///
/// Pros:
///   - Extremely simple (< 30 lines of logic)
///   - No lock acquisition → immune to priority inversion
///   - Single contention point → predictable cache behavior
///
/// Cons:
///   - All threads CAS the same cache line (top_) → limits scalability
///   - Without reclamation, nodes leak (we use this policy everywhere)
///   - ABA problem: with reclamation, a freed node could be reused at
///     the same address, causing CAS to spuriously succeed. Not an issue
///     here since we never free nodes.
///
/// ── Measured performance (Apple M-series, 8-core, Release) ───────
///
/// Sequential: 148 M ops/sec (push+pop pairs)
/// MPMC 4p4c:  9 M ops/sec
///   → 16x slowdown from contention, all 8 threads fighting one CAS.
///     This is the fundamental bottleneck that the elimination array
///     in stack_wf addresses.
///
/// Adversarial (1 victim + 3 aggressors):
///   Push: median 83 ns, p99 6000 ns, max 339 μs (max/med = 4082x)
///   Pop:  median 125 ns, p99 7458 ns, max 3186 μs (max/med = 25485x)
///   → Extreme tail latency — a thread can be starved for milliseconds
///     under sustained contention. This is the lock-free (not wait-free)
///     guarantee: system-wide progress, but individual threads may starve.
///
/// ── Memory ordering ──────────────────────────────────────────────
///
/// push: release on CAS success (ensures node initialization is visible)
/// pop:  acquire on load (ensures we read valid node.next and node.data)
/// These are the minimum orderings needed for correctness.
///
/// Reference: R.K. Treiber, "Systems Programming: Coping with
/// Parallelism," IBM Technical Report, 1986.

#include <atomic>
#include <optional>

#include "detail/atomic_backoff.hpp"

namespace thetis {

template <typename T>
class stack_lf {
    struct node {
        T     data;
        node* next;
    };

    std::atomic<node*> top_{nullptr};

public:
    using value_type = T;

    void push(const T& val) {
        auto* n = new node{val, nullptr};
        backoff bo;
        for (;;) {
            n->next = top_.load(std::memory_order_relaxed);
            if (top_.compare_exchange_weak(
                    n->next, n,
                    std::memory_order_release,
                    std::memory_order_relaxed))
                return;
            bo();
        }
    }

    std::optional<T> pop() {
        backoff bo;
        for (;;) {
            node* t = top_.load(std::memory_order_acquire);
            if (!t)
                return std::nullopt;
            if (top_.compare_exchange_weak(
                    t, t->next,
                    std::memory_order_relaxed,
                    std::memory_order_relaxed)) {
                return t->data;
                // Node intentionally leaked — no reclamation.
            }
            bo();
        }
    }

    bool empty() const {
        return top_.load(std::memory_order_acquire) == nullptr;
    }
};

} // namespace thetis
