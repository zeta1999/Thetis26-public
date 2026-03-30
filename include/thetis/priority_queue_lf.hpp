#pragma once

/// @file priority_queue_lf.hpp
/// @brief Lock-free concurrent priority queue based on a skip list.
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// A priority queue needs insert(key, value) and delete_min().
/// We use a skip list sorted by key (ascending), so the minimum
/// is always the leftmost unmarked node after the head sentinel.
///
/// insert(key, value):
///   find_predecessors locates the insertion point at each level
///   (physically unlinking marked nodes along the way). CAS at
///   level 0 is the linearization point.
///
/// delete_min():
///   Walk level 0 from head. Skip marked (deleted) nodes. Try to
///   CAS-mark the first unmarked node's next[0] pointer. On
///   success, mark higher levels and return the key/value.
///
/// peek_min():
///   Walk level 0, skip marked nodes, return first unmarked node.
///   Wait-free (no CAS, no contention).
///
/// ── Avoiding head-contention livelock ─────────────────────────────
///
/// delete_min() creates extreme contention at the list head —
/// all threads compete to delete the leftmost node. Standard
/// skip list implementations use `goto retry` from the TOP level
/// on any CAS failure during physical unlinking. This causes
/// livelock because:
///   1. Thread I does find_predecessors, reaching level 0
///   2. Thread D (delete_min) marks a node at the head
///   3. Thread I's CAS-unlink at level 0 fails → goto retry
///   4. Restart from level 15, redo O(N) work at each level
///   5. By the time we reach level 0, another delete_min happened
///   6. Infinite loop
///
/// Solution: LOCAL retries instead of TOP-level restarts.
/// On CAS failure, we just re-read pred->next[level] and retry
/// at the SAME level. If pred itself is deleted, we fall back to
/// head_sentinel_ at the CURRENT level (not the top).
///
/// This guarantees collective progress: each CAS (whether ours
/// succeeds or a concurrent thread's) physically unlinks one
/// marked node. With a finite list, the loop terminates.
///
/// ── Why a skip list (not a binary heap)? ──────────────────────────
///
/// A binary heap (std::priority_queue) is 4x faster sequentially
/// (47 vs 12 M ops/s on Apple M-series) because of contiguous array
/// layout and zero atomic overhead. However, a binary heap cannot
/// be made lock-free: sift-up/sift-down touch O(log N) positions
/// that would all need atomic coordination.
///
/// Skip lists are the standard choice for concurrent PQs because:
///   - Insert linearizes at a single CAS (level-0 link).
///   - Delete linearizes at a single CAS (level-0 mark).
///   - Higher-level links are best-effort (don't affect correctness).
///   - O(log N) expected time with simple randomized heights.
///
/// The "freedom tax" (skip list vs heap) only pays off at high
/// thread counts (16+) where the mutex serializes all operations.
///
/// ── Measurements (Apple Silicon, 8-core, Release) ────────────────
///
///   Lock-based (binary heap):  seq=47 M ops/s   4p4c=11 M ops/s
///   Lock-free  (skip list):    seq=12 M ops/s   4p4c= 8 M ops/s
///   Wait-free  (skip list):    seq=12 M ops/s   4p4c=10 M ops/s
///
///   Adversarial delete_min (1 victim + 3 aggressors, under TSAN):
///     LF max/median = 28.4x
///     WF max/median =  4.8x  (5.9x better worst-case fairness)
///
/// ── Memory management ────────────────────────────────────────────
///
/// Nodes are heap-allocated and never freed (no reclamation).
///
/// References:
/// - N. Shavit and I. Lotan, "Skiplist-Based Concurrent Priority
///   Queues," IPDPS 2000.
/// - I. Linden and B. Jonsson, "A Skiplist-Based Concurrent Priority
///   Queue with Minimal Memory Contention," OPODIS 2013.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>
#include <utility>

namespace thetis {

template <typename K, typename V>
class priority_queue_lf {
protected:
    static constexpr int kMaxHeight = 16;

    struct node {
        K                       key{};
        V                       value{};
        int                     height{1};
        std::atomic<node*>      next[kMaxHeight];

        node() = default;
        node(K k, V v, int h) : key(std::move(k)), value(std::move(v)), height(h) {
            for (int i = 0; i < kMaxHeight; ++i)
                next[i].store(nullptr, std::memory_order_relaxed);
        }
    };

    using entry = std::pair<K, V>;

    // --- Marked-pointer helpers ---
    static node* get_unmarked(node* p) noexcept {
        return reinterpret_cast<node*>(reinterpret_cast<std::uintptr_t>(p) & ~std::uintptr_t{1});
    }
    static node* get_marked(node* p) noexcept {
        return reinterpret_cast<node*>(reinterpret_cast<std::uintptr_t>(p) | std::uintptr_t{1});
    }
    static bool is_marked(node* p) noexcept {
        return (reinterpret_cast<std::uintptr_t>(p) & 1) != 0;
    }

    // --- Random height ---
    static int random_height() noexcept {
        thread_local std::uint64_t state = [] {
            auto tid = std::hash<std::thread::id>{}(std::this_thread::get_id());
            std::uint64_t s = tid ^ reinterpret_cast<std::uintptr_t>(&state);
            return s ? s : 1;
        }();
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;

        int h = 1;
        std::uint64_t bits = state;
        while (h < kMaxHeight && (bits & 1)) {
            ++h;
            bits >>= 1;
        }
        return h;
    }

    /// Find predecessors and successors at each level.
    ///
    /// Physically unlinks marked nodes via CAS. On CAS failure,
    /// retries at the SAME level (re-reads pred->next). If pred
    /// itself is deleted (pred->next[level] is marked), falls back
    /// to head_sentinel_ at the current level.
    ///
    /// This avoids the standard `goto retry` from the top level,
    /// which livelocks under heavy head-deletion contention from
    /// concurrent delete_min().
    ///
    /// Post-condition: preds[i]->next[i] == succs[i] at the
    /// instant they were read (subject to concurrent modification).
    void find_predecessors(const K& key, node* preds[], node* succs[]) {
        node* pred = &head_sentinel_;
        for (int level = kMaxHeight - 1; level >= 0; --level) {
            node* curr = pred->next[level].load(std::memory_order_acquire);
            while (true) {
                if (is_marked(curr)) {
                    // pred is being deleted — fall back to head at this level.
                    pred = &head_sentinel_;
                    curr = pred->next[level].load(std::memory_order_acquire);
                    continue;
                }
                if (!curr) {
                    preds[level] = pred;
                    succs[level] = nullptr;
                    break;
                }
                node* succ = curr->next[level].load(std::memory_order_acquire);
                if (is_marked(succ)) {
                    // curr is logically deleted at this level. Physically unlink.
                    node* expected = curr;
                    if (pred->next[level].compare_exchange_strong(
                            expected, get_unmarked(succ),
                            std::memory_order_release, std::memory_order_relaxed)) {
                        // Unlinked curr. Continue with next node.
                        curr = get_unmarked(succ);
                    } else {
                        // CAS failed — re-read with acquire for happens-before.
                        curr = pred->next[level].load(std::memory_order_acquire);
                    }
                    continue;
                }
                if (curr->key < key) {
                    pred = curr;
                    curr = succ;
                    continue;
                }
                preds[level] = pred;
                succs[level] = curr;
                break;
            }
        }
    }

    node                     head_sentinel_;
    std::atomic<std::size_t> size_{0};

public:
    using key_type = K;
    using mapped_type = V;

    priority_queue_lf() noexcept {
        head_sentinel_.height = kMaxHeight;
        for (int i = 0; i < kMaxHeight; ++i)
            head_sentinel_.next[i].store(nullptr, std::memory_order_relaxed);
    }

    /// Lock-free insert.
    void insert(const K& key, const V& value) {
        int height = random_height();
        node* new_node = new node(key, value, height);

        node* preds[kMaxHeight];
        node* succs[kMaxHeight];

        while (true) {
            find_predecessors(key, preds, succs);

            // Wire new_node's forward pointers.
            for (int i = 0; i < height; ++i)
                new_node->next[i].store(succs[i], std::memory_order_relaxed);

            // CAS into level 0 — linearization point.
            // find_predecessors guarantees preds[0]->next[0] == succs[0]
            // at the instant it returned (may have changed since).
            node* expected = succs[0];
            if (!preds[0]->next[0].compare_exchange_strong(
                    expected, new_node,
                    std::memory_order_release, std::memory_order_relaxed)) {
                continue;
            }
            size_.fetch_add(1, std::memory_order_relaxed);

            // Link higher levels bottom-up (best-effort).
            for (int i = 1; i < height; ++i) {
                while (true) {
                    // If new_node was already deleted, stop linking.
                    if (is_marked(new_node->next[i].load(std::memory_order_acquire)))
                        goto done;

                    find_predecessors(key, preds, succs);
                    new_node->next[i].store(succs[i], std::memory_order_relaxed);

                    node* exp = succs[i];
                    if (preds[i]->next[i].compare_exchange_strong(
                            exp, new_node,
                            std::memory_order_release, std::memory_order_relaxed)) {
                        break;
                    }
                }
            }
        done:
            return;
        }
    }

    /// Lock-free delete_min.
    std::optional<entry> delete_min() {
        for (;;) {
            node* curr = get_unmarked(
                head_sentinel_.next[0].load(std::memory_order_acquire));

            while (curr) {
                node* succ = curr->next[0].load(std::memory_order_acquire);

                if (is_marked(succ)) {
                    // Already deleted — try to help unlink from head, then advance.
                    node* expected = curr;
                    head_sentinel_.next[0].compare_exchange_strong(
                        expected, get_unmarked(succ),
                        std::memory_order_release, std::memory_order_relaxed);
                    curr = get_unmarked(succ);
                    continue;
                }

                // Try to logically delete curr.
                if (curr->next[0].compare_exchange_strong(
                        succ, get_marked(succ),
                        std::memory_order_release, std::memory_order_relaxed)) {
                    size_.fetch_sub(1, std::memory_order_relaxed);

                    // Mark higher levels for cooperative cleanup.
                    for (int i = curr->height - 1; i >= 1; --i) {
                        node* s = curr->next[i].load(std::memory_order_acquire);
                        while (!is_marked(s)) {
                            curr->next[i].compare_exchange_weak(
                                s, get_marked(s),
                                std::memory_order_release,
                                std::memory_order_relaxed);
                        }
                    }

                    // Help unlink from head if possible.
                    node* exp = curr;
                    head_sentinel_.next[0].compare_exchange_strong(
                        exp, get_unmarked(curr->next[0].load(std::memory_order_acquire)),
                        std::memory_order_release, std::memory_order_relaxed);

                    return entry{curr->key, curr->value};
                }
                // CAS failed — retry this node (succ was updated).
                continue;
            }

            return std::nullopt;
        }
    }

    /// Wait-free peek_min.
    std::optional<entry> peek_min() const {
        node* curr = get_unmarked(
            head_sentinel_.next[0].load(std::memory_order_acquire));
        while (curr) {
            node* succ = curr->next[0].load(std::memory_order_acquire);
            if (!is_marked(succ))
                return entry{curr->key, curr->value};
            curr = get_unmarked(succ);
        }
        return std::nullopt;
    }

    std::size_t size() const {
        return size_.load(std::memory_order_acquire);
    }

    bool empty() const { return size() == 0; }
};

} // namespace thetis
