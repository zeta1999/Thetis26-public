#pragma once

/// @file dense_hashmap_lf.hpp
/// @brief Lock-free dense open-addressing hashmap (linear probing, CAS2).
///
/// Design from instructions/dense_hashmap1.md:
///   head = [tag, key] as 128-bit DWCAS target
///   tag  = [version : 61 bits | status : 3 bits]
///   value is separate, written non-atomically under writing state protection.
///
/// BUG-1 fix (CAS-retry livelock): The original insert path retried the same
/// slot forever on CAS failure (`--steps; idx--; continue`). Two threads
/// CAS-competing on the same empty slot would never advance. Fixed by simply
/// advancing to the next slot on CAS fail. Duplicates created by this are
/// handled by the version-based cleanup mechanism (cleanup() erases stale
/// versions after insert). Also replaced the st_deleting spin-wait with
/// cooperative helping (CAS deleting → erased) to prevent hangs when erase's
/// second-pass CAS fails under concurrent access.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <type_traits>

#include "atomic.hpp"

namespace thetis {

template <typename K, typename V, std::size_t N>
class dense_hashmap_lf {
    static_assert(N > 0 && (N & (N - 1)) == 0, "N must be a power of two");
    static_assert(sizeof(K) <= 8, "Key must fit in 64 bits");
    static_assert(std::is_trivially_copyable_v<K>, "Key must be trivially copyable");

    // ── Tag / status encoding ────────────────────────────────────────────

    enum status : atom_t {
        st_empty    = 0,
        st_erased   = 1,
        st_writing  = 2,
        st_ready    = 3,
        st_inserting = 4,
        st_deleting = 5,
    };

    static constexpr unsigned kStatusBits = 3;
    static constexpr atom_t   kStatusMask = (1u << kStatusBits) - 1; // 0x7

    static constexpr atom_t make_tag(status s, atom_t ver) noexcept {
        return (ver << kStatusBits) | static_cast<atom_t>(s);
    }
    static constexpr status  tag_status(atom_t tag)  noexcept {
        return static_cast<status>(tag & kStatusMask);
    }
    static constexpr atom_t  tag_version(atom_t tag) noexcept {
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
        atom_big_t head{};  // [tag(high) | key(low)]
        V          value{};
    };

    // head helpers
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

public:
    using key_type = K;
    using mapped_type = V;

    dense_hashmap_lf() noexcept = default;

    // ── insert ───────────────────────────────────────────────────────────

    bool insert(const K& key, const V& value) {
        const atom_t key_bits = key_to_atom(key);
        const atom_t the_version = alloc_version();

        std::size_t idx = probe(key);

        // label_A: find insertion point
        for (std::size_t steps = 0; steps < N; ++steps, idx = next_slot(idx)) {
            atom_big_t cur = load2(&slots_[idx].head);
            atom_t     tag = head_tag(cur);
            atom_t     kbits = head_key(cur);
            status     st  = tag_status(tag);
            atom_t     ver = tag_version(tag);

            bool same_key = (kbits == key_bits);

            // Skip slots that aren't insertion candidates
            if (st == st_empty || st == st_erased) {
                // Claim empty/erased slot for our key
                atom_big_t desired = make_head(make_tag(st_writing, the_version), key_bits);
                atom_big_t expected = cur;
                if (!cas2(&slots_[idx].head, expected, desired))
                    continue; // slot claimed by another thread, advance
                // Write value non-atomically
                slots_[idx].value = value;
                // Transition writing -> ready
                atom_big_t wr_head = desired;
                atom_big_t ready_head = make_head(make_tag(st_ready, the_version), key_bits);
                if (cas2(&slots_[idx].head, wr_head, ready_head)) {

                    cleanup(key_bits, the_version, probe(atom_to_key(key_bits)));
                    return true;
                }
                // Someone overwrote us with higher version -> give up
                return false;
            }

            if (!same_key) continue; // different key, keep probing

            // Same key cases:
            if (st == st_ready) {
                // Mark as inserting with incremented version, keep probing
                atom_big_t expected = cur;
                atom_big_t desired = make_head(
                    make_tag(st_inserting, ver + 1 > the_version ? ver + 1 : the_version),
                    key_bits);
                (void)cas2(&slots_[idx].head, expected, desired); // best-effort
                continue; // probe next
            }

            if (st == st_inserting) {
                // Already inserting same key, keep probing
                continue;
            }

            if (st == st_writing) {
                // Someone else is writing same key, skip
                continue;
            }

            if (st == st_deleting) {
                // Cooperative helping: CAS st_deleting → st_erased
                // (avoids spin-wait livelock if erase's 2nd pass CAS fails).
                atom_big_t expected = cur;
                atom_big_t desired = make_head(
                    make_tag(st_erased, tag_version(tag)), key_bits);
                (void)cas2(&slots_[idx].head, expected, desired);
                // Re-read and try to claim the now-erased slot.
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

                    cleanup(key_bits, the_version, probe(atom_to_key(key_bits)));
                    return true;
                }
                return false;
            }
        }
        return false; // table full
    }

    // ── find ─────────────────────────────────────────────────────────────

    std::optional<V> find(const K& key) const {
        const atom_t key_bits = key_to_atom(key);

    retry:
        std::size_t best_idx = N; // sentinel
        atom_t      best_ver = 0;
        atom_big_t  best_head{};
        bool        found_ready = false;

        // Also track inserting as fallback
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

            // Stop on empty
            if (st == st_empty) break;

            // Stop on deleted with our key (end of chain for this key)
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

    bool erase(const K& key) {
        const atom_t key_bits = key_to_atom(key);
        bool written = false;

        std::size_t idx = probe(key);
        for (std::size_t steps = 0; steps < N; ++steps, idx = next_slot(idx)) {
            atom_big_t cur = load2(&slots_[idx].head);
            atom_t     tag = head_tag(cur);
            atom_t     kbits = head_key(cur);
            status     st  = tag_status(tag);

            if (st == st_empty) break;

            // Stop on deleted with our key
            if (st == st_deleting && kbits == key_bits) break;

            if (kbits != key_bits) continue;

            if (st == st_ready || st == st_erased) {
                atom_big_t expected = cur;
                atom_big_t desired = make_head(
                    make_tag(st_deleting, tag_version(tag)), key_bits);
                if (cas2(&slots_[idx].head, expected, desired)) {
                    if (written) {
                        // Already have one deleted marker — clear to empty
                        atom_big_t del = desired;
                        atom_big_t emp = make_head(make_tag(st_empty, 0), 0);
                        (void)cas2(&slots_[idx].head, del, emp);
                    } else {
                        written = true;
                    }
                }
            }
        }

        // Final pass: convert the first "deleting" to empty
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
    //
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

    // ── cleanup (label B) ────────────────────────────────────────────────
    // After a successful insert, erase older versions of the same key.

    void cleanup(atom_t key_bits, atom_t the_version, std::size_t start) {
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
                // Stop if we see a version >= ours that isn't inserting
                if (ver >= the_version && st != st_inserting && st != st_erased) {
                    // This is our freshly-written slot (or newer) — skip it
                    if (st == st_ready && ver == the_version)
                        continue;
                    break;
                }
                // Erase older versions
                if (ver < the_version) {
                    atom_big_t expected = cur;
                    atom_big_t desired = make_head(make_tag(st_erased, ver), kbits);
                    (void)cas2(&slots_[idx].head, expected, desired);
                }
            }
        }
    }

    std::array<slot, N>          slots_{};
    std::hash<K>                 hash_;
};

} // namespace thetis
