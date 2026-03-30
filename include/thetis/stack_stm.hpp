#pragma once

/// @file stack_stm.hpp
/// @brief Thread-safe stack using Software Transactional Memory.
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// A singly-linked list with a tmtype<node*> head pointer. Push and
/// pop are STM transactions. The _tx variants compose inside
/// existing transactions for multi-structure atomicity.
///
/// ── Why this exists ──────────────────────────────────────────────
///
/// stack_lf/wf are faster for single-stack operations.
/// stack_stm exists for COMPOSABILITY:
///
///   // Atomic move from one stack to another (impossible with LF/WF)
///   update_tx([&] {
///       auto val = stack_a.pop_tx();
///       if (val) stack_b.push_tx(*val);
///   });
///
/// ── Platform ─────────────────────────────────────────────────────
///
/// x86_64 + AArch64 only (requires DWCAS via stm.hpp).

#if !defined(__x86_64__) && !defined(_M_X64) && !defined(__aarch64__) && !defined(_M_ARM64)
#error "stack_stm.hpp requires DWCAS (x86_64 or AArch64)"
#endif

#include "stm.hpp"
#include <cstdint>
#include <optional>

namespace thetis {

/// Thread-safe stack backed by STM (OneFile-WF).
///
/// All operations are transactional. Use push_tx/pop_tx/top_tx
/// inside an existing transaction for multi-structure atomicity.
template <typename T>
class stack_stm {
    static_assert(sizeof(T) <= sizeof(uint64_t), "T must fit in 64 bits");

    struct node : stm::tm_base {
        stm::tmtype<T>     value;
        stm::tmtype<node*> next;

        node() { next.isolated_store(nullptr); }
        explicit node(const T& v, node* n = nullptr) {
            value.isolated_store(v);
            next.isolated_store(n);
        }
    };

    stm::tmtype<node*>   head_{nullptr};
    stm::tmtype<int64_t> size_{0};

    // Per-thread result slots for pop/top.
    // Writes go through the STM write_set (only committed writes are
    // applied via DCAS), eliminating the data race that occurs when
    // multiple helpers execute the same lambda concurrently.
    stm::tmtype<uint64_t> pop_has_[stm::kMaxThreads];
    stm::tmtype<uint64_t> pop_val_[stm::kMaxThreads];

public:
    using value_type = T;

    // ── Transactional operations (call inside update_tx/read_tx) ──────

    /// Push within an existing transaction.
    void push_tx(const T& value) {
        auto* nn = stm::tm_new<node>(value);
        nn->next.pstore(head_.pload());
        head_.pstore(nn);
        size_.pstore(size_.pload() + 1);
    }

    /// Pop within an existing transaction. Returns nullopt if empty.
    std::optional<T> pop_tx() {
        node* top = head_.pload();
        if (top == nullptr) return std::nullopt;
        T val = top->value.pload();
        head_.pstore(top->next.pload());
        size_.pstore(size_.pload() - 1);
        // Retire via hazard eras — freed once no reader can see it.
        stm::tm_delete(top);
        return val;
    }

    /// Peek at top within an existing transaction.
    std::optional<T> top_tx() const {
        node* top = head_.pload();
        if (top == nullptr) return std::nullopt;
        return top->value.pload();
    }

    // ── Standalone operations (each is its own transaction) ───────────

    /// Push a value. Write transaction (wait-free).
    /// Captures value by value to avoid cross-thread stack access in helping.
    void push(const T& value) {
        stm::update_tx([this, value] { push_tx(value); });
    }

    /// Pop a value. Write transaction (wait-free).
    ///
    /// Results are passed through per-thread tmtype slots (transactional
    /// writes via the write_set). Only committed writes are applied via
    /// DCAS, eliminating the data race that occurs when multiple helpers
    /// execute the same lambda and aborted writes overwrite committed ones.
    std::optional<T> pop() {
        const int tid = stm::get_tid();
        stm::update_tx([this, tid] {
            node* top = head_.pload();
            if (!top) {
                pop_has_[tid].pstore(uint64_t(0));
                return;
            }
            T v = top->value.pload();
            head_.pstore(top->next.pload());
            size_.pstore(size_.pload() - 1);
            stm::tm_delete(top);
            uint64_t u = 0;
            std::memcpy(&u, &v, sizeof(T));
            pop_val_[tid].pstore(u);
            pop_has_[tid].pstore(uint64_t(1));
        });
        if (pop_has_[tid].pload() == 0) return std::nullopt;
        T v{};
        uint64_t u = pop_val_[tid].pload();
        std::memcpy(&v, &u, sizeof(T));
        return v;
    }

    /// Peek at top. Read transaction (lock-free).
    std::optional<T> top() const {
        const int tid = stm::get_tid();
        stm::update_tx([this, tid] {
            node* top = head_.pload();
            if (!top) {
                const_cast<stack_stm*>(this)->pop_has_[tid].pstore(uint64_t(0));
                return;
            }
            T v = top->value.pload();
            uint64_t u = 0;
            std::memcpy(&u, &v, sizeof(T));
            const_cast<stack_stm*>(this)->pop_val_[tid].pstore(u);
            const_cast<stack_stm*>(this)->pop_has_[tid].pstore(uint64_t(1));
        });
        if (const_cast<stack_stm*>(this)->pop_has_[tid].pload() == 0) return std::nullopt;
        T v{};
        uint64_t u = const_cast<stack_stm*>(this)->pop_val_[tid].pload();
        std::memcpy(&v, &u, sizeof(T));
        return v;
    }

    /// Approximate size (read transaction).
    std::size_t size() const {
        return static_cast<std::size_t>(
            stm::read_tx<int64_t>([this] { return size_.pload(); }));
    }

    bool empty() const { return size() == 0; }
};

} // namespace thetis
