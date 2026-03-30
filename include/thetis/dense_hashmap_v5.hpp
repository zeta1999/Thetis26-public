#pragma once

/// @file dense_hashmap_v5.hpp
/// @brief Lock-free dense hashmap with dynamic resizing (DEPRECATED — use v6).
///
/// ── DEPRECATED ──────────────────────────────────────────────────
///
/// v5 requires CAS2 (128-bit cmpxchg16b on x86-64) and falls back to
/// a libatomic spinlock on architectures without it (RISC-V, some ARM).
/// v6 (dense_hashmap_v6.hpp) replaces v5 with a pointer-to-pair design
/// that uses only 64-bit CAS, making it lock-free on ALL platforms.
///
/// v5 is retained for reference and regression testing.  New code
/// should use dense_hashmap_v6 or dense_hashmap_wf_v6.
///
/// BUG-1 fix applied: insert_into() advances on CAS fail (no --steps retry).
/// BUG-3 fix applied: two issues caused erase/migration hangs:
///   (a) erase()'s unbounded `for(;;)` migration loop could spin forever
///       when count_ drift triggered repeated resizes. Fixed by bounding
///       the retry loop to 64 attempts (matching insert).
///   (b) migrate_slot() spun forever on st_inserting slots, which are
///       never resolved by normal operations. Fixed by treating st_inserting
///       like st_ready (CAS to st_migrated and copy to new table), and
///       helping st_deleting complete (CAS to st_erased then skip).
/// BUG-5 fix applied: cascading resize key loss — three sub-fixes:
///   (a) insert_into() self-migrates after successful st_writing→st_ready
///       CAS when next_table is non-null.  Prevents entries from being
///       stranded in a table that migration already processed.
///   (b) migrate_slot() now calls migrate_entry_to() (with retry loop)
///       instead of a single insert_into().  Handles cascading resizes
///       (A→B→C) by following the table chain.
///   (c) force_resize() bypasses load-factor check when probe limit is
///       hit (count_ is approximate and can under-report).
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// Extends the v4 CAS2 (128-bit cmpxchg16b) slot protocol with
/// cooperative table migration for dynamic resizing.
///
/// Slot layout (16 bytes, CAS2-atomically updated):
///   head [64 bits]:  tag[61] | status[3]   ←  high 64 bits
///                    key_bits[64]           ←  low  64 bits
///   value [sizeof(V)]:  written under st_writing, read under st_ready
///
/// Slot state machine (7 states, 3-bit field):
///   st_empty(0)     → slot is free
///   st_erased(1)    → logically deleted (can be reclaimed)
///   st_writing(2)   → producer claimed slot, writing value
///   st_ready(3)     → value is committed and readable
///   st_inserting(4) → another thread is updating this key
///   st_deleting(5)  → key is being logically deleted
///   st_migrated(6)  → slot has been copied to the new table
///
/// Insert protocol (single table, no resize in progress):
///   1. Hash key → start index. Linear probe for empty/erased slot.
///   2. CAS head: [empty/erased, 0] → [st_writing, version, key].
///   3. Write value (non-atomic, protected by st_writing).
///   4. CAS head: [st_writing, ver, key] → [st_ready, ver, key].
///   5. cleanup(): scan forward, erase stale duplicates (ver < ours).
///
/// ── Cooperative Migration ────────────────────────────────────────
///
/// Triggered when load factor exceeds kMaxLoadPct (70%) or probe
/// limit is reached.
///
/// Pseudocode:
///   maybe_resize(old_table):
///     if count*100 < capacity*70: return
///     new_table = allocate(capacity * 2)
///     CAS old_table.next_table: null → new_table
///
///   help_migrate(old_table):
///     loop:
///       start = fetch_add(old_table.migrate_idx, 64)
///       if start >= capacity: break
///       for i in [start, start+64):
///         migrate_slot(old_table, new_table, i)
///     if all slots migrated:
///       CAS current_table_: old_table → new_table
///       ebr_.retire(old_table)
///
///   migrate_slot(old, new, i):
///     spin until slot is not in transient state
///     if slot is empty/erased/migrated: return
///     CAS slot: [st_ready, key] → [st_migrated, key]
///     insert_into(new_table, key, value)
///
/// Key invariant: a slot in a transient state (st_writing, st_inserting,
/// st_deleting) is owned by exactly one thread. migrate_slot() spins
/// until the transient resolves, then marks the slot as migrated.
/// This guarantees every key is migrated exactly once.
///
/// Insert during migration: if insert() encounters next_table != null,
/// it calls help_migrate() then retries on the new table. This ensures
/// migration completes quickly under concurrent workloads.
///
/// Find during migration: find() checks the current table first, then
/// falls through to next_table if migration is in progress. This
/// ensures reads never miss a key that is mid-migration.
///
/// ── Memory Reclamation ───────────────────────────────────────────
///
/// Old tables are retired via EBR after the current_table_ pointer
/// swings to the new table. The table struct owns a unique_ptr<slot[]>,
/// so deleting the table frees all slots. EBR ensures no thread still
/// holds a reference to the old table's slots.
///
/// ── Why cooperative migration ────────────────────────────────────
///
/// Alternative: split-ordered lists (Shalev & Shavit 2006) avoid
/// migration entirely by using a single linked list with bucket
/// sentinel nodes. However, they have poor cache locality (pointer
/// chasing) and higher per-operation cost.
///
/// Cooperative migration preserves the v4 open-addressing layout
/// (excellent cache locality, CAS2 slot protocol). The migration
/// cost is amortized: each thread migrates 64 slots per batch, and
/// the migration only happens when the table doubles.
///
/// ── Measured performance (Apple M4, 8-core, 4T, Release) ─────────
///
///   Variant                              M ops/sec
///   v5 resizable (start 1K, resize 7x)    11 M/s
///   v5 pre-sized (1M, no resize)          24 M/s
///   v4 fixed-size baseline                24 M/s
///
/// Steady-state (no resize) matches v4 — the only extra cost is one
/// pointer load to check next_table (~1 ns). During resize, throughput
/// drops to ~11 M/s as threads divide work between migration and
/// normal operations. After resize completes, back to full speed.
///
/// @tparam K     Key type (trivially copyable, <= 8 bytes).
/// @tparam V     Value type.
/// @tparam Hash  Hash function (default: fibonacci_hash<K>).

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <type_traits>

#include "atomic.hpp"
#include "detail/ebr.hpp"
#include "detail/hash.hpp"

namespace thetis {

template <typename K, typename V, typename Hash = fibonacci_hash<K>>
class dense_hashmap_v5 {
    static_assert(sizeof(K) <= 8, "Key must fit in 64 bits");
    static_assert(std::is_trivially_copyable_v<K>, "Key must be trivially copyable");

    enum status : atom_t {
        st_empty     = 0,
        st_erased    = 1,
        st_writing   = 2,
        st_ready     = 3,
        st_inserting = 4,
        st_deleting  = 5,
        st_migrated  = 6,
    };

    static constexpr unsigned kStatusBits = 3;
    static constexpr atom_t   kStatusMask = (1u << kStatusBits) - 1;
    static constexpr std::size_t kMaxLoadPct = 70;

    static constexpr atom_t make_tag(status s, atom_t ver) noexcept {
        return (ver << kStatusBits) | static_cast<atom_t>(s);
    }
    static constexpr status tag_status(atom_t tag) noexcept {
        return static_cast<status>(tag & kStatusMask);
    }
    static constexpr atom_t tag_version(atom_t tag) noexcept {
        return tag >> kStatusBits;
    }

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

    struct alignas(16) slot {
        atom_big_t head{};
        V          value{};
    };

    static atom_big_t make_head(atom_t tag, atom_t key_bits) noexcept {
        return atom_join(tag, key_bits);
    }
    static atom_t head_tag(atom_big_t h)  noexcept { return atom_high(h); }
    static atom_t head_key(atom_big_t h)  noexcept { return atom_low(h); }

    // ── Table (runtime-sized) ───────────────────────────────────────────

    struct table {
        std::unique_ptr<slot[]>        slots;
        std::size_t                    capacity;
        std::size_t                    mask;
        std::size_t                    max_probe;
        std::atomic<std::size_t>       count{0};
        std::atomic<table*>            next_table{nullptr};
        std::atomic<std::size_t>       migrate_idx{0};  // next slot to migrate

        explicit table(std::size_t cap)
            : slots(std::make_unique<slot[]>(cap))
            , capacity(cap)
            , mask(cap - 1)
            , max_probe(cap < 128 ? cap : 128)
        {}

        std::size_t probe(const K& key, const Hash& hash) const noexcept {
            return hash(key) & mask;
        }
        std::size_t next_slot(std::size_t idx) const noexcept {
            return (idx + 1) & mask;
        }
    };

    // ── Cooperative migration ───────────────────────────────────────────

    static constexpr std::size_t kMigrateBatch = 64;

    void help_migrate(table* old_table) {
        table* new_table = old_table->next_table.load(std::memory_order_acquire);
        if (!new_table) return;

        // Migrate a batch of slots.
        while (true) {
            std::size_t start = old_table->migrate_idx.fetch_add(
                kMigrateBatch, std::memory_order_relaxed);
            if (start >= old_table->capacity)
                break;

            std::size_t end = start + kMigrateBatch;
            if (end > old_table->capacity)
                end = old_table->capacity;

            for (std::size_t i = start; i < end; ++i)
                migrate_slot(old_table, new_table, i);
        }

        // If all slots migrated, try to swing current_table_.
        if (old_table->migrate_idx.load(std::memory_order_relaxed) >= old_table->capacity) {
            table* expected = old_table;
            if (current_table_.compare_exchange_strong(
                    expected, new_table,
                    std::memory_order_release,
                    std::memory_order_relaxed)) {
                ebr_.retire(old_table);
            }
        }
    }

    /// Insert a migrated entry, following the table chain if the target
    /// is itself being migrated (cascading resize A→B→C).
    ///
    /// BUG-5 fix: the original code called insert_into() once. If it
    /// returned false (target table migrating or probe limit hit), the
    /// entry was silently dropped. This function retries with table-chain
    /// following, matching the v6 implementation.
    void migrate_entry_to(table* target, const K& key, const V& value) {
        for (int attempts = 0; attempts < 64; ++attempts) {
            if (insert_into(target, key, value))
                return;

            // insert_into failed — target may be migrating or full.
            table* next = target->next_table.load(std::memory_order_acquire);
            if (next) {
                help_migrate(target);
                target = current_table_.load(std::memory_order_acquire);
            } else {
                // Probe limit — force resize.
                force_resize(target);
                next = target->next_table.load(std::memory_order_acquire);
                if (next) {
                    help_migrate(target);
                    target = current_table_.load(std::memory_order_acquire);
                }
            }
        }
    }

    void migrate_slot(table* old_table, table* new_table, std::size_t idx) {
        slot& s = old_table->slots[idx];

        atom_big_t cur;
        atom_t tag;
        status st;

        for (;;) {
            cur = load2(&s.head);
            tag = head_tag(cur);
            st = tag_status(tag);

            if (st == st_empty || st == st_erased || st == st_migrated)
                return;  // Nothing to migrate.

            if (st == st_ready || st == st_inserting) {
                // st_inserting slots hold valid data but are marked "being
                // replaced by a newer version elsewhere."  The replacement
                // may not exist yet, so migrate the value to be safe.
                // (st_inserting is never resolved by normal operations for
                //  slots with ver >= the inserter's version — spinning on
                //  it would hang forever.)
                atom_big_t expected = cur;
                atom_big_t desired = make_head(
                    make_tag(st_migrated, tag_version(tag)), head_key(cur));
                if (cas2(&s.head, expected, desired)) {
                    atom_t kbits = head_key(cur);
                    K key = atom_to_key(kbits);
                    V val = s.value;
                    // BUG-5 fix: retry with table-chain following on failure.
                    // The original single insert_into() call silently dropped
                    // entries when the target table was itself being migrated
                    // (cascading resize A→B→C).
                    migrate_entry_to(new_table, key, val);
                    return;
                }
                // CAS failed — slot changed; retry.
                continue;
            }

            if (st == st_deleting) {
                // Help complete the delete (CAS to st_erased) and skip.
                atom_big_t expected = cur;
                atom_big_t desired = make_head(
                    make_tag(st_erased, tag_version(tag)), head_key(cur));
                (void)cas2(&s.head, expected, desired);
                continue;  // Re-read — will see st_erased and return.
            }

            // st_writing: genuinely transient (writer will CAS to st_ready
            // within a few instructions). Safe to spin briefly.
            cpu_pause();
        }
    }

    // Insert into a specific table (used by migration and normal insert).
    bool insert_into(table* tbl, const K& key, const V& value) {
        const atom_t key_bits = key_to_atom(key);
        const atom_t the_version = next_version_.fetch_add(1, std::memory_order_relaxed);
        std::size_t idx = tbl->probe(key, hash_);

        for (std::size_t steps = 0; steps < tbl->max_probe;
             ++steps, idx = tbl->next_slot(idx)) {
            atom_big_t cur = load2(&tbl->slots[idx].head);
            atom_t     tag = head_tag(cur);
            atom_t     kbits = head_key(cur);
            status     st  = tag_status(tag);
            atom_t     ver = tag_version(tag);
            bool same_key = (kbits == key_bits);

            if (st == st_empty || st == st_erased) {
                atom_big_t desired = make_head(
                    make_tag(st_writing, the_version), key_bits);
                atom_big_t expected = cur;
                if (!cas2(&tbl->slots[idx].head, expected, desired))
                    continue; // slot claimed by another thread, advance
                tbl->slots[idx].value = value;
                atom_big_t wr_head = desired;
                atom_big_t ready_head = make_head(
                    make_tag(st_ready, the_version), key_bits);
                if (cas2(&tbl->slots[idx].head, wr_head, ready_head)) {
                    tbl->count.fetch_add(1, std::memory_order_relaxed);

                    // BUG-5 fix: self-migration after successful insert.
                    // If migration is in progress, our slot may have already
                    // been processed by migrate_slot() (which skips empty
                    // slots).  We CAS the slot to st_migrated and re-insert
                    // into the new table chain to prevent key loss during
                    // cascading resizes (A→B→C).
                    table* next = tbl->next_table.load(std::memory_order_acquire);
                    if (next) {
                        atom_big_t migrated_head = make_head(
                            make_tag(st_migrated, the_version), key_bits);
                        atom_big_t cur_head = ready_head;
                        if (cas2(&tbl->slots[idx].head, cur_head, migrated_head)) {
                            migrate_entry_to(next, key, value);
                        }
                        // else: migration already handled our slot.
                        return true;
                    }

                    cleanup(tbl, key_bits, the_version, tbl->probe(atom_to_key(key_bits), hash_));
                    return true;
                }
                return false;
            }

            if (st == st_migrated)
                return false;  // Table is being migrated, caller should retry on new table.

            if (!same_key) continue;

            if (st == st_ready) {
                atom_big_t expected = cur;
                atom_big_t desired = make_head(
                    make_tag(st_inserting,
                             ver + 1 > the_version ? ver + 1 : the_version),
                    key_bits);
                (void)cas2(&tbl->slots[idx].head, expected, desired);
                continue;
            }

            if (st == st_inserting || st == st_writing)
                continue;

            if (st == st_deleting) {
                // Help delete complete, then advance.
                atom_big_t expected = cur;
                atom_big_t desired = make_head(
                    make_tag(st_erased, tag_version(tag)), kbits);
                (void)cas2(&tbl->slots[idx].head, expected, desired);
                continue; // advance (slot is now st_erased)
            }
        }
        return false;  // Probe limit reached — trigger resize.
    }

    void cleanup(table* tbl, atom_t key_bits, atom_t the_version, std::size_t start) {
        constexpr std::size_t kCleanupBudget = 8;
        std::size_t idx = start;
        for (std::size_t budget = 0; budget < kCleanupBudget;
             ++budget, idx = tbl->next_slot(idx)) {
            atom_big_t cur = load2(&tbl->slots[idx].head);
            atom_t     tag = head_tag(cur);
            atom_t     kbits = head_key(cur);
            status     st  = tag_status(tag);
            atom_t     ver = tag_version(tag);

            if (st == st_empty) break;
            if (st == st_deleting && kbits == key_bits) {
                atom_big_t expected = cur;
                atom_big_t desired = make_head(make_tag(st_erased, ver), kbits);
                (void)cas2(&tbl->slots[idx].head, expected, desired);
                break;
            }
            if (kbits != key_bits) continue;

            if (ver >= the_version && st != st_inserting && st != st_erased) {
                if (st == st_ready && ver == the_version)
                    continue;
                break;
            }

            if (ver < the_version) {
                atom_big_t expected = cur;
                atom_big_t desired = make_head(make_tag(st_erased, ver), kbits);
                if (cas2(&tbl->slots[idx].head, expected, desired)) {
                    if (st == st_ready)
                        tbl->count.fetch_sub(1, std::memory_order_relaxed);
                }
            }
        }
    }

    void maybe_resize(table* tbl) {
        // Check load factor.
        std::size_t cnt = tbl->count.load(std::memory_order_relaxed);
        if (cnt * 100 < tbl->capacity * kMaxLoadPct)
            return;
        force_resize(tbl);
    }

    /// Unconditionally trigger resize (bypasses load factor check).
    /// Used when probe limit is hit despite count_ being low (count_ is
    /// approximate — can under-report due to CAS races, see BUG-2/BUG-6).
    void force_resize(table* tbl) {
        table* new_tbl = new table(tbl->capacity * 2);
        table* expected = nullptr;
        if (!tbl->next_table.compare_exchange_strong(
                expected, new_tbl,
                std::memory_order_release,
                std::memory_order_relaxed)) {
            delete new_tbl;
        }
    }

public:
    using key_type = K;
    using mapped_type = V;

    explicit dense_hashmap_v5(std::size_t initial_capacity = 1024) {
        // Round up to power of 2.
        std::size_t cap = 1;
        while (cap < initial_capacity) cap <<= 1;
        current_table_.store(new table(cap), std::memory_order_relaxed);
    }

    ~dense_hashmap_v5() {
        table* tbl = current_table_.load(std::memory_order_relaxed);
        if (tbl) delete tbl;
    }

    bool insert(const K& key, const V& value) {
        auto guard = ebr_.pin();

        for (int retry = 0; retry < 64; ++retry) {
            table* tbl = current_table_.load(std::memory_order_acquire);

            // Check if a resize is in progress.
            table* next = tbl->next_table.load(std::memory_order_acquire);
            if (next) {
                help_migrate(tbl);
                continue;  // Retry on new table.
            }

            bool result = insert_into(tbl, key, value);
            if (result) {
                maybe_resize(tbl);
                return true;
            }

            // insert_into returned false. Could be:
            // 1. Migration started (st_migrated encountered)
            // 2. CAS contention (writing→ready lost)
            // 3. Probe limit hit
            // 4. Key already exists (update collision)

            // If key already present, this was an update attempt.
            if (contains(key))
                return false;

            // If migration started, help and retry.
            next = tbl->next_table.load(std::memory_order_acquire);
            if (next) {
                help_migrate(tbl);
                continue;
            }

            // Probe limit or CAS contention — force resize (BUG-6 fix:
            // maybe_resize may not trigger if count_ under-reports).
            force_resize(tbl);
            next = tbl->next_table.load(std::memory_order_acquire);
            if (next)
                help_migrate(tbl);
        }
        return false;
    }

    std::optional<V> find(const K& key) const {
        auto guard = ebr_.pin();

        table* tbl = current_table_.load(std::memory_order_acquire);

        // Check current table first.
        auto result = find_in(tbl, key);
        if (result.has_value())
            return result;

        // If migration is happening, also check new table.
        table* next = tbl->next_table.load(std::memory_order_acquire);
        if (next)
            return find_in(next, key);

        return std::nullopt;
    }

    bool contains(const K& key) const {
        return find(key).has_value();
    }

    bool erase(const K& key) {
        auto guard = ebr_.pin();

        // Bounded retry (same limit as insert) to prevent perpetual
        // migration-helping loop when resizes are triggered repeatedly
        // by count_ drift from duplicate entries (BUG-3).
        for (int retry = 0; retry < 64; ++retry) {
            table* tbl = current_table_.load(std::memory_order_acquire);

            table* next = tbl->next_table.load(std::memory_order_acquire);
            if (next) {
                help_migrate(tbl);
                continue;
            }

            return erase_from(tbl, key);
        }
        return false;
    }

    // BUG-2 fix: size() scans the current table for st_ready slots instead
    // of returning tbl->count. The per-table count is kept for maybe_resize()
    // (approximate is fine for load-factor heuristics), but the public API
    // must be accurate. Scanning is O(capacity) but always correct.

    std::size_t size() const {
        table* tbl = current_table_.load(std::memory_order_acquire);
        std::size_t n = 0;
        for (std::size_t i = 0; i < tbl->capacity; ++i) {
            atom_big_t cur = load2(&tbl->slots[i].head);
            if (tag_status(head_tag(cur)) == st_ready)
                ++n;
        }
        return n;
    }

    bool empty() const { return size() == 0; }

    std::size_t capacity() const {
        table* tbl = current_table_.load(std::memory_order_acquire);
        return tbl->capacity;
    }

private:
    std::optional<V> find_in(table* tbl, const K& key) const {
        const atom_t key_bits = key_to_atom(key);

    retry:
        std::size_t best_idx = tbl->capacity;
        atom_t      best_ver = 0;
        atom_big_t  best_head{};
        bool        found_ready = false;

        std::size_t ins_idx = tbl->capacity;
        atom_t      ins_ver = 0;
        atom_big_t  ins_head{};

        std::size_t idx = tbl->probe(key, hash_);
        for (std::size_t steps = 0; steps < tbl->max_probe;
             ++steps, idx = tbl->next_slot(idx)) {
            atom_big_t cur = load2(&tbl->slots[idx].head);
            atom_t     tag = head_tag(cur);
            atom_t     kbits = head_key(cur);
            status     st  = tag_status(tag);
            atom_t     ver = tag_version(tag);

            if (st == st_empty) break;
            if (st == st_deleting && kbits == key_bits) break;
            if (st == st_migrated && kbits == key_bits) break;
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
            V tmp = tbl->slots[best_idx].value;
            THETIS_COMPILER_BARRIER();
            atom_big_t check = load2(&tbl->slots[best_idx].head);
            if (check != best_head) goto retry;
            return tmp;
        }

        if (ins_idx < tbl->capacity) {
            V tmp = tbl->slots[ins_idx].value;
            THETIS_COMPILER_BARRIER();
            atom_big_t check = load2(&tbl->slots[ins_idx].head);
            if (check != ins_head) goto retry;
            return tmp;
        }

        return std::nullopt;
    }

    bool erase_from(table* tbl, const K& key) {
        const atom_t key_bits = key_to_atom(key);
        bool written = false;

        std::size_t idx = tbl->probe(key, hash_);
        for (std::size_t steps = 0; steps < tbl->max_probe;
             ++steps, idx = tbl->next_slot(idx)) {
            atom_big_t cur = load2(&tbl->slots[idx].head);
            atom_t     tag = head_tag(cur);
            atom_t     kbits = head_key(cur);
            status     st  = tag_status(tag);

            if (st == st_empty) break;
            if (st == st_deleting && kbits == key_bits) break;
            if (st == st_migrated) break;
            if (kbits != key_bits) continue;

            if (st == st_ready || st == st_erased) {
                atom_big_t expected = cur;
                atom_big_t desired = make_head(
                    make_tag(st_deleting, tag_version(tag)), key_bits);
                if (cas2(&tbl->slots[idx].head, expected, desired)) {
                    if (written) {
                        atom_big_t del = desired;
                        atom_big_t emp = make_head(make_tag(st_empty, 0), 0);
                        (void)cas2(&tbl->slots[idx].head, del, emp);
                    } else {
                        written = true;
                        if (st == st_ready)
                            tbl->count.fetch_sub(1, std::memory_order_relaxed);
                    }
                }
            }
        }

        if (written) {
            idx = tbl->probe(key, hash_);
            for (std::size_t steps = 0; steps < tbl->max_probe;
                 ++steps, idx = tbl->next_slot(idx)) {
                atom_big_t cur = load2(&tbl->slots[idx].head);
                atom_t     kbits = head_key(cur);
                status     st  = tag_status(head_tag(cur));

                if (st == st_empty) break;
                if (kbits == key_bits && st == st_deleting) {
                    atom_big_t expected = cur;
                    atom_big_t emp = make_head(make_tag(st_empty, 0), 0);
                    (void)cas2(&tbl->slots[idx].head, expected, emp);
                    break;
                }
            }
        }

        return written;
    }

    std::atomic<table*>           current_table_{nullptr};
    std::atomic<atom_t>           next_version_{1};
    mutable detail::ebr<table>    ebr_;
    Hash                          hash_;
};

} // namespace thetis
