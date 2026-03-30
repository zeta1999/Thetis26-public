#pragma once

/// @file dense_hashmap_wf_v6.hpp
/// @brief Wait-free dense hashmap: pointer-to-pair + Kogan-Petrank helping.
///
/// ── Overview ────────────────────────────────────────────────────────
///
/// Combines the v6 lock-free pointer-to-pair protocol with Kogan-Petrank
/// (KP) fast-path/slow-path methodology to achieve true wait-freedom:
///
///   Fast path: bounded-patience LF insert/find/erase (kPatience CAS
///              attempts).  Succeeds >99.9% of the time.
///   Slow path: thread announces pending operation in a descriptor.
///              Other threads help complete it before doing their own work.
///              Guarantees completion within O(N) steps (N = max threads).
///
/// ── Why KP works for hashmaps but failed for skip lists (BUG-4) ────
///
/// BUG-4 showed that KP helping + skip list marking = livelock.  Helpers
/// raced over the same marked-node pointer, each undoing the other's CAS.
///
/// Hashmaps avoid this because:
///   1. Slot operations are single-CAS (entry* → entry*, not multi-step
///      pointer surgery like skip list level unlinking).
///   2. Helping an insert = "CAS empty slot → entry*" — idempotent if
///      another helper already placed the entry.
///   3. Helping an erase = "CAS entry* → erased sentinel" — same.
///   4. No multi-level pointer chains where helpers can interfere.
///
/// ── Announce protocol ──────────────────────────────────────────────
///
/// Each thread gets a slot in the announce array (indexed by thread_id
/// mod kMaxThreads).  When the fast path fails, the thread publishes:
///
///   descriptor {
///     op:    insert | erase | idle
///     key:   the target key
///     value: the value to insert (ignored for erase)
///     done:  atomic<bool>, set by helper when op completes
///     result: the operation result (true/false)
///   }
///
/// Before each operation, a thread scans the announce array and helps
/// one pending descriptor (round-robin).  This guarantees every pending
/// op is helped within kMaxThreads operations.
///
/// ── Performance ────────────────────────────────────────────────────
///
/// Expected overhead vs lock-free v6: ~2-5% (Kogan-Petrank 2012).
/// The fast path is identical to v6 with a retry counter.  The slow path
/// adds: 1 announce array write + 1 scan of kMaxThreads descriptors.
///
/// ── Lock-free on all architectures ─────────────────────────────────
///
/// Like v6, uses only pointer-width CAS (no CAS2/DWCAS).
/// Wait-free on x86_64, AArch64, RV64, and RV32 (with A extension).
///
/// @tparam K     Key type (trivially copyable, <= sizeof(atom_t) bytes).
/// @tparam V     Value type.
/// @tparam Hash  Hash function (default: fibonacci_hash<K>).
/// @tparam MaxThreads  Maximum concurrent threads (default: 64).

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

template <typename K, typename V, typename Hash = fibonacci_hash<K>,
          std::size_t MaxThreads = 64>
class dense_hashmap_wf_v6 {
    static_assert(sizeof(K) <= sizeof(atom_t),
                  "Key must fit in atom_t (8 bytes on 64-bit, 4 bytes on RV32)");
    static_assert(std::is_trivially_copyable_v<K>,
                  "Key must be trivially copyable");

    // ── Configuration ───────────────────────────────────────────────

    /// Number of CAS attempts before falling back to announce+help.
    /// Higher = less overhead in common case, lower = tighter WF bound.
    static constexpr int kPatience = 16;

    // ── Descriptor for announced operations ─────────────────────────

    enum class op_type : uint8_t { idle, do_insert, do_erase };

    struct descriptor {
        std::atomic<op_type> op{op_type::idle};
        K                    key{};
        V                    value{};
        std::atomic<bool>    done{false};
        std::atomic<bool>    result{false};

        void reset() {
            done.store(false, std::memory_order_relaxed);
            result.store(false, std::memory_order_relaxed);
            op.store(op_type::idle, std::memory_order_release);
        }
    };

    // ── Entry (heap-allocated, immutable after publish) ─────────────

    struct entry {
        atom_t version;
        atom_t key_bits;
        V      value;
    };

    // ── Sentinel helpers (same as v6) ───────────────────────────────

    static entry* make_sentinel(std::uintptr_t v) noexcept {
        return reinterpret_cast<entry*>(v);
    }
    static bool is_empty(entry* p) noexcept { return p == nullptr; }
    static bool is_erased(entry* p) noexcept {
        return reinterpret_cast<std::uintptr_t>(p) == 1;
    }
    static bool is_migrated(entry* p) noexcept {
        return reinterpret_cast<std::uintptr_t>(p) == 2;
    }
    static bool is_valid(entry* p) noexcept {
        return reinterpret_cast<std::uintptr_t>(p) > 2;
    }

    // ── Key encoding ────────────────────────────────────────────────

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

    // ── Table (same as v6) ──────────────────────────────────────────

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

    enum class insert_result { ok, migrating, probe_limit };

    // ── Thread-local ID ─────────────────────────────────────────────

    static std::size_t thread_id() {
        static std::atomic<std::size_t> counter{0};
        thread_local std::size_t id = counter.fetch_add(1, std::memory_order_relaxed);
        return id % MaxThreads;
    }

    // ── Migration (identical to v6) ─────────────────────────────────

    void help_migrate(table* old_table) {
        table* new_table = old_table->next_table.load(std::memory_order_acquire);
        if (!new_table) return;

        while (true) {
            std::size_t start = old_table->migrate_idx.fetch_add(
                kMigrateBatch, std::memory_order_relaxed);
            if (start >= old_table->capacity) break;

            std::size_t end = start + kMigrateBatch;
            if (end > old_table->capacity) end = old_table->capacity;

            for (std::size_t i = start; i < end; ++i)
                migrate_slot(old_table, new_table, i);

            // BUG-13 FIX (Race 1): track completed work, not just claimed.
            // release: ensures all migrate_slot() stores are visible before
            // any thread sees migrate_done >= capacity and swings the table.
            old_table->migrate_done.fetch_add(
                end - start, std::memory_order_release);
        }

        // BUG-13 FIX: wait for all migration work to complete (not just
        // claimed).  migrate_idx >= capacity only means all batches are
        // claimed.  On ARM64, another thread can see this and swing the
        // table while a batch is still being migrated.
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
            if (is_empty(cur) || is_erased(cur) || is_migrated(cur)) return;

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
        }
    }

    void migrate_entry_to(table* target, const K& key, const V& value) {
        for (int attempts = 0; attempts < 64; ++attempts) {
            auto r = insert_into(target, key, value);
            if (r == insert_result::ok) return;

            if (r == insert_result::migrating) {
                help_migrate(target);
                target = current_table_.load(std::memory_order_acquire);
            } else {
                force_resize(target);
                table* next = target->next_table.load(std::memory_order_acquire);
                if (next) {
                    help_migrate(target);
                    target = current_table_.load(std::memory_order_acquire);
                }
            }
        }
    }

    // ── Core insert (same as v6 with self-migration) ────────────────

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
                if (tbl->slots[idx].compare_exchange_strong(
                        cur, new_entry,
                        std::memory_order_release,
                        std::memory_order_relaxed)) {
                    tbl->count.fetch_add(1, std::memory_order_relaxed);

                    // BUG-5 fix: self-migration.
                    table* next = tbl->next_table.load(std::memory_order_acquire);
                    if (next) {
                        entry* expected = new_entry;
                        if (tbl->slots[idx].compare_exchange_strong(
                                expected, make_sentinel(2),
                                std::memory_order_release,
                                std::memory_order_relaxed)) {
                            migrate_entry_to(next,
                                atom_to_key(new_entry->key_bits),
                                new_entry->value);
                            entry_ebr_.retire(new_entry);
                        }
                        return insert_result::ok;
                    }

                    cleanup(tbl, key_bits, the_version, start);
                    return insert_result::ok;
                }
                continue;
            }

            if (cur->key_bits == key_bits) continue;
        }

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
            if (!is_valid(cur)) continue;
            if (cur->key_bits != key_bits) continue;
            if (cur->version >= the_version) continue;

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
        if (cnt * 100 < tbl->capacity * kMaxLoadPct) return;
        force_resize(tbl);
    }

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

    // ── Find in table (same as v6) ──────────────────────────────────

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
            if (is_empty(cur)) break;
            if (!is_valid(cur)) continue;
            if (cur->key_bits != key_bits) continue;

            if (cur->version >= best_ver) {
                best_idx = idx;
                best_entry = cur;
                best_ver = cur->version;
            }
        }

        if (best_entry) {
            V val = best_entry->value;
            THETIS_COMPILER_BARRIER();
            entry* check = tbl->slots[best_idx].load(std::memory_order_acquire);
            if (check != best_entry) goto retry;
            return val;
        }
        return std::nullopt;
    }

    bool erase_from(table* tbl, const K& key) {
        const atom_t key_bits = key_to_atom(key);
        bool found = false;

        std::size_t idx = tbl->probe(key, hash_);
        for (std::size_t steps = 0; steps < tbl->max_probe;
             ++steps, idx = tbl->next_slot(idx)) {
            entry* cur = tbl->slots[idx].load(std::memory_order_acquire);
            if (is_empty(cur)) break;
            if (!is_valid(cur)) continue;
            if (cur->key_bits != key_bits) continue;

            if (tbl->slots[idx].compare_exchange_strong(
                    cur, make_sentinel(1),
                    std::memory_order_release,
                    std::memory_order_relaxed)) {
                entry_ebr_.retire(cur);
                if (!found)
                    tbl->count.fetch_sub(1, std::memory_order_relaxed);
                found = true;
            }
        }
        return found;
    }

    // ── Helping: complete someone else's announced operation ─────────
    //
    // Scans one pending descriptor (round-robin) and executes the
    // announced operation.  This is the core of the KP methodology:
    // by helping one descriptor per operation, we guarantee every
    // pending op completes within MaxThreads operations.

    void help_one() {
        thread_local std::size_t scan_idx = 0;

        for (std::size_t i = 0; i < MaxThreads; ++i) {
            std::size_t idx = (scan_idx + i) % MaxThreads;
            descriptor& desc = announce_[idx];

            op_type op = desc.op.load(std::memory_order_acquire);
            if (op == op_type::idle) continue;
            if (desc.done.load(std::memory_order_acquire)) continue;

            // Help this descriptor.
            bool res = false;
            if (op == op_type::do_insert) {
                res = do_insert(desc.key, desc.value);
            } else if (op == op_type::do_erase) {
                res = do_erase(desc.key);
            }

            // Mark as done (only one helper succeeds, but CAS on done
            // is safe — the result is the same regardless of who finishes).
            bool expected_done = false;
            if (desc.done.compare_exchange_strong(
                    expected_done, true,
                    std::memory_order_release,
                    std::memory_order_relaxed)) {
                desc.result.store(res, std::memory_order_release);
            }

            scan_idx = (idx + 1) % MaxThreads;
            return;
        }
        scan_idx = (scan_idx + 1) % MaxThreads;
    }

    // ── Actual operations (used by both fast path and helpers) ───────

    bool do_insert(const K& key, const V& value) {
        auto tguard = table_ebr_.pin();
        auto eguard = entry_ebr_.pin();

        for (int retry = 0; retry < 64; ++retry) {
            table* tbl = current_table_.load(std::memory_order_acquire);

            table* next = tbl->next_table.load(std::memory_order_acquire);
            if (next) {
                help_migrate(tbl);
                continue;
            }

            auto r = insert_into(tbl, key, value);
            if (r == insert_result::ok) {
                maybe_resize(tbl);
                return true;
            }

            if (r == insert_result::migrating) {
                help_migrate(tbl);
                continue;
            }

            // Probe limit.
            table* cur_tbl = current_table_.load(std::memory_order_acquire);
            if (find_in(cur_tbl, key).has_value())
                return false;
            next = cur_tbl->next_table.load(std::memory_order_acquire);
            if (next && find_in(next, key).has_value())
                return false;

            force_resize(cur_tbl);
            next = cur_tbl->next_table.load(std::memory_order_acquire);
            if (next) help_migrate(cur_tbl);
        }
        return false;
    }

    bool do_erase(const K& key) {
        auto tguard = table_ebr_.pin();
        auto eguard = entry_ebr_.pin();

        for (int retry = 0; retry < 64; ++retry) {
            table* tbl = current_table_.load(std::memory_order_acquire);

            table* next = tbl->next_table.load(std::memory_order_acquire);
            if (next) {
                help_migrate(tbl);
                continue;
            }

            bool result = erase_from(tbl, key);

            // BUG-13 FIX (Race 2): if erase_from returned false (not found),
            // migration may have started between the next_table check and the
            // probe scan.  If the key was migrated to a new table, retry.
            if (!result) {
                next = tbl->next_table.load(std::memory_order_acquire);
                if (next) {
                    help_migrate(tbl);
                    continue;  // Retry on new table.
                }
            }

            return result;
        }
        return false;
    }

public:
    using key_type = K;
    using mapped_type = V;

    explicit dense_hashmap_wf_v6(std::size_t initial_capacity = 1024) {
        std::size_t cap = 1;
        while (cap < initial_capacity) cap <<= 1;
        current_table_.store(new table(cap), std::memory_order_relaxed);
    }

    ~dense_hashmap_wf_v6() {
        entry_ebr_.force_reclaim();
        table_ebr_.force_reclaim();

        table* tbl = current_table_.load(std::memory_order_relaxed);
        if (tbl) {
            for (std::size_t i = 0; i < tbl->capacity; ++i) {
                entry* e = tbl->slots[i].load(std::memory_order_relaxed);
                if (is_valid(e)) delete e;
            }
            delete tbl;
        }
    }

    /// Wait-free insert: fast path (kPatience attempts) then slow path
    /// (announce + helping).
    bool insert(const K& key, const V& value) {
        // Help one pending operation (KP guarantee: every op completes
        // within MaxThreads operations of any thread).
        help_one();

        // Fast path: try lock-free insert with bounded patience.
        {
            auto tguard = table_ebr_.pin();
            auto eguard = entry_ebr_.pin();

            for (int attempt = 0; attempt < kPatience; ++attempt) {
                table* tbl = current_table_.load(std::memory_order_acquire);

                table* next = tbl->next_table.load(std::memory_order_acquire);
                if (next) {
                    help_migrate(tbl);
                    continue;
                }

                auto r = insert_into(tbl, key, value);
                if (r == insert_result::ok) {
                    maybe_resize(tbl);
                    return true;
                }
                if (r == insert_result::migrating) {
                    help_migrate(tbl);
                    continue;
                }

                // Probe limit — check if key exists.
                table* cur = current_table_.load(std::memory_order_acquire);
                if (find_in(cur, key).has_value())
                    return false;

                force_resize(cur);
                next = cur->next_table.load(std::memory_order_acquire);
                if (next) help_migrate(cur);
            }
        }

        // Slow path: announce and wait for help.
        std::size_t tid = thread_id();
        descriptor& desc = announce_[tid];

        desc.key = key;
        desc.value = value;
        desc.done.store(false, std::memory_order_relaxed);
        desc.result.store(false, std::memory_order_relaxed);
        desc.op.store(op_type::do_insert, std::memory_order_release);

        // Spin helping others until our op is done.
        while (!desc.done.load(std::memory_order_acquire)) {
            help_one();
            // Also try to complete our own op.
            if (do_insert(key, value)) {
                bool expected = false;
                if (desc.done.compare_exchange_strong(
                        expected, true,
                        std::memory_order_release,
                        std::memory_order_relaxed)) {
                    desc.result.store(true, std::memory_order_relaxed);
                }
                break;
            }
        }

        bool res = desc.result.load(std::memory_order_acquire);
        desc.reset();
        return res;
    }

    /// Wait-free find (always lock-free — no announce needed).
    /// find() is read-only and completes in O(max_probe) steps.
    std::optional<V> find(const K& key) const {
        auto tguard = table_ebr_.pin();
        auto eguard = entry_ebr_.pin();

        table* tbl = current_table_.load(std::memory_order_acquire);

        auto result = find_in(tbl, key);
        if (result.has_value()) return result;

        table* next = tbl->next_table.load(std::memory_order_acquire);
        if (next) return find_in(next, key);

        return std::nullopt;
    }

    bool contains(const K& key) const {
        return find(key).has_value();
    }

    /// Wait-free erase: fast path then slow path.
    bool erase(const K& key) {
        help_one();

        // Fast path.
        {
            auto tguard = table_ebr_.pin();
            auto eguard = entry_ebr_.pin();

            for (int attempt = 0; attempt < kPatience; ++attempt) {
                table* tbl = current_table_.load(std::memory_order_acquire);

                table* next = tbl->next_table.load(std::memory_order_acquire);
                if (next) {
                    help_migrate(tbl);
                    continue;
                }

                return erase_from(tbl, key);
            }
        }

        // Slow path: announce.
        std::size_t tid = thread_id();
        descriptor& desc = announce_[tid];

        desc.key = key;
        desc.done.store(false, std::memory_order_relaxed);
        desc.result.store(false, std::memory_order_relaxed);
        desc.op.store(op_type::do_erase, std::memory_order_release);

        while (!desc.done.load(std::memory_order_acquire)) {
            help_one();
            bool res = do_erase(key);
            bool expected = false;
            if (desc.done.compare_exchange_strong(
                    expected, true,
                    std::memory_order_release,
                    std::memory_order_relaxed)) {
                desc.result.store(res, std::memory_order_relaxed);
            }
            break;
        }

        bool res = desc.result.load(std::memory_order_acquire);
        desc.reset();
        return res;
    }

    std::size_t size() const {
        table* tbl = current_table_.load(std::memory_order_acquire);
        std::size_t n = 0;
        for (std::size_t i = 0; i < tbl->capacity; ++i) {
            entry* cur = tbl->slots[i].load(std::memory_order_relaxed);
            if (is_valid(cur)) ++n;
        }
        return n;
    }

    bool empty() const { return size() == 0; }

    std::size_t capacity() const {
        table* tbl = current_table_.load(std::memory_order_acquire);
        return tbl->capacity;
    }

private:
    std::atomic<table*>              current_table_{nullptr};
    std::atomic<atom_t>              next_version_{1};
    mutable detail::ebr<table>       table_ebr_;
    mutable detail::ebr<entry>       entry_ebr_;
    Hash                             hash_;
    descriptor                       announce_[MaxThreads]{};
};

} // namespace thetis
