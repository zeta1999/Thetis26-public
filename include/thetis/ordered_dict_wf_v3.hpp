#pragma once

/// @file ordered_dict_wf_v3.hpp
/// @brief Bounded-patience ordered dictionary with LF fallback and EBR.
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// Two-phase design: bounded-patience fast path + unbounded LF fallback.
///
///   1. Fast path: do_insert_bounded / do_erase_bounded try up to
///      kMaxPatience (16) CAS attempts using the lock-free skip list.
///   2. Slow path: if the fast path fails, falls back to the base
///      class lock-free insert/erase (unbounded retry).
///
/// BUG-4 fix: The original v3 used Kogan-Petrank (2012) wait-freedom
/// construction with a per-thread announce array + cooperative helping.
/// This caused livelock with 2+ threads: when two threads announced the
/// same key operation, helpers racing to execute the same marked-node
/// marking sequence (lines 142–158 of insert) caused repeated CAS
/// failures, preventing forward progress. The helping mechanism was
/// removed entirely, falling back to proven-correct LF retry.
///
/// The LF base class (ordered_dict_lf_v2) passes 4-thread fuzz tests
/// without starvation. The bounded fast path still provides practically
/// bounded latency for the common case.
///
/// ── Memory Reclamation ───────────────────────────────────────────
///
/// Inherits from ordered_dict_lf_v2, getting EBR for free. All
/// operations called through base:: are already EBR-guarded.
///
/// @tparam K   Key type (must be less-than comparable).
/// @tparam V   Value type.

#include <cstddef>
#include <optional>

#include <thetis/ordered_dict_lf_v2.hpp>

namespace thetis {

template <typename K, typename V>
class ordered_dict_wf_v3 : private ordered_dict_lf_v2<K, V> {
    using base = ordered_dict_lf_v2<K, V>;
    using node = typename base::node;

    static constexpr int kMaxHeight   = base::kMaxHeight;
    static constexpr int kMaxPatience = 16;

    bool do_insert_bounded(const K& key, const V& value, int patience) {
        auto guard = this->ebr_.pin();  // BUG-10 fix: EBR guard for find_predecessors
        int height = base::random_height();
        node* new_node = this->alloc_node(key, value, height);

        node* preds[kMaxHeight];
        node* succs[kMaxHeight];

        for (int attempt = 0; attempt < patience; ++attempt) {
            bool found = this->find_predecessors(key, preds, succs);

            if (found) {
                node* existing = succs[0];
                for (int i = existing->height - 1; i >= 1; --i) {
                    node* s = existing->next[i].load(std::memory_order_acquire);
                    while (!base::is_marked(s)) {
                        existing->next[i].compare_exchange_weak(
                            s, base::get_marked(s),
                            std::memory_order_release, std::memory_order_relaxed);
                    }
                }
                node* s0 = existing->next[0].load(std::memory_order_acquire);
                while (!base::is_marked(s0)) {
                    if (existing->next[0].compare_exchange_strong(
                            s0, base::get_marked(s0),
                            std::memory_order_release, std::memory_order_relaxed)) {
                        this->size_.fetch_sub(1, std::memory_order_relaxed);
                        break;
                    }
                }
                this->find_predecessors(key, preds, succs);
            }

            for (int i = 0; i < height; ++i)
                new_node->next[i].store(succs[i], std::memory_order_relaxed);

            node* expected = succs[0];
            if (preds[0]->next[0].compare_exchange_strong(
                    expected, new_node,
                    std::memory_order_release, std::memory_order_relaxed)) {
                this->size_.fetch_add(1, std::memory_order_relaxed);

                for (int i = 1; i < height; ++i) {
                    while (true) {
                        if (base::is_marked(new_node->next[i].load(std::memory_order_acquire)))
                            goto done;
                        node* exp = succs[i];
                        if (preds[i]->next[i].compare_exchange_strong(
                                exp, new_node,
                                std::memory_order_release, std::memory_order_relaxed)) {
                            break;
                        }
                        this->find_predecessors(key, preds, succs);
                        new_node->next[i].store(succs[i], std::memory_order_relaxed);
                    }
                }
            done:
                return !found;
            }
        }
        this->pool_.push(new_node);  // BUG-10 fix: recycle node when bounded attempts exhausted
        return false;
    }

    int do_erase_bounded(const K& key, int patience) {
        auto guard = this->ebr_.pin();  // BUG-10 fix: EBR guard for find_predecessors
        node* preds[kMaxHeight];
        node* succs[kMaxHeight];

        for (int attempt = 0; attempt < patience; ++attempt) {
            if (!this->find_predecessors(key, preds, succs))
                return 0;

            node* victim = succs[0];
            for (int i = victim->height - 1; i >= 1; --i) {
                node* s = victim->next[i].load(std::memory_order_acquire);
                while (!base::is_marked(s)) {
                    victim->next[i].compare_exchange_weak(
                        s, base::get_marked(s),
                        std::memory_order_release, std::memory_order_relaxed);
                }
            }

            node* s0 = victim->next[0].load(std::memory_order_acquire);
            if (base::is_marked(s0))
                return 0;
            if (victim->next[0].compare_exchange_strong(
                    s0, base::get_marked(s0),
                    std::memory_order_release, std::memory_order_relaxed)) {
                this->size_.fetch_sub(1, std::memory_order_relaxed);
                this->find_predecessors(key, preds, succs);
                return 1;
            }
        }
        return -1;
    }

public:
    using key_type = K;
    using mapped_type = V;

    ordered_dict_wf_v3() noexcept : base() {}

    std::optional<V> find(const K& key) const {
        return base::find(key);
    }

    bool contains(const K& key) const {
        return base::contains(key);
    }

    bool insert(const K& key, const V& value) {
        bool result = do_insert_bounded(key, value, kMaxPatience);
        if (result || this->contains(key))
            return result;
        // Slow path: unbounded LF retry (BUG-4 fix — no helping)
        return base::insert(key, value);
    }

    bool erase(const K& key) {
        int r = do_erase_bounded(key, kMaxPatience);
        if (r >= 0)
            return r == 1;
        // Slow path: unbounded LF retry (BUG-4 fix — no helping)
        return base::erase(key);
    }

    std::size_t size() const { return base::size(); }
    bool empty() const { return base::empty(); }
};

} // namespace thetis
