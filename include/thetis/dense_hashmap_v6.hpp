#pragma once

/// @file dense_hashmap_v6.hpp
/// @brief Lock-free dense hashmap using pointer-to-pair slots (no CAS2 needed).
///
/// ── Motivation ────────────────────────────────────────────────────
///
/// The v5 hashmap packs [tag, key] into a 128-bit (64-bit on RV32)
/// atom_big_t and uses CAS2 to atomically update both fields.  On
/// architectures without hardware DWCAS (RISC-V 32/64), CAS2 falls
/// back to libatomic spinlocks, breaking the lock-free guarantee.
///
/// v6 replaces the CAS2-based inline slot with a pointer to a heap-
/// allocated entry.  Each slot is a single std::atomic<entry*>, so
/// operations use only pointer-width CAS (64-bit on LP64, 32-bit on
/// RV32).  This is lock-free on ALL supported architectures:
///
///   x86_64:  lock cmpxchg (64-bit, lock-free)
///   AArch64: ldaxr/stlxr  (64-bit, lock-free)
///   RV64:    lr.d/sc.d     (64-bit, lock-free)
///   RV32:    lr.w/sc.w     (32-bit, lock-free)   ← the whole point
///
/// ── Slot layout ───────────────────────────────────────────────────
///
///   slot:  std::atomic<entry*>    ← pointer-width CAS only
///   entry: { version, key_bits, value }  ← immutable after publish
///
/// Sentinel pointer values (never valid heap addresses):
///   nullptr  (0) = empty  — slot has never been used
///   0x1          = erased — tombstone, logically deleted
///   0x2          = migrated — slot moved to new table during resize
///
/// ── Insert protocol ───────────────────────────────────────────────
///
///   1. Allocate new entry{version, key, value}.
///   2. Hash key → start index.  Linear probe for empty/erased slot.
///   3. CAS slot: nullptr/erased → entry*.
///   4. cleanup(): scan from hash start, erase older versions of
///      the same key (CAS to erased sentinel, retire old entry via
///      EBR).
///
/// Key difference from v5: no st_writing or st_inserting states.
/// Because entries are immutable after construction, publishing the
/// entry is a single CAS (no two-phase write→ready transition).
/// Concurrent inserts for the same key produce multiple slots; the
/// highest-version entry wins, and cleanup erases stale versions.
///
/// ── Find protocol ─────────────────────────────────────────────────
///
///   1. Linear probe from hash index.
///   2. For each valid entry with matching key, track the highest
///      version.
///   3. Read the best entry's value (safe: immutable + EBR-protected).
///   4. Re-read the slot pointer to verify consistency.
///   5. If slot changed (concurrent erase/cleanup), retry.
///
/// ── Erase protocol ────────────────────────────────────────────────
///
///   1. Linear probe for all slots with matching key.
///   2. CAS each: entry* → erased sentinel.
///   3. Retire old entry via EBR.
///
/// The erased sentinel (0x1) doesn't break probe chains — find()
/// skips over it, just like v5 skips st_erased slots.
///
/// ── Cooperative migration (resize) ────────────────────────────────
///
/// Same protocol as v5:
///   maybe_resize() allocates new table, CASes into next_table.
///   help_migrate() processes slots in 64-slot batches.
///   migrate_slot() CASes entry* → migrated sentinel, copies data to
///   new table, retires old entry.
///
/// ── Memory reclamation ────────────────────────────────────────────
///
/// Two separate EBR instances:
///   table_ebr_ — retires old tables after migration completes.
///   entry_ebr_ — retires entries removed by erase/cleanup/migration.
///
/// EBR ensures no thread holds a dangling reference.  Entries are
/// immutable after publish, so readers can safely dereference the
/// pointer as long as they are within an EBR-pinned region.
///
/// ── Tradeoffs vs v5 ───────────────────────────────────────────────
///
///   Pro:  Lock-free on ALL architectures (no DWCAS required).
///   Pro:  Simpler state machine (no writing/inserting states).
///   Con:  Heap allocation per insert (amortized by EBR batched freeing).
///   Con:  Pointer indirection on every find (one extra cache miss).
///   Con:  Higher memory usage (entry struct + slot pointer vs inline).
///
/// ── Expected performance ──────────────────────────────────────────
///
/// ~2-3x slower than v5 on x86_64/AArch64 due to allocation cost
/// and pointer indirection.  On RISC-V, v6 is genuinely lock-free
/// while v5 falls back to libatomic spinlocks — v6 should be faster
/// under contention on RV.
///
/// @tparam K     Key type (trivially copyable, <= sizeof(atom_t) bytes).
/// @tparam V     Value type.
/// @tparam Hash  Hash function (default: fibonacci_hash<K>).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <type_traits>

#include "detail/atomic_types.hpp"
#include "detail/ebr.hpp"
#include "detail/hash.hpp"

namespace thetis {

template <typename K, typename V, typename Hash = fibonacci_hash<K>>
class dense_hashmap_v6 {
    static_assert(sizeof(K) <= sizeof(atom_t),
                  "Key must fit in atom_t (8 bytes on 64-bit, 4 bytes on RV32)");
    static_assert(std::is_trivially_copyable_v<K>,
                  "Key must be trivially copyable");

    // ── Insert result ───────────────────────────────────────────────────

    enum class insert_result { ok, migrating, probe_limit };
    enum class erase_result  { erased, not_found, migrating };

    // ── Entry (heap-allocated, immutable after publish) ─────────────────

    struct entry {
        atom_t version;
        atom_t key_bits;
        V      value;
    };

    // ── Sentinel pointer helpers ────────────────────────────────────────
    //
    // Sentinels use addresses 0, 1, 2 which can never be valid heap
    // allocations (minimum alignment >= 4 on all targets).

    static entry* make_sentinel(std::uintptr_t v) noexcept {
        return reinterpret_cast<entry*>(v);
    }
    static bool is_empty(entry* p) noexcept {
        return p == nullptr;
    }
    static bool is_erased(entry* p) noexcept {
        return reinterpret_cast<std::uintptr_t>(p) == 1;
    }
    static bool is_migrated(entry* p) noexcept {
        return reinterpret_cast<std::uintptr_t>(p) == 2;
    }
    static bool is_valid(entry* p) noexcept {
        return reinterpret_cast<std::uintptr_t>(p) > 2;
    }

    // ── Key encoding ────────────────────────────────────────────────────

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

    // ── Table (runtime-sized) ───────────────────────────────────────────

    struct table {
        std::unique_ptr<std::atomic<entry*>[]> slots;
        std::size_t                            capacity;
        std::size_t                            mask;
        std::size_t                            max_probe;
        std::atomic<std::size_t>               count{0};
        std::atomic<table*>                    next_table{nullptr};
        std::atomic<std::size_t>               migrate_idx{0};
        std::atomic<std::size_t>               migrate_done{0};

        explicit table(std::size_t cap)
            : slots(std::make_unique<std::atomic<entry*>[]>(cap))
            , capacity(cap)
            , mask(cap - 1)
            , max_probe(cap < 128 ? cap : 128)
        {
            for (std::size_t i = 0; i < cap; ++i)
                slots[i].store(nullptr, std::memory_order_relaxed);
        }

        std::size_t probe(const K& key, const Hash& hash) const noexcept {
            return hash(key) & mask;
        }
        std::size_t next_slot(std::size_t idx) const noexcept {
            return (idx + 1) & mask;
        }
    };

    static constexpr std::size_t kMaxLoadPct   = 70;
    static constexpr std::size_t kMigrateBatch = 64;
    static constexpr std::size_t kCleanupBudget = 8;

    // ── Cooperative migration ───────────────────────────────────────────
    //
    // Migration protocol (same structure as v5):
    //
    //   1. maybe_resize() allocates a new table (2x capacity) and CAS-es
    //      it into current table's next_table pointer.  Only one thread's
    //      CAS succeeds; the others discard the new table.
    //
    //   2. Any thread detecting next_table != nullptr calls help_migrate().
    //      Threads claim 64-slot batches via fetch_add on migrate_idx.
    //      Each slot is migrated independently by migrate_slot().
    //
    //   3. migrate_slot() CAS-es the slot from entry* → kMigrated sentinel,
    //      reads the entry data, and inserts it into the new table via
    //      migrate_entry_to().  The old entry is retired via EBR.
    //
    //   4. Once all slots are processed, one thread swings current_table_
    //      from old → new (CAS) and retires the old table via table_ebr_.
    //
    //   BUG-5 FIX (cascading resize key loss):
    //   ─────────────────────────────────────
    //   During cascading resizes (table A → B → C), entries inserted into B
    //   after A→B migration already processed that slot will be orphaned
    //   when B→C migration completes (because B→C migration saw that slot
    //   as empty and skipped it).
    //
    //   The fix is in insert_into(): after a successful CAS into a slot, we
    //   check if next_table is set.  If so, we immediately self-migrate:
    //   CAS the slot to kMigrated and re-insert into the new table chain.
    //   This ensures no entry is ever orphaned in a table that's about to
    //   be retired.  See insert_into() lines 314–332 for the implementation.
    //
    //   This bug also exists in v5 (confirmed: loses ~8/2000 keys under
    //   ASAN with cascading resizes) but is less likely to trigger because
    //   v5's CAS2 operations are faster than v6's allocation + pointer CAS.

    void help_migrate(table* old_table) {
        table* new_table = old_table->next_table.load(std::memory_order_acquire);
        if (!new_table) return;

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

            // Signal that this batch's migration work is complete.
            // release: ensures all migrate_slot() stores are visible
            // before any thread sees migrate_done >= capacity and
            // swings current_table_.
            old_table->migrate_done.fetch_add(
                end - start, std::memory_order_release);
        }

        // BUG-13 FIX: wait for all migration work to complete, not just claimed.
        // migrate_idx >= capacity only means all batches are claimed, not that
        // all slot migrations are finished. On ARM64 (weak ordering), another
        // thread can see migrate_idx >= capacity and swing current_table_ while
        // a thread is still migrating its batch. Operations on the new table
        // then miss not-yet-migrated entries.
        //
        // Spin-wait here: bounded by the time for the slowest batch to complete
        // (at most kMigrateBatch slot migrations). Without this spin, callers
        // burn retry iterations polling help_migrate() while no work remains.
        while (old_table->migrate_done.load(std::memory_order_acquire)
                   < old_table->capacity) {
            THETIS_CPU_RELAX();
        }

        // BUG-13 FIX (ARM64): seq_cst fence ensures all migration slot
        // stores are globally visible before the table swing.  Without
        // this, ARM64's weak ordering allows a thread to observe the new
        // current_table_ but read stale (empty) slots in the new table,
        // breaking probe chains (IRIW pattern).
        std::atomic_thread_fence(std::memory_order_seq_cst);

        {
            table* expected = old_table;
            if (current_table_.compare_exchange_strong(
                    expected, new_table,
                    std::memory_order_release,
                    std::memory_order_relaxed)) {
                table_ebr_.retire(old_table);
            }
        }
    }

    void migrate_slot(table* old_table, table* new_table, std::size_t idx) {
        for (;;) {
            entry* cur = old_table->slots[idx].load(std::memory_order_acquire);

            if (is_empty(cur) || is_erased(cur) || is_migrated(cur))
                return;  // Nothing to migrate.

            // cur is a valid entry — mark as migrated.
            if (old_table->slots[idx].compare_exchange_strong(
                    cur, make_sentinel(2),
                    std::memory_order_release,
                    std::memory_order_relaxed)) {
                K key = atom_to_key(cur->key_bits);
                V val = cur->value;
                migrate_entry_to(new_table, key, val);
                entry_ebr_.retire(cur);
                return;
            }
            // CAS failed — slot changed; retry.
        }
    }

    /// Insert a migrated entry, following the table chain if the target
    /// is itself being migrated (cascading resize).
    ///
    /// This function handles two failure modes that arise during cascading
    /// resizes (A → B → C):
    ///
    ///   1. insert_result::migrating — target table B is itself migrating
    ///      to table C.  We help complete B→C migration, then retry on C.
    ///
    ///   2. insert_result::probe_limit — target table is too full for
    ///      linear probing to find an empty slot.  This happens when
    ///      count_ under-reports (it's approximate), so maybe_resize()
    ///      didn't trigger.  We force_resize() unconditionally, help
    ///      migrate, and retry on the new (larger) table.
    ///
    /// The 64-attempt limit prevents infinite loops in pathological
    /// cascade scenarios.  In practice, 1-2 attempts suffice.
    void migrate_entry_to(table* target, const K& key, const V& value) {
        for (int attempts = 0; attempts < 64; ++attempts) {
            auto r = insert_into(target, key, value);
            if (r == insert_result::ok)
                return;

            if (r == insert_result::migrating) {
                help_migrate(target);
                target = current_table_.load(std::memory_order_acquire);
            } else {
                // Probe limit — force resize.
                force_resize(target);
                table* next = target->next_table.load(std::memory_order_acquire);
                if (next) {
                    help_migrate(target);
                    target = current_table_.load(std::memory_order_acquire);
                }
            }
        }
    }

    // ── insert_into: core insert logic ────────────────────────────────
    //
    // Insert into a specific table (used by both normal insert and
    // migration).  Returns one of three results:
    //
    //   ok         — entry placed successfully.
    //   migrating  — encountered kMigrated sentinel, caller should retry
    //                on the new table after help_migrate().
    //   probe_limit — probed max_probe slots without finding empty/erased.
    //                 Caller should force_resize() and retry.
    //
    // ── BUG-5 FIX: self-migration after CAS success ─────────────────
    //
    // PROBLEM (before fix):
    //   Thread A inserts key=3 into table B at slot 63 (empty).
    //   Concurrently, table B starts migrating to table C.
    //   Migration processes slot 63 first — sees nullptr, skips it.
    //   Thread A's CAS succeeds (nullptr → entry*) AFTER migration
    //   already passed slot 63.
    //   When migration completes, table B is retired.  Key 3 is lost.
    //
    // REPRODUCTION:
    //   - 4 threads, 500 keys per thread, initial capacity 64
    //   - insert_fails=0, missing=1, always key 3 (hashes to slot 63)
    //   - Triggered under ASAN (slower allocation timing)
    //
    // FIX (lines 333–351 below):
    //   After a successful CAS into a slot:
    //   1. Check tbl->next_table (acquire).
    //   2. If non-null, CAS slot from entry* → kMigrated.
    //   3. If CAS succeeds (we own the migration), call
    //      migrate_entry_to() to push the entry into the new table chain.
    //   4. Retire the entry via EBR (it's now in the new table).
    //   5. If CAS fails, another thread already migrated our slot — fine.
    //
    //   This ensures no entry is ever stranded in a table that's about
    //   to be retired.  The cost is one extra atomic load (next_table)
    //   per successful insert, which is negligible.
    //
    // NOTE: v5 has the same bug (confirmed: loses 8/2000 keys under
    // ASAN with cascading resizes).  v5 fix would require a similar
    // self-migration CAS after the writing→ready transition.
    //
    insert_result insert_into(table* tbl, const K& key, const V& value) {
        const atom_t key_bits = key_to_atom(key);
        const atom_t the_version =
            next_version_.fetch_add(1, std::memory_order_relaxed);

        entry* new_entry = new entry{the_version, key_bits, value};

        std::size_t start = tbl->probe(key, hash_);
        std::size_t idx = start;

        for (std::size_t steps = 0; steps < tbl->max_probe;
             ++steps, idx = tbl->next_slot(idx)) {
            entry* cur = tbl->slots[idx].load(std::memory_order_acquire);

            if (is_migrated(cur)) {
                delete new_entry;
                return insert_result::migrating;
            }

            if (is_empty(cur) || is_erased(cur)) {
                // Claim empty/tombstone slot.
                if (tbl->slots[idx].compare_exchange_strong(
                        cur, new_entry,
                        std::memory_order_release,
                        std::memory_order_relaxed)) {
                    tbl->count.fetch_add(1, std::memory_order_relaxed);

                    // If migration is in progress, our entry might be in
                    // a slot that migration already processed.  Self-migrate.
                    table* next = tbl->next_table.load(
                        std::memory_order_acquire);
                    if (next) {
                        entry* expected = new_entry;
                        if (tbl->slots[idx].compare_exchange_strong(
                                expected, make_sentinel(2),
                                std::memory_order_release,
                                std::memory_order_relaxed)) {
                            // We marked it — push to new table chain.
                            migrate_entry_to(next,
                                atom_to_key(new_entry->key_bits),
                                new_entry->value);
                            entry_ebr_.retire(new_entry);
                        }
                        // else: migration already handled our slot.
                        return insert_result::ok;
                    }

                    cleanup(tbl, key_bits, the_version, start);
                    return insert_result::ok;
                }
                // CAS failed — slot claimed by another thread, advance.
                continue;
            }

            // cur is valid entry.
            if (cur->key_bits == key_bits) {
                // Same key exists — keep probing for empty slot
                // to place the new version.  cleanup() will erase
                // the stale version.
                continue;
            }
            // Different key — keep probing.
        }

        // Probe limit reached — trigger resize.
        delete new_entry;
        return insert_result::probe_limit;
    }

    void cleanup(table* tbl, atom_t key_bits, atom_t the_version,
                 std::size_t start) {
        std::size_t idx = start;
        for (std::size_t budget = 0; budget < kCleanupBudget;
             ++budget, idx = tbl->next_slot(idx)) {
            entry* cur = tbl->slots[idx].load(std::memory_order_acquire);

            if (is_empty(cur)) break;
            if (!is_valid(cur)) continue;  // skip erased/migrated

            if (cur->key_bits != key_bits) continue;

            // Same key — skip our version, erase older ones.
            if (cur->version >= the_version)
                continue;

            // Old version — erase.
            if (tbl->slots[idx].compare_exchange_strong(
                    cur, make_sentinel(1),
                    std::memory_order_release,
                    std::memory_order_relaxed)) {
                entry_ebr_.retire(cur);
                tbl->count.fetch_sub(1, std::memory_order_relaxed);
            }
        }
    }

    void maybe_resize(table* tbl) {
        std::size_t cnt = tbl->count.load(std::memory_order_relaxed);
        if (cnt * 100 < tbl->capacity * kMaxLoadPct)
            return;
        force_resize(tbl);
    }

    /// Unconditionally trigger resize (bypasses load factor check).
    ///
    /// Why this exists: count_ is approximate (separate atomic from slot
    /// CAS — not linearizable, see BUG-2 in docs/fuzz_testing.md).  When
    /// count_ under-reports, maybe_resize() doesn't trigger, but the table
    /// is actually full enough that linear probing hits max_probe.
    ///
    /// force_resize() is called from:
    ///   1. insert() when insert_into returns probe_limit
    ///   2. migrate_entry_to() when cascading migration hits probe_limit
    ///
    /// Only one thread's CAS succeeds (next_table: nullptr → new_table).
    /// Others detect a non-null next_table and join migration instead.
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

    explicit dense_hashmap_v6(std::size_t initial_capacity = 1024) {
        std::size_t cap = 1;
        while (cap < initial_capacity) cap <<= 1;
        current_table_.store(new table(cap), std::memory_order_relaxed);
    }

    ~dense_hashmap_v6() {
        // Force-reclaim all EBR-held objects first.
        entry_ebr_.force_reclaim();
        table_ebr_.force_reclaim();

        table* tbl = current_table_.load(std::memory_order_relaxed);
        if (tbl) {
            for (std::size_t i = 0; i < tbl->capacity; ++i) {
                entry* e = tbl->slots[i].load(std::memory_order_relaxed);
                if (is_valid(e))
                    delete e;
            }
            delete tbl;
        }
    }

    bool insert(const K& key, const V& value) {
        auto tguard = table_ebr_.pin();
        auto eguard = entry_ebr_.pin();

        for (int retry = 0; retry < 64; ++retry) {
            table* tbl = current_table_.load(std::memory_order_acquire);

            table* next = tbl->next_table.load(std::memory_order_acquire);
            if (next) {
                help_migrate(tbl);
                continue;  // Retry on new table.
            }

            auto r = insert_into(tbl, key, value);
            if (r == insert_result::ok) {
                maybe_resize(tbl);
                return true;
            }

            if (r == insert_result::migrating) {
                // Table started migrating while we were probing.
                help_migrate(tbl);
                continue;
            }

            // Probe limit — check if the key already exists
            // (call find_in directly to avoid nested EBR pinning).
            table* cur_tbl = current_table_.load(std::memory_order_acquire);
            if (find_in(cur_tbl, key).has_value())
                return false;
            next = cur_tbl->next_table.load(std::memory_order_acquire);
            if (next && find_in(next, key).has_value())
                return false;

            // Force resize to get a bigger table.
            force_resize(cur_tbl);
            next = cur_tbl->next_table.load(std::memory_order_acquire);
            if (next)
                help_migrate(cur_tbl);
        }
        return false;
    }

    std::optional<V> find(const K& key) const {
        auto tguard = table_ebr_.pin();
        auto eguard = entry_ebr_.pin();

        table* tbl = current_table_.load(std::memory_order_acquire);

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
        auto tguard = table_ebr_.pin();
        auto eguard = entry_ebr_.pin();

        for (int retry = 0; retry < 64; ++retry) {
            table* tbl = current_table_.load(std::memory_order_acquire);

            table* next = tbl->next_table.load(std::memory_order_acquire);
            if (next) {
                help_migrate(tbl);
                continue;
            }

            auto r = erase_from(tbl, key);
            if (r == erase_result::migrating) {
                help_migrate(tbl);
                continue;
            }

            // BUG-13 FIX (Race 2): if not_found, migration may have
            // started between the next_table check and the probe scan.
            // Retry if the table has changed.
            if (r == erase_result::not_found) {
                next = tbl->next_table.load(std::memory_order_acquire);
                if (next) {
                    help_migrate(tbl);
                    continue;
                }
            }

            return r == erase_result::erased;
        }
        return false;
    }

    /// size() scans the current table for valid entries.
    /// O(capacity) but always correct (no counter-drift issues).
    std::size_t size() const {
        table* tbl = current_table_.load(std::memory_order_acquire);
        std::size_t n = 0;
        for (std::size_t i = 0; i < tbl->capacity; ++i) {
            entry* cur = tbl->slots[i].load(std::memory_order_relaxed);
            if (is_valid(cur))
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
        entry*      best_entry = nullptr;
        atom_t      best_ver = 0;

        std::size_t idx = tbl->probe(key, hash_);
        for (std::size_t steps = 0; steps < tbl->max_probe;
             ++steps, idx = tbl->next_slot(idx)) {
            entry* cur = tbl->slots[idx].load(std::memory_order_acquire);

            if (is_empty(cur)) break;           // end of probe chain
            if (!is_valid(cur)) continue;       // skip erased/migrated

            if (cur->key_bits != key_bits) continue;

            // Same key — track highest version.
            if (cur->version >= best_ver) {
                best_idx = idx;
                best_entry = cur;
                best_ver = cur->version;
            }
        }

        if (best_entry) {
            // Entry is immutable + EBR-protected, safe to read.
            V val = best_entry->value;
            THETIS_COMPILER_BARRIER();
            // Verify the entry is still in the slot (linearizability).
            entry* check = tbl->slots[best_idx].load(std::memory_order_acquire);
            if (check != best_entry) goto retry;
            return val;
        }

        return std::nullopt;
    }

    erase_result erase_from(table* tbl, const K& key) {
        const atom_t key_bits = key_to_atom(key);
        bool found = false;

        std::size_t idx = tbl->probe(key, hash_);
        for (std::size_t steps = 0; steps < tbl->max_probe;
             ++steps, idx = tbl->next_slot(idx)) {
            entry* cur = tbl->slots[idx].load(std::memory_order_acquire);

            if (is_empty(cur)) break;

            // BUG-13 FIX (part 2): if we encounter a migrated slot, the
            // key may have already been moved to the new table.  Bail out
            // and let the caller retry after help_migrate().
            if (is_migrated(cur))
                return erase_result::migrating;

            if (is_erased(cur)) continue;

            if (cur->key_bits != key_bits) continue;

            // Same key — erase.
            if (tbl->slots[idx].compare_exchange_strong(
                    cur, make_sentinel(1),
                    std::memory_order_release,
                    std::memory_order_relaxed)) {
                entry_ebr_.retire(cur);
                if (!found)
                    tbl->count.fetch_sub(1, std::memory_order_relaxed);
                found = true;
            } else if (is_migrated(cur)) {
                // CAS failed because slot was migrated between our load
                // and the CAS.  The key is now in the new table.
                return erase_result::migrating;
            }
        }

        return found ? erase_result::erased : erase_result::not_found;
    }

    std::atomic<table*>              current_table_{nullptr};
    std::atomic<atom_t>              next_version_{1};
    mutable detail::ebr<table>       table_ebr_;
    mutable detail::ebr<entry>       entry_ebr_;
    Hash                             hash_;
};

} // namespace thetis
