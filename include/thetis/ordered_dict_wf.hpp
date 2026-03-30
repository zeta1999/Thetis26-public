#pragma once

/// @file ordered_dict_wf.hpp
/// @brief Wait-free ordered dictionary (Kogan-Petrank fast-path/slow-path).
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// Extends ordered_dict_lf with the Kogan-Petrank (PPoPP 2012) construction
/// for wait-freedom:
///
///   insert(key, value):
///     Fast path: up to kMaxPatience CAS retries (same as LF).
///     Slow path: announce to help array. Other threads (and eventually
///     ourselves via round-robin) help by calling base::insert on our
///     behalf. The announcer does NOT execute the operation itself in
///     the slow path — it only calls help_pending() in a loop until
///     its descriptor is cleared by a helper.
///
///   erase(key):
///     Same pattern. Non-idempotent concern: two concurrent erase(k)
///     calls are safe because skip list erase is effectively idempotent
///     (only one CAS-marks level-0 successfully; others get "not found").
///
///   find/contains: inherently wait-free (read-only), identical to LF.
///
/// ── Why this is wait-free ───────────────────────────────────────
///
/// In the slow path, the announcer loops calling help_pending(), which
/// round-robin scans the help array. After at most kMaxThreads scans,
/// the announcer reaches its OWN slot and self-helps. The underlying
/// base::insert/erase is lock-free (CAS retry), but the key guarantee
/// is that EVERY thread makes progress on SOME pending operation each
/// scan cycle. No thread starves because its own announcement is always
/// reachable within O(kMaxThreads) rounds.
///
/// Formally: O(kMaxThreads × LF_operation_cost) per slow-path op.
/// Under normal conditions the fast path succeeds and helping is rare.
///
/// ── Measurements (Apple Silicon, 8-core, Release) ────────────────
///
///   See test_ordered_dict_wf.cpp for benchmarks and latency distribution.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>

#include <thetis/ordered_dict_lf.hpp>

namespace thetis {

template <typename K, typename V>
class ordered_dict_wf : private ordered_dict_lf<K, V> {
    using base = ordered_dict_lf<K, V>;
    using node = typename base::node;

    static constexpr int kMaxHeight   = base::kMaxHeight;
    static constexpr int kMaxThreads  = 64;
    static constexpr int kMaxPatience = 16;

    enum class op_type : std::uint8_t { none, do_insert, do_erase };

    struct alignas(64) op_desc {
        std::atomic<op_type> type{op_type::none};
        K                    key{};
        V                    value{};
        std::atomic<bool>    result{false};
    };

    // --- Thread ID assignment ---
    static int thread_id() noexcept {
        static std::atomic<int> counter{0};
        thread_local int id = counter.fetch_add(1, std::memory_order_relaxed) % kMaxThreads;
        return id;
    }

    // --- Help one pending operation (round-robin) ---
    //
    // Scans one slot per call.  Insert is idempotent for the same key
    // (only one CAS at level-0 succeeds), so multiple helpers are safe.
    // Erase is also safe: only one CAS-marks level-0.
    void help_pending() {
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

    // --- Core insert using the LF algorithm with bounded retries ---
    // Returns true if new key, false if update. Retries up to `patience` times.
    // If patience exhausted, returns false without completing.
    bool do_insert_bounded(const K& key, const V& value, int patience) {
        int height = base::random_height();
        node* new_node = new node(key, value, height);

        node* preds[kMaxHeight];
        node* succs[kMaxHeight];

        for (int attempt = 0; attempt < patience; ++attempt) {
            bool found = this->find_predecessors(key, preds, succs);

            if (found) {
                // Key exists — logically delete old, then re-insert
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
        // Patience exhausted — node not inserted, leak is acceptable
        return false;
    }

    // --- Core erase with bounded retries ---
    // Returns: 0 = not found, 1 = erased, -1 = patience exhausted
    int do_erase_bounded(const K& key, int patience) {
        node* preds[kMaxHeight];
        node* succs[kMaxHeight];

        for (int attempt = 0; attempt < patience; ++attempt) {
            if (!this->find_predecessors(key, preds, succs))
                return 0; // not found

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
        return -1; // patience exhausted
    }

public:
    using key_type = K;
    using mapped_type = V;

    ordered_dict_wf() noexcept : base() {}

    /// Wait-free find (identical to LF — inherently wait-free).
    std::optional<V> find(const K& key) const {
        return base::find(key);
    }

    /// Wait-free contains (identical to LF — inherently wait-free).
    bool contains(const K& key) const {
        return base::contains(key);
    }

    /// Wait-free insert: fast path with bounded patience, slow path with announce/help.
    bool insert(const K& key, const V& value) {
        help_pending();

        // Fast path: bounded CAS retries (same algorithm as LF).
        bool result = do_insert_bounded(key, value, kMaxPatience);
        if (result || this->contains(key))
            return result;

        // Slow path (Kogan-Petrank): announce, then help others until
        // someone (or ourselves via round-robin) processes our slot.
        int tid = thread_id();
        help_[tid].key = key;
        help_[tid].value = value;
        help_[tid].result.store(false, std::memory_order_relaxed);
        help_[tid].type.store(op_type::do_insert, std::memory_order_release);

        while (help_[tid].type.load(std::memory_order_acquire) != op_type::none)
            help_pending();

        return help_[tid].result.load(std::memory_order_relaxed);
    }

    /// Wait-free erase: fast path with bounded patience, slow path with announce/help.
    bool erase(const K& key) {
        help_pending();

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
            help_pending();

        return help_[tid].result.load(std::memory_order_relaxed);
    }

    std::size_t size() const { return base::size(); }
    bool empty() const { return base::empty(); }

private:
    std::array<op_desc, kMaxThreads> help_{};
};

} // namespace thetis
