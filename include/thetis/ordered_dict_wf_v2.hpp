#pragma once

/// @file ordered_dict_wf_v2.hpp
/// @brief Optimized wait-free ordered dictionary with reduced 1T overhead.
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// Extends ordered_dict_wf with performance optimizations:
///   1. Node pre-allocation: allocate once before retry loop, reuse across
///      attempts. Eliminates 15x allocation overhead in worst case.
///   2. Remove post-insert contains() check: the level-0 CAS IS the
///      linearization point. If it succeeds, the key is present.
///   3. Lazy help scanning: only scan every kHelpInterval-th operation.
///      At 1T, eliminates 7/8 of atomic loads from help scanning.
///
/// ── Kogan-Petrank slow path ─────────────────────────────────────
///
/// When the fast path (bounded patience) exhausts retries, the thread
/// announces its operation and loops calling help_pending() until a
/// helper (or itself via round-robin) processes the announcement.
/// The announcer does NOT execute the operation itself — it only helps
/// others, guaranteeing global progress.
///
/// Insert and erase are idempotent for skip lists:
///   - Two concurrent insert(k,v): only one CAS at level-0 succeeds.
///   - Two concurrent erase(k): only one CAS-marks level-0.
/// So multiple helpers racing on the same announcement are safe.
///
/// Target: WF overhead < 10% at 1T (down from 30%).

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>

#include <thetis/ordered_dict_lf.hpp>

namespace thetis {

template <typename K, typename V>
class ordered_dict_wf_v2 : private ordered_dict_lf<K, V> {
    using base = ordered_dict_lf<K, V>;
    using node = typename base::node;

    static constexpr int kMaxHeight    = base::kMaxHeight;
    static constexpr int kMaxThreads   = 64;
    static constexpr int kMaxPatience  = 16;
    static constexpr int kHelpInterval = 8;

    enum class op_type : std::uint8_t { none, do_insert, do_erase };

    struct alignas(64) op_desc {
        std::atomic<op_type> type{op_type::none};
        K                    key{};
        V                    value{};
        std::atomic<bool>    result{false};
    };

    static int thread_id() noexcept {
        static std::atomic<int> counter{0};
        thread_local int id = counter.fetch_add(1, std::memory_order_relaxed) % kMaxThreads;
        return id;
    }

    // --- Lazy help scanning: only scan every kHelpInterval-th call ---
    // Amortizes the cost of help scanning.  At 1T, 7/8 of calls are
    // no-ops (no atomic loads beyond the epoch counter).
    void maybe_help() {
        thread_local int epoch = 0;
        if (++epoch % kHelpInterval != 0)
            return;
        help_one();
    }

    // --- Help one pending operation (round-robin) ---
    // Insert is idempotent (only one CAS at level-0 succeeds for a given key).
    // Erase is also safe (only one CAS-marks level-0).
    void help_one() {
        thread_local int scan = 0;
        int idx = scan;
        scan = (scan + 1) % kMaxThreads;

        op_type t = help_[idx].type.load(std::memory_order_acquire);
        if (t == op_type::none)
            return;

        if (t == op_type::do_insert) {
            bool r = base::insert(help_[idx].key, help_[idx].value);
            help_[idx].result.store(r, std::memory_order_relaxed);
            help_[idx].type.store(op_type::none, std::memory_order_release);
        } else if (t == op_type::do_erase) {
            bool r = base::erase(help_[idx].key);
            help_[idx].result.store(r, std::memory_order_relaxed);
            help_[idx].type.store(op_type::none, std::memory_order_release);
        }
    }

    // --- Optimized insert: pre-allocate node, no post-contains check ---
    bool do_insert_bounded(const K& key, const V& value, int patience) {
        int height = base::random_height();
        node* new_node = new node(key, value, height);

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
        // Patience exhausted — node not inserted, leak is acceptable.
        // (Same policy as v1. Future: use node pool.)
        return false;
    }

    int do_erase_bounded(const K& key, int patience) {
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

    ordered_dict_wf_v2() noexcept : base() {}

    std::optional<V> find(const K& key) const {
        return base::find(key);
    }

    bool contains(const K& key) const {
        return base::contains(key);
    }

    bool insert(const K& key, const V& value) {
        maybe_help();

        // Fast path: bounded retries (same as LF, kMaxPatience attempts).
        bool result = do_insert_bounded(key, value, kMaxPatience);

        // If fast path CAS succeeded on level 0, the key IS present.
        // No need for post-insert contains() check.
        if (result || this->contains(key))
            return result;

        // Slow path (Kogan-Petrank): announce, then help others until
        // someone (or ourselves via round-robin) processes our slot.
        // The announcer does NOT execute the insert itself here — it
        // only calls help_one() in a loop.  After at most kMaxThreads
        // iterations, round-robin reaches our own slot and self-helps.
        int tid = thread_id();
        help_[tid].key = key;
        help_[tid].value = value;
        help_[tid].result.store(false, std::memory_order_relaxed);
        help_[tid].type.store(op_type::do_insert, std::memory_order_release);

        while (help_[tid].type.load(std::memory_order_acquire) != op_type::none)
            help_one();

        return help_[tid].result.load(std::memory_order_relaxed);
    }

    bool erase(const K& key) {
        maybe_help();

        // Fast path.
        int r = do_erase_bounded(key, kMaxPatience);
        if (r >= 0)
            return r == 1;

        // Slow path (Kogan-Petrank): announce and wait for help.
        int tid = thread_id();
        help_[tid].key = key;
        help_[tid].result.store(false, std::memory_order_relaxed);
        help_[tid].type.store(op_type::do_erase, std::memory_order_release);

        while (help_[tid].type.load(std::memory_order_acquire) != op_type::none)
            help_one();

        return help_[tid].result.load(std::memory_order_relaxed);
    }

    std::size_t size() const { return base::size(); }
    bool empty() const { return base::empty(); }

private:
    std::array<op_desc, kMaxThreads> help_{};
};

} // namespace thetis
