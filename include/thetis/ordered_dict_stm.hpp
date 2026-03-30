#pragma once

/// @file ordered_dict_stm.hpp
/// @brief Ordered dictionary using Software Transactional Memory.
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// A sorted linked list (skip list) where all node fields — key,
/// value, next pointers, height — are tmtype<> transactional
/// variables. Operations are STM transactions (update_tx/read_tx),
/// making multi-key atomic operations trivial to compose.
///
/// Unlike ordered_dict_lf (hand-tuned CAS loops, marked pointers,
/// find_predecessors), this implementation is sequential code
/// wrapped in STM transactions. The STM engine handles
/// concurrency, conflict detection, and rollback.
///
/// ── Why this exists ──────────────────────────────────────────────
///
/// ordered_dict_lf/wf are 5-10x faster for single-key operations.
/// ordered_dict_stm exists for COMPOSABILITY:
///
///   // Atomic transfer between two dictionaries (impossible with LF/WF)
///   update_tx([&] {
///       auto val = dict_a.find_tx(key);
///       if (val) {
///           dict_a.erase_tx(key);
///           dict_b.insert_tx(key, *val);
///       }
///   });
///
/// ── Performance expectations ─────────────────────────────────────
///
/// ~2-5x slower than LF for single-key ops (serialized commits).
/// The tradeoff is composability, not raw throughput.
///
/// ── Platform ─────────────────────────────────────────────────────
///
/// x86_64 + AArch64 only (requires DWCAS via stm.hpp).

#if !defined(__x86_64__) && !defined(_M_X64) && !defined(__aarch64__) && !defined(_M_ARM64)
#error "ordered_dict_stm.hpp requires DWCAS (x86_64 or AArch64)"
#endif

#include "stm.hpp"
#include <cstdint>
#include <optional>
#include <random>
#include <thread>

namespace thetis {

/// Ordered dictionary backed by STM (OneFile-WF).
///
/// All operations are transactional. Use find_tx/insert_tx/erase_tx
/// inside an existing transaction for multi-key atomicity, or use
/// find/insert/erase for standalone single-key operations.
template <typename K, typename V>
class ordered_dict_stm {
    static_assert(sizeof(K) <= sizeof(uint64_t), "Key must fit in 64 bits");
    static_assert(sizeof(V) <= sizeof(uint64_t), "Value must fit in 64 bits");

    static constexpr int kMaxHeight = 16;

    struct node : stm::tm_base {
        stm::tmtype<K>        key;
        stm::tmtype<V>        value;
        stm::tmtype<int64_t>  height;
        stm::tmtype<node*>    next[kMaxHeight];

        node() {
            height.isolated_store(0);
            for (int i = 0; i < kMaxHeight; ++i)
                next[i].isolated_store(nullptr);
        }

        node(const K& k, const V& v, int h) {
            key.isolated_store(k);
            value.isolated_store(v);
            height.isolated_store(static_cast<int64_t>(h));
            for (int i = 0; i < kMaxHeight; ++i)
                next[i].isolated_store(nullptr);
        }
    };

    node head_;
    stm::tmtype<int64_t> size_{0};

    // Thread-local RNG for random heights
    static int random_height() {
        thread_local std::mt19937 rng(
            std::hash<std::thread::id>{}(std::this_thread::get_id()));
        int h = 1;
        while (h < kMaxHeight && (rng() & 1))
            ++h;
        return h;
    }

    // Find predecessors at each level (called inside a transaction)
    void find_preds(const K& key, node* preds[], node* succs[]) const {
        node* pred = const_cast<node*>(&head_);
        for (int level = kMaxHeight - 1; level >= 0; --level) {
            node* curr = pred->next[level].pload();
            while (curr != nullptr) {
                K ck = curr->key.pload();
                if (ck < key) {
                    pred = curr;
                    curr = curr->next[level].pload();
                } else {
                    break;
                }
            }
            preds[level] = pred;
            succs[level] = curr;
        }
    }

public:
    using key_type = K;
    using mapped_type = V;

    ordered_dict_stm() {
        head_.height.isolated_store(static_cast<int64_t>(kMaxHeight));
    }

    // ── Transactional operations (call inside update_tx/read_tx) ──────

    /// Find key within an existing transaction.
    std::optional<V> find_tx(const K& key) const {
        node* preds[kMaxHeight];
        node* succs[kMaxHeight];
        find_preds(key, preds, succs);

        node* target = succs[0];
        if (target != nullptr && target->key.pload() == key) {
            return target->value.pload();
        }
        return std::nullopt;
    }

    /// Insert or update within an existing transaction.
    /// Returns true if new key, false if updated existing.
    bool insert_tx(const K& key, const V& value) {
        node* preds[kMaxHeight];
        node* succs[kMaxHeight];
        find_preds(key, preds, succs);

        node* target = succs[0];
        if (target != nullptr && target->key.pload() == key) {
            // Update existing
            target->value.pstore(value);
            return false;
        }

        // Insert new node (tm_new logs allocation for rollback on abort)
        int h = random_height();
        auto* nn = stm::tm_new<node>(key, value, h);

        for (int i = 0; i < h; ++i) {
            nn->next[i].pstore(succs[i]);
            preds[i]->next[i].pstore(nn);
        }

        int64_t sz = size_.pload();
        size_.pstore(sz + 1);
        return true;
    }

    /// Erase within an existing transaction.
    /// Returns true if key was found and removed.
    bool erase_tx(const K& key) {
        node* preds[kMaxHeight];
        node* succs[kMaxHeight];
        find_preds(key, preds, succs);

        node* target = succs[0];
        if (target == nullptr || target->key.pload() != key)
            return false;

        int h = static_cast<int>(target->height.pload());
        for (int i = h - 1; i >= 0; --i) {
            preds[i]->next[i].pstore(target->next[i].pload());
        }

        int64_t sz = size_.pload();
        size_.pstore(sz - 1);
        // Retire via hazard eras — freed once no reader can see it.
        stm::tm_delete(target);
        return true;
    }

    // ── Standalone operations (each is its own transaction) ───────────

    /// Find key. Read-only transaction (lock-free).
    /// Captures key by value to avoid cross-thread stack access in helping.
    std::optional<V> find(const K& key) const {
        return stm::read_tx<std::optional<V>>([this, key] {
            return find_tx(key);
        });
    }

    /// Check if key exists.
    bool contains(const K& key) const {
        return find(key).has_value();
    }

    /// Insert or update. Write transaction (wait-free).
    bool insert(const K& key, const V& value) {
        return stm::update_tx<bool>([this, key, value] {
            return insert_tx(key, value);
        });
    }

    /// Erase key. Write transaction (wait-free).
    bool erase(const K& key) {
        return stm::update_tx<bool>([this, key] {
            return erase_tx(key);
        });
    }

    /// Approximate size (read transaction).
    std::size_t size() const {
        return static_cast<std::size_t>(
            stm::read_tx<int64_t>([this] { return size_.pload(); }));
    }

    bool empty() const { return size() == 0; }
};

} // namespace thetis
