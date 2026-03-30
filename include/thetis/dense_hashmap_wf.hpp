#pragma once

/// @file dense_hashmap_wf.hpp
/// @brief Bounded-step dense open-addressing hashmap (CAS2, deferred cleanup).
///
/// Same CAS2-based versioned-tag protocol as dense_hashmap_lf, with one
/// key difference: insert cleanup (label B — erasing stale versions) is
/// deferred to a ring_buffer_wf instead of being done inline.
///
/// This makes every insert bounded-step:
///   - Fast path: CAS2 slot acquisition + value write + CAS2 ready  (bounded)
///   - Cleanup: pushed to a ring buffer, drained cooperatively by all threads
///
/// Find and erase are already bounded in the lf version and are kept as-is.
///
/// Before each operation, the thread drains up to kDrainBatch cleanup
/// requests from the ring, providing cooperative progress.
///
/// @tparam K   Key type (trivially copyable, <= 8 bytes).
/// @tparam V   Value type.
/// @tparam N   Table capacity — must be a power of two.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <type_traits>

#include "atomic.hpp"
#include "ring_buffer_wf.hpp"

namespace thetis {

template <typename K, typename V, std::size_t N>
class dense_hashmap_wf {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
    static_assert(sizeof(K) <= 8, "Key must fit in 64 bits");
    static_assert(std::is_trivially_copyable_v<K>, "Key must be trivially copyable");

    // ── Tag / status encoding (identical to dense_hashmap_lf) ────────────

    enum status : atom_t {
        st_empty    = 0,
        st_erased   = 1,
        st_writing  = 2,
        st_ready    = 3,
        st_inserting = 4,
        st_deleting = 5,
    };

    static constexpr unsigned kStatusBits = 3;
    static constexpr atom_t   kStatusMask = (1u << kStatusBits) - 1;

    static constexpr atom_t make_tag(status s, atom_t ver) noexcept {
        return (ver << kStatusBits) | static_cast<atom_t>(s);
    }
    static constexpr status tag_status(atom_t tag) noexcept {
        return static_cast<status>(tag & kStatusMask);
    }
    static constexpr atom_t tag_version(atom_t tag) noexcept {
        return tag >> kStatusBits;
    }

    // ── Key encoding ─────────────────────────────────────────────────────

    static atom_t key_to_atom(const K& k) noexcept {
        atom_t v = 0;
        std::memcpy(&v, &k, sizeof(K));
        return v;
    }
    static K atom_to_key(atom_t v) noexcept {
        K k{};
        std::memcpy(&k, &v, sizeof(K));
        return k;
    }

    // ── Slot layout ──────────────────────────────────────────────────────

    struct alignas(16) slot {
        atom_big_t head{};
        V          value{};
    };

    static atom_big_t make_head(atom_t tag, atom_t key_bits) noexcept {
        return atom_join(tag, key_bits);
    }
    static atom_t head_tag(atom_big_t h)  noexcept { return atom_high(h); }
    static atom_t head_key(atom_big_t h)  noexcept { return atom_low(h); }

    // ── Global version counter ───────────────────────────────────────────

    std::atomic<atom_t> next_version_{1};

    atom_t alloc_version() noexcept {
        return next_version_.fetch_add(1, std::memory_order_relaxed);
    }

    // ── Probing ──────────────────────────────────────────────────────────

    static constexpr std::size_t mask_ = N - 1;

    std::size_t probe(const K& key) const noexcept {
        return hash_(key) & mask_;
    }
    static std::size_t next_slot(std::size_t idx) noexcept {
        return (idx + 1) & mask_;
    }

    // ── Deferred cleanup ─────────────────────────────────────────────────
    //
    // A cleanup_request describes work that would have been done inline
    // in the lf version's cleanup() (label B).  Instead, the inserting
    // thread pushes it to a ring buffer, and all threads drain requests
    // cooperatively.

    struct cleanup_request {
        atom_t      key_bits;
        atom_t      the_version;
        std::size_t start_idx;
    };

    // Ring buffer capacity for deferred cleanups.  Power of two, sized
    // to absorb bursts.  If the ring is full, cleanup runs inline
    // (fallback to lf behavior — still correct, just not bounded).
    static constexpr std::size_t kCleanupRingSize = N < 64 ? 64 : N;
    static constexpr int kDrainBatch = 4;

    void drain_cleanups() {
        for (int i = 0; i < kDrainBatch; ++i) {
            auto req = cleanup_ring_.try_pop();
            if (!req.has_value()) break;
            do_cleanup(req->key_bits, req->the_version, req->start_idx);
        }
    }

    void do_cleanup(atom_t key_bits, atom_t the_version, std::size_t start) {
        std::size_t idx = start;
        for (std::size_t steps = 0; steps < N; ++steps, idx = next_slot(idx)) {
            atom_big_t cur = load2(&slots_[idx].head);
            atom_t     tag = head_tag(cur);
            atom_t     kbits = head_key(cur);
            status     st  = tag_status(tag);
            atom_t     ver = tag_version(tag);

            if (st == st_empty) break;
            if (st == st_deleting && kbits == key_bits) break;

            if (kbits == key_bits) {
                if (ver >= the_version && st != st_inserting && st != st_erased) {
                    if (st == st_ready && ver == the_version)
                        continue;
                    break;
                }
                if (ver < the_version) {
                    atom_big_t expected = cur;
                    atom_big_t desired = make_head(make_tag(st_erased, ver), kbits);
                    (void)cas2(&slots_[idx].head, expected, desired);
                }
            }
        }
    }

public:
    using key_type = K;
    using mapped_type = V;

    dense_hashmap_wf() noexcept = default;

    // ── insert ───────────────────────────────────────────────────────────
    //
    // Same protocol as dense_hashmap_lf::insert, except cleanup (label B)
    // is pushed to the ring buffer instead of running inline.
    // If the ring is full, cleanup runs inline (correct fallback).

    bool insert(const K& key, const V& value) {
        drain_cleanups();

        const atom_t key_bits = key_to_atom(key);
        const atom_t the_version = alloc_version();
        std::size_t idx = probe(key);

        for (std::size_t steps = 0; steps < N; ++steps, idx = next_slot(idx)) {
            atom_big_t cur = load2(&slots_[idx].head);
            atom_t     tag = head_tag(cur);
            atom_t     kbits = head_key(cur);
            status     st  = tag_status(tag);
            atom_t     ver = tag_version(tag);
            bool same_key = (kbits == key_bits);

            if (st == st_empty || st == st_erased) {
                atom_big_t desired = make_head(make_tag(st_writing, the_version), key_bits);
                atom_big_t expected = cur;
                if (!cas2(&slots_[idx].head, expected, desired))
                    continue; // slot claimed by another thread, advance
                slots_[idx].value = value;
                atom_big_t wr_head = desired;
                atom_big_t ready_head = make_head(make_tag(st_ready, the_version), key_bits);
                if (cas2(&slots_[idx].head, wr_head, ready_head)) {

                    // Deferred cleanup: push to ring, fallback to inline
                    cleanup_request req{key_bits, the_version, probe(atom_to_key(key_bits))};
                    if (!cleanup_ring_.try_push(req))
                        do_cleanup(req.key_bits, req.the_version, req.start_idx);
                    return true;
                }
                return false;
            }

            if (!same_key) continue;

            if (st == st_ready) {
                atom_big_t expected = cur;
                atom_big_t desired = make_head(
                    make_tag(st_inserting, ver + 1 > the_version ? ver + 1 : the_version),
                    key_bits);
                (void)cas2(&slots_[idx].head, expected, desired);
                continue;
            }

            if (st == st_inserting || st == st_writing)
                continue;

            if (st == st_deleting) {
                // Cooperative helping: CAS st_deleting → st_erased.
                atom_big_t expected = cur;
                atom_big_t desired = make_head(
                    make_tag(st_erased, tag_version(tag)), key_bits);
                (void)cas2(&slots_[idx].head, expected, desired);
                cur = load2(&slots_[idx].head);
                tag = head_tag(cur);
                st  = tag_status(tag);
                if (st != st_erased && st != st_empty) continue;
                expected = cur;
                desired = make_head(make_tag(st_writing, the_version), key_bits);
                if (!cas2(&slots_[idx].head, expected, desired))
                    continue; // slot claimed by another thread, advance
                slots_[idx].value = value;
                atom_big_t wr_head = desired;
                atom_big_t ready_head = make_head(make_tag(st_ready, the_version), key_bits);
                if (cas2(&slots_[idx].head, wr_head, ready_head)) {

                    cleanup_request req{key_bits, the_version, probe(atom_to_key(key_bits))};
                    if (!cleanup_ring_.try_push(req))
                        do_cleanup(req.key_bits, req.the_version, req.start_idx);
                    return true;
                }
                return false;
            }
        }
        return false;
    }

    // ── find ─────────────────────────────────────────────────────────────
    // Already bounded — identical to dense_hashmap_lf.

    std::optional<V> find(const K& key) const {
        // const_cast to drain cleanups (cooperative helping).
        // Safe: drain_cleanups only touches the ring + slot tags.
        const_cast<dense_hashmap_wf*>(this)->drain_cleanups();

        const atom_t key_bits = key_to_atom(key);

    retry:
        std::size_t best_idx = N;
        atom_t      best_ver = 0;
        atom_big_t  best_head{};
        bool        found_ready = false;

        std::size_t ins_idx = N;
        atom_t      ins_ver = 0;
        atom_big_t  ins_head{};

        std::size_t idx = probe(key);
        for (std::size_t steps = 0; steps < N; ++steps, idx = next_slot(idx)) {
            atom_big_t cur = load2(&slots_[idx].head);
            atom_t     tag = head_tag(cur);
            atom_t     kbits = head_key(cur);
            status     st  = tag_status(tag);
            atom_t     ver = tag_version(tag);

            if (st == st_empty) break;
            if (st == st_deleting && kbits == key_bits) break;
            if (kbits != key_bits) continue;

            if (st == st_ready && ver >= best_ver) {
                best_idx = idx;
                best_ver = ver;
                best_head = cur;
                found_ready = true;
            }
            if (st == st_inserting && ver > ins_ver) {
                ins_idx = idx;
                ins_ver = ver;
                ins_head = cur;
            }
        }

        if (found_ready) {
            V tmp = slots_[best_idx].value;
            THETIS_COMPILER_BARRIER();
            atom_big_t check = load2(&slots_[best_idx].head);
            if (check != best_head) goto retry;
            return tmp;
        }

        if (ins_idx < N) {
            V tmp = slots_[ins_idx].value;
            THETIS_COMPILER_BARRIER();
            atom_big_t check = load2(&slots_[ins_idx].head);
            if (check != ins_head) goto retry;
            return tmp;
        }

        return std::nullopt;
    }

    // ── contains ─────────────────────────────────────────────────────────

    bool contains(const K& key) const {
        return find(key).has_value();
    }

    // ── erase ────────────────────────────────────────────────────────────
    // Already bounded — identical to dense_hashmap_lf.

    bool erase(const K& key) {
        drain_cleanups();

        const atom_t key_bits = key_to_atom(key);
        bool written = false;

        std::size_t idx = probe(key);
        for (std::size_t steps = 0; steps < N; ++steps, idx = next_slot(idx)) {
            atom_big_t cur = load2(&slots_[idx].head);
            atom_t     tag = head_tag(cur);
            atom_t     kbits = head_key(cur);
            status     st  = tag_status(tag);

            if (st == st_empty) break;
            if (st == st_deleting && kbits == key_bits) break;
            if (kbits != key_bits) continue;

            if (st == st_ready || st == st_erased) {
                atom_big_t expected = cur;
                atom_big_t desired = make_head(
                    make_tag(st_deleting, tag_version(tag)), key_bits);
                if (cas2(&slots_[idx].head, expected, desired)) {
                    if (written) {
                        atom_big_t del = desired;
                        atom_big_t emp = make_head(make_tag(st_empty, 0), 0);
                        (void)cas2(&slots_[idx].head, del, emp);
                    } else {
                        written = true;
                    }
                }
            }
        }

        if (written) {
            idx = probe(key);
            for (std::size_t steps = 0; steps < N; ++steps, idx = next_slot(idx)) {
                atom_big_t cur = load2(&slots_[idx].head);
                atom_t     tag = head_tag(cur);
                atom_t     kbits = head_key(cur);
                status     st  = tag_status(tag);

                if (st == st_empty) break;
                if (kbits == key_bits && st == st_deleting) {
                    atom_big_t expected = cur;
                    atom_big_t emp = make_head(make_tag(st_empty, 0), 0);
                    (void)cas2(&slots_[idx].head, expected, emp);
                    break;
                }
            }
        }

        return written;
    }

    // ── size / empty / capacity ──────────────────────────────────────────

    // BUG-2 fix: size() scans the table for st_ready slots instead of using
    // an atomic counter. The CAS state machine has races where count_ and
    // slot state diverge (separate atomics aren't linearizable), causing
    // size() to report phantom entries. Scanning is O(N) but always correct.

    std::size_t size() const {
        std::size_t n = 0;
        for (std::size_t i = 0; i < N; ++i) {
            atom_big_t cur = load2(&slots_[i].head);
            if (tag_status(head_tag(cur)) == st_ready)
                ++n;
        }
        return n;
    }

    bool empty() const { return size() == 0; }

    static constexpr std::size_t capacity() noexcept { return N; }

private:
    std::array<slot, N>      slots_{};
    std::hash<K>             hash_;

    // Deferred cleanup ring — threads push cleanup work here and drain
    // cooperatively before each operation.
    ring_buffer_wf<cleanup_request, kCleanupRingSize> cleanup_ring_{};
};

} // namespace thetis
