#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>

namespace thetis {

/// Lock-free ordered dictionary based on Fraser/Harris skip list.
///
/// Marked-pointer technique: the LSB of each next pointer encodes a logical
/// deletion flag. Physical removal happens cooperatively during traversal.
///
/// find() and contains() are wait-free (read-only level-0 walk, no CAS).
/// insert() and erase() are lock-free (bounded by contention, not starvation-free).
///
/// Nodes are never freed (no reclamation) — pointers remain valid forever, no ABA.
///
/// @tparam K   Key type (must be less-than comparable).
/// @tparam V   Value type.
template <typename K, typename V>
class ordered_dict_lf {
protected:
    static constexpr int kMaxHeight = 16;

    struct node {
        K                       key{};
        V                       value{};
        int                     height{1};
        std::atomic<node*>      next[kMaxHeight]{};

        node() = default;
        node(K k, V v, int h) : key(std::move(k)), value(std::move(v)), height(h) {
            for (int i = 0; i < kMaxHeight; ++i)
                next[i].store(nullptr, std::memory_order_relaxed);
        }
    };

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

    // --- Random height (thread-local xorshift64, geometric p=0.5) ---
    static int random_height() noexcept {
        thread_local std::uint64_t state = [] {
            // Seed from thread id hash + address entropy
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

    /// Top-down traversal finding predecessors and successors at each level.
    /// Cooperatively unlinks marked (logically deleted) nodes via CAS.
    /// Returns true if key was found unmarked at level 0.
    bool find_predecessors(const K& key, node* preds[], node* succs[]) {
    retry:
        node* pred = &head_sentinel_;
        for (int level = kMaxHeight - 1; level >= 0; --level) {
            node* curr = get_unmarked(pred->next[level].load(std::memory_order_acquire));
            while (true) {
                if (!curr) {
                    // End of list at this level
                    preds[level] = pred;
                    succs[level] = nullptr;
                    break;
                }
                node* succ = curr->next[level].load(std::memory_order_acquire);
                if (is_marked(succ)) {
                    // curr is logically deleted — try to unlink it
                    node* expected = curr;
                    if (!pred->next[level].compare_exchange_strong(
                            expected, get_unmarked(succ),
                            std::memory_order_release, std::memory_order_relaxed)) {
                        goto retry;
                    }
                    curr = get_unmarked(succ);
                    continue;
                }
                if (curr->key < key) {
                    pred = curr;
                    curr = get_unmarked(succ);
                    continue;
                }
                // curr->key >= key
                preds[level] = pred;
                succs[level] = curr;
                break;
            }
        }
        return succs[0] && succs[0]->key == key;
    }

public:
    using key_type = K;
    using mapped_type = V;

    ordered_dict_lf() noexcept {
        head_sentinel_.height = kMaxHeight;
        for (int i = 0; i < kMaxHeight; ++i)
            head_sentinel_.next[i].store(nullptr, std::memory_order_relaxed);
    }

    /// Wait-free find: top-down traversal, skip marked nodes, no CAS.
    std::optional<V> find(const K& key) const {
        const node* pred = &head_sentinel_;
        for (int level = kMaxHeight - 1; level >= 0; --level) {
            node* curr = get_unmarked(pred->next[level].load(std::memory_order_acquire));
            while (curr) {
                node* succ = curr->next[level].load(std::memory_order_acquire);
                if (is_marked(succ)) {
                    curr = get_unmarked(succ);
                    continue;
                }
                if (curr->key < key) {
                    pred = curr;
                    curr = get_unmarked(succ);
                    continue;
                }
                if (curr->key == key && level == 0) {
                    return curr->value;
                }
                break; // curr->key >= key, drop down
            }
        }
        return std::nullopt;
    }

    /// Wait-free contains: delegates to find.
    bool contains(const K& key) const {
        return find(key).has_value();
    }

    /// Lock-free insert or update.
    /// Returns true if a new key was inserted, false if an existing key was updated.
    bool insert(const K& key, const V& value) {
        int height = random_height();
        node* new_node = new node(key, value, height);

        node* preds[kMaxHeight];
        node* succs[kMaxHeight];

        while (true) {
            bool found = find_predecessors(key, preds, succs);

            if (found) {
                // Key exists — logically delete old node, then re-insert with new value
                node* existing = succs[0];
                // Mark top-down (level 0 last)
                for (int i = existing->height - 1; i >= 1; --i) {
                    node* s = existing->next[i].load(std::memory_order_acquire);
                    while (!is_marked(s)) {
                        existing->next[i].compare_exchange_weak(
                            s, get_marked(s),
                            std::memory_order_release, std::memory_order_relaxed);
                    }
                }
                // Mark level 0
                node* s0 = existing->next[0].load(std::memory_order_acquire);
                while (!is_marked(s0)) {
                    if (existing->next[0].compare_exchange_strong(
                            s0, get_marked(s0),
                            std::memory_order_release, std::memory_order_relaxed)) {
                        size_.fetch_sub(1, std::memory_order_relaxed);
                        break;
                    }
                }
                // Trigger cleanup then retry insert
                find_predecessors(key, preds, succs);
            }

            // Wire new_node's forward pointers
            for (int i = 0; i < height; ++i)
                new_node->next[i].store(succs[i], std::memory_order_relaxed);

            // CAS into level 0 — linearization point
            node* expected = succs[0];
            if (!preds[0]->next[0].compare_exchange_strong(
                    expected, new_node,
                    std::memory_order_release, std::memory_order_relaxed)) {
                continue; // Retry from find_predecessors
            }
            size_.fetch_add(1, std::memory_order_relaxed);

            // Link higher levels bottom-up (best-effort)
            for (int i = 1; i < height; ++i) {
                while (true) {
                    // Check if our node was concurrently deleted
                    if (is_marked(new_node->next[i].load(std::memory_order_acquire)))
                        goto done;

                    node* exp = succs[i];
                    if (preds[i]->next[i].compare_exchange_strong(
                            exp, new_node,
                            std::memory_order_release, std::memory_order_relaxed)) {
                        break;
                    }
                    // Predecessors changed — re-find and retry this level
                    find_predecessors(key, preds, succs);
                    // Update new_node's forward pointer for this level
                    node* desired_next = succs[i];
                    new_node->next[i].store(desired_next, std::memory_order_relaxed);
                }
            }
        done:
            return !found;
        }
    }

    /// Lock-free erase.
    /// Returns true if this thread performed the deletion.
    bool erase(const K& key) {
        node* preds[kMaxHeight];
        node* succs[kMaxHeight];

        if (!find_predecessors(key, preds, succs))
            return false;

        node* victim = succs[0];

        // Mark higher levels top-down (not the linearization point)
        for (int i = victim->height - 1; i >= 1; --i) {
            node* s = victim->next[i].load(std::memory_order_acquire);
            while (!is_marked(s)) {
                victim->next[i].compare_exchange_weak(
                    s, get_marked(s),
                    std::memory_order_release, std::memory_order_relaxed);
            }
        }

        // Mark level 0 — linearization point
        node* s0 = victim->next[0].load(std::memory_order_acquire);
        while (true) {
            if (is_marked(s0))
                return false; // Another thread already deleted it
            if (victim->next[0].compare_exchange_strong(
                    s0, get_marked(s0),
                    std::memory_order_release, std::memory_order_relaxed)) {
                size_.fetch_sub(1, std::memory_order_relaxed);
                // Attempt physical removal
                find_predecessors(key, preds, succs);
                return true;
            }
        }
    }

    std::size_t size() const {
        return size_.load(std::memory_order_acquire);
    }

    bool empty() const { return size() == 0; }

protected:
    node                     head_sentinel_;
    std::atomic<std::size_t> size_{0};
};

} // namespace thetis
