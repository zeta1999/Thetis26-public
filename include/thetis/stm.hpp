#pragma once

/// @file stm.hpp
/// @brief Wait-free Software Transactional Memory (OneFile-WF algorithm).
///
/// ── Algorithm ────────────────────────────────────────────────────
///
/// OneFile-WF (Ramalhete, Correia, Felber, Cohen — DSN 2019) is a
/// word-based redo-log STM with wait-free progress. It maintains a
/// SINGLE replica of data (unlike Herlihy's 2N-replica universal
/// construction) and uses DCAS (cmpxchg16b on x86_64) for commit.
///
/// Each transactional variable (tmtype<T>) stores 128 bits:
///   [val: uint64_t | seq: uint64_t]
/// DCAS atomically updates both val AND seq in one instruction.
///
/// Global state:
///   curTx = {seq: uint54, tid: uint10} — packed in one uint64_t
///   operations[N] — announced transaction lambdas (one per thread)
///   results[N]    — transaction return values (one per thread)
///
/// Three-phase commit:
///   1. Transform: execute user lambda, buffer writes in WriteSet
///   2. Commit:    CAS curTx from {seq, old_tid} to {seq+1, my_tid}
///   3. Apply:     DCAS each WriteSet entry to actual data
///
/// Wait-free helping:
///   When a thread wins the curTx CAS, it calls transformAll() which
///   executes ALL pending thread operations into one combined WriteSet.
///   Results are written to results[tid]. Guarantee: within 3 sequence
///   advances, every announced operation is completed.
///
/// ── Why it works ─────────────────────────────────────────────────
///
/// All write transactions are totally ordered by curTx.seq. This
/// eliminates the need for read-set validation (unlike TL2). Each
/// pload() simply checks if the variable's seq is newer than curTx —
/// if so, the transaction is stale and aborts immediately.
///
/// The helping mechanism ensures wait-freedom: thread A announces
/// its lambda in operations[A]. Any thread B that wins curTx calls
/// transformAll(), executing A's lambda and storing the result in
/// results[A]. Thread A checks results[A].seq > operations[A].seq
/// to know its transaction completed.
///
/// ── Tradeoffs ────────────────────────────────────────────────────
///
/// Pros:
///   - Wait-free progress (bounded by O(N) where N = max threads)
///   - Deterministic tail latency (no lock convoys)
///   - No read-set needed (serialized commits make reads self-validating)
///   - ~800 LOC (compact, auditable)
///
/// Cons:
///   - Write transactions are fully serialized (one commit at a time)
///   - Requires DWCAS: x86_64 (cmpxchg16b) or AArch64 (LDXP/STXP)
///   - tmtype<T> limited to types fitting in 64 bits
///   - ~100 KB per-thread memory for WriteSet
///   - No disjoint-access parallelism
///
/// ── Memory ordering ──────────────────────────────────────────────
///
/// curTx:   acquire load, acq_rel CAS (serialization point)
/// tmtype:  acquire load on val+seq, DCAS (full barrier on x86)
/// request: release store, acquire load (commit/help synchronization)
/// he[]:    release store, acquire load (hazard era protection)
///
/// ── Platform support ───────────────────────────────────────────
///
/// Supported:   x86_64 (cmpxchg16b), AArch64 (LDXP/STXP)
/// Unsupported: RISC-V (RV32/RV64), Xtensa (ESP32)
///
/// RISC-V has no 128-bit atomic instructions (the A extension provides
/// only word-width AMOs and LR/SC). A software-emulated DCAS via
/// LR/SC on two separate words would NOT be atomic — the two operations
/// can be interleaved by other threads, violating the fundamental
/// guarantee that tmtype<T> val+seq are updated as a single atomic unit.
/// A lock-based DCAS emulation (e.g., hashed spinlocks) would destroy
/// the wait-free progress guarantee and add unbounded latency.
///
/// Reference: Ramalhete, Correia, Felber, Cohen. "OneFile: A Wait-Free
/// Persistent Transactional Memory." DSN 2019.
/// Source: https://github.com/pramalhe/OneFile (MIT License)

#if !defined(__x86_64__) && !defined(_M_X64) && !defined(__aarch64__) && !defined(_M_ARM64)
#error "thetis/stm.hpp requires DWCAS (x86_64 cmpxchg16b or AArch64 LDXP/STXP)"
#endif

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include "detail/atomic_types.hpp"

// C++20 atomic::wait/notify_all polyfill for platforms whose libc++ lacks it
// (FreeBSD, NetBSD).  Falls back to yield-spinning — correct but less efficient.
#if defined(__cpp_lib_atomic_wait) && __cpp_lib_atomic_wait >= 201907L
#define THETIS_ATOMIC_WAIT(atom, old, mo) (atom).wait((old), (mo))
#define THETIS_ATOMIC_NOTIFY_ALL(atom)    (atom).notify_all()
#else
#define THETIS_ATOMIC_WAIT(atom, old, mo) \
    do { while ((atom).load((mo)) == (old)) std::this_thread::yield(); } while (0)
#define THETIS_ATOMIC_NOTIFY_ALL(atom)    ((void)0)
#endif

#if defined(__x86_64__) || defined(_M_X64)
# include "detail/atomic_x86_64.hpp"
#elif defined(__aarch64__) || defined(_M_ARM64)
# include "detail/atomic_aarch64.hpp"
#endif

namespace thetis::stm {

// ── Configuration ───────────────────────────────────────────────────────────

/// Maximum registered threads. Thread IDs are 10 bits → hard max 1024.
static constexpr int kMaxThreads = 128;
/// Maximum stores per transaction.
static constexpr uint64_t kMaxStores = 4096;
/// Hash buckets for WriteSet lookup acceleration.
static constexpr uint64_t kHashBuckets = 512;
/// Maximum allocations per transaction (tmNew calls).
static constexpr uint64_t kMaxAllocs = 1024;
/// Maximum retires per transaction (tmDelete calls).
static constexpr uint64_t kMaxRetires = 1024;

// ── Sequence/TID encoding ───────────────────────────────────────────────────

/// Pack {seq, tid} → uint64_t. Low 10 bits = tid, upper 54 bits = seq.
inline uint64_t pack_tx(uint64_t seq, uint64_t tid) noexcept {
    return (seq << 10) | tid;
}
inline uint64_t tx_seq(uint64_t tx) noexcept { return tx >> 10; }
inline uint64_t tx_tid(uint64_t tx) noexcept { return tx & 0x3FF; }

// ── Thread registry ─────────────────────────────────────────────────────────

class thread_registry {
    alignas(128) std::atomic<bool> used_[kMaxThreads];
    alignas(128) std::atomic<int>  max_tid_{-1};

public:
    thread_registry() {
        for (int i = 0; i < kMaxThreads; ++i)
            used_[i].store(false, std::memory_order_relaxed);
    }

    /// Wait-free bounded (by kMaxThreads).
    int acquire() {
        for (int tid = 0; tid < kMaxThreads; ++tid) {
            if (used_[tid].load(std::memory_order_acquire)) continue;
            bool unused = false;
            if (!used_[tid].compare_exchange_strong(unused, true)) continue;
            int cur = max_tid_.load();
            while (cur <= tid) {
                max_tid_.compare_exchange_strong(cur, tid + 1);
                cur = max_tid_.load();
            }
            return tid;
        }
        assert(false && "too many threads for STM");
        return -1;
    }

    void release(int tid) {
        used_[tid].store(false, std::memory_order_release);
    }

    uint64_t max_threads() const {
        return static_cast<uint64_t>(max_tid_.load(std::memory_order_acquire));
    }
};

// ── Hazard Eras ─────────────────────────────────────────────────────────────

/// Base class for objects tracked by Hazard Eras.
struct tm_base {
    uint64_t new_era{0};
    uint64_t del_era{0};
};

/// Type-erased deletable for rollback on abort.
struct deletable {
    void* obj{nullptr};
    void (*reclaim)(void*){nullptr};
};

/// std::function wrapper tracked by Hazard Eras.
struct trans_func : public tm_base {
    std::function<uint64_t()> func;
    template <typename F>
    explicit trans_func(F&& f) : func(std::forward<F>(f)) {}
};

/// Hazard Eras memory reclamation (wait-free).
/// Uses curTx.seq as the global era clock.
class hazard_eras {
    static constexpr uint64_t kNoEra = 0;
    static constexpr int kClPad = 128 / static_cast<int>(sizeof(std::atomic<uint64_t>));

    alignas(128) std::atomic<uint64_t>  he_[kMaxThreads * kClPad];
    alignas(128) std::vector<tm_base*>  retired_[kMaxThreads * kClPad];
    alignas(128) std::vector<trans_func*> retired_tx_[kMaxThreads * kClPad];

public:
    hazard_eras() {
        for (int i = 0; i < kMaxThreads; ++i) {
            he_[i * kClPad].store(kNoEra, std::memory_order_relaxed);
            retired_[i * kClPad].reserve(kMaxThreads);
            retired_tx_[i * kClPad].reserve(kMaxThreads);
        }
    }

    ~hazard_eras() {
        for (int i = 0; i < kMaxThreads; ++i) {
            for (auto* p : retired_[i * kClPad]) std::free(p);
            for (auto* p : retired_tx_[i * kClPad]) delete p;
        }
    }

    void clear(int tid) {
        he_[tid * kClPad].store(kNoEra, std::memory_order_release);
    }

    void set(uint64_t tx, int tid) {
        he_[tid * kClPad].store(tx_seq(tx));
    }

    void add_retired(tm_base* obj, int tid) {
        retired_[tid * kClPad].push_back(obj);
    }

    void add_retired_tx(trans_func* tf, int tid) {
        retired_tx_[tid * kClPad].push_back(tf);
    }

    /// Wait-free bounded (by max threads).
    void clean(uint64_t cur_era, int tid, uint64_t max_threads) {
        auto& rlist = retired_[tid * kClPad];
        for (unsigned i = 0; i < rlist.size();) {
            if (can_delete(cur_era, rlist[i], max_threads)) {
                std::free(rlist[i]);
                rlist[i] = rlist.back();
                rlist.pop_back();
            } else {
                ++i;
            }
        }
        auto& txlist = retired_tx_[tid * kClPad];
        for (unsigned i = 0; i < txlist.size();) {
            if (can_delete(cur_era, txlist[i], max_threads)) {
                delete txlist[i];
                txlist[i] = txlist.back();
                txlist.pop_back();
            } else {
                ++i;
            }
        }
    }

private:
    bool can_delete(uint64_t cur_era, tm_base* obj, uint64_t max_threads) const {
        if (obj->del_era == cur_era) return false;
        for (unsigned i = 0; i < max_threads; ++i) {
            auto era = he_[i * kClPad].load(std::memory_order_acquire);
            if (era == kNoEra || era < obj->new_era || era > obj->del_era) continue;
            return false;
        }
        return true;
    }
};

// ── WriteSet ────────────────────────────────────────────────────────────────

struct write_entry {
    void*        addr{nullptr};
    uint64_t     val{0};
    write_entry* next{nullptr};
};

/// Redo log with intrusive hashmap for O(1) lookup in large transactions.
struct write_set {
    static constexpr uint64_t kArrayThreshold = 30;

    write_entry*  buckets[kHashBuckets];
    uint64_t      num_stores{0};
    write_entry   log[kMaxStores];

    write_set() {
        num_stores = 0;
        for (unsigned i = 0; i < kHashBuckets; ++i)
            buckets[i] = &log[kMaxStores - 1];
    }

    uint64_t hash(const void* addr) const noexcept {
        return (reinterpret_cast<uint64_t>(addr) >> 3) % kHashBuckets;
    }

    void add_or_replace(void* addr, uint64_t val) {
        const uint64_t h = hash(addr);
        if (num_stores < kArrayThreshold) {
            for (uint64_t i = 0; i < num_stores; ++i) {
                if (log[i].addr == addr) { log[i].val = val; return; }
            }
        } else {
            auto* be = buckets[h];
            if (be < &log[num_stores] && hash(be->addr) == h) {
                while (be) {
                    if (be->addr == addr) { be->val = val; return; }
                    be = be->next;
                }
            }
        }
        auto* e = &log[num_stores++];
        assert(num_stores < kMaxStores);
        e->addr = addr;
        e->val  = val;
        auto* be = buckets[h];
        e->next = (be < e && hash(be->addr) == h) ? be : nullptr;
        buckets[h] = e;
    }

    uint64_t lookup(const void* addr, uint64_t default_val) const {
        if (num_stores < kArrayThreshold) {
            for (uint64_t i = 0; i < num_stores; ++i) {
                if (log[i].addr == addr) return log[i].val;
            }
        } else {
            const uint64_t h = hash(addr);
            auto* be = buckets[h];
            if (be < &log[num_stores] && hash(be->addr) == h) {
                while (be) {
                    if (be->addr == addr) return be->val;
                    be = be->next;
                }
            }
        }
        return default_val;
    }

    write_set& operator=(const write_set& other) {
        num_stores = other.num_stores;
        for (uint64_t i = 0; i < num_stores; ++i) log[i] = other.log[i];
        return *this;
    }

    /// Apply all entries via DCAS. Each thread starts at a different offset.
    void apply(uint64_t seq, int tid) {
        for (uint64_t i = 0; i < num_stores; ++i) {
            auto& e = log[(static_cast<uint64_t>(tid) * 8 + i) % num_stores];
            // tmtype layout: [val: uint64_t, seq: uint64_t] = atom_big_t
            auto* pair = reinterpret_cast<atom_big_t*>(e.addr);
            atom_big_t cur = load2(pair);
            uint64_t lval = atom_low(cur);
            uint64_t lseq = atom_high(cur);
            if (lseq < seq) {
                atom_big_t expected = atom_join(lseq, lval);
                atom_big_t desired  = atom_join(seq, e.val);
                (void)cas2(pair, expected, desired);
            }
        }
    }
};

// ── Per-thread operation data ───────────────────────────────────────────────

struct op_data {
    uint64_t              cur_tx{0};
    std::atomic<uint64_t> request{0};
    uint64_t              nested{0};
    uint64_t              num_retires{0};
    tm_base*              retire_log[kMaxRetires];
    uint64_t              num_allocs{0};
    deletable             alloc_log[kMaxAllocs];
};

// ── Abort sentinel ──────────────────────────────────────────────────────────

struct aborted_tx {};
inline constexpr aborted_tx aborted_tx_exception{};

// ── Retry sentinel (Haskell-style retry/orElse) ─────────────────────────────

/// Thread-local flag set by retry(). Checked by blocking_tx / or_else_tx
/// after update_tx returns. retry() converts to aborted_tx so the STM
/// helping mechanism handles it normally (abort + retry the batch).
struct retry_requested {};

// ── Forward declarations for tmtype ─────────────────────────────────────────

class onefile_wf;

// ── tmtype<T> ───────────────────────────────────────────────────────────────
///
/// Transactional variable. Stores value + sequence number as a 128-bit
/// pair, updated atomically via DCAS.
///
/// Layout (16 bytes, 16-byte aligned):
///   bytes [0:7]  = val  (the actual value, cast to uint64_t)
///   bytes [8:15] = seq  (version number, matches curTx.seq when committed)
///
/// Constraint: T must fit in 64 bits (pointers, integers, floats via memcpy).

template <typename T>
struct tmtype {
    static_assert(sizeof(T) <= sizeof(uint64_t),
                  "tmtype<T>: T must fit in 64 bits");

    alignas(16) std::atomic<uint64_t> val;
    std::atomic<uint64_t> seq{1};

    tmtype() = default;
    explicit tmtype(T init) { val.store(to_u64(init), std::memory_order_relaxed); }

    // Assignment from value
    tmtype& operator=(T v) { pstore(v); return *this; }

    // Implicit conversion to T
    operator T() const { return pload(); }

    // Comparison
    bool operator==(const T& other) const { return pload() == other; }
    bool operator!=(const T& other) const { return pload() != other; }

    // For internal use: store without transaction
    void isolated_store(T v) {
        val.store(to_u64(v), std::memory_order_relaxed);
    }

    void init_as_operation() {
        val.store(0, std::memory_order_relaxed);
        seq.store(0, std::memory_order_relaxed);
    }

    void init_as_result() {
        val.store(0, std::memory_order_relaxed);
        seq.store(1, std::memory_order_relaxed);
    }

    uint64_t get_seq() const {
        return seq.load(std::memory_order_acquire);
    }

    void raw_store(T v, uint64_t s) {
        val.store(to_u64(v), std::memory_order_relaxed);
        seq.store(s, std::memory_order_release);
    }

    // Defined after onefile_wf (compilation dependency)
    inline T pload() const;
    inline bool raw_load(T& out_val, uint64_t& out_seq) const;
    inline void pstore(T v);

private:
    static uint64_t to_u64(T v) noexcept {
        uint64_t r = 0;
        // NOLINTBEGIN(bugprone-sizeof-expression)
        std::memcpy(&r, &v, sizeof(v));
        // NOLINTEND(bugprone-sizeof-expression)
        return r;
    }
    static T from_u64(uint64_t v) noexcept {
        T r{};
        // NOLINTBEGIN(bugprone-sizeof-expression)
        std::memcpy(&r, &v, sizeof(r));
        // NOLINTEND(bugprone-sizeof-expression)
        return r;
    }
};

// ── Global state (inline for header-only) ───────────────────────────────────

inline thread_local op_data* tl_opdata{nullptr};
inline thread_local bool     tl_is_read_only{false};
inline thread_local int      tl_tid{-1};

inline thread_registry& global_registry() {
    static thread_registry reg;
    return reg;
}

// Auto-deregister on thread exit
struct thread_guard {
    int tid{-1};
    ~thread_guard() {
        if (tid >= 0) global_registry().release(tid);
    }
};
inline thread_local thread_guard tl_guard;

inline int get_tid() {
    if (tl_tid >= 0) return tl_tid;
    tl_tid = global_registry().acquire();
    tl_guard.tid = tl_tid;
    return tl_tid;
}

// ── OneFileWF engine ────────────────────────────────────────────────────────

class onefile_wf {
    static constexpr int kMaxReadTries = 4;

    hazard_eras                 he_;
    op_data*                    op_data_;
    tmtype<trans_func*>*        operations_;
    tmtype<uint64_t>*           results_;

public:
    alignas(128) std::atomic<uint64_t> cur_tx{pack_tx(1, 0)};
    write_set*                  write_sets_;

    onefile_wf() {
        op_data_    = new op_data[kMaxThreads];
        write_sets_ = new write_set[kMaxThreads];
        operations_ = new tmtype<trans_func*>[kMaxThreads];
        results_    = new tmtype<uint64_t>[kMaxThreads];
        for (int i = 0; i < kMaxThreads; ++i) {
            operations_[i].init_as_operation();
            results_[i].init_as_result();
        }
    }

    ~onefile_wf() {
        delete[] op_data_;
        delete[] write_sets_;
        delete[] operations_;
        delete[] results_;
    }

    onefile_wf(const onefile_wf&) = delete;
    onefile_wf& operator=(const onefile_wf&) = delete;

    // ── Update transaction (wait-free) ──────────────────────────────────

    /// Execute a mutative transaction. Wait-free: bounded by O(N) steps.
    template <typename R, typename F>
    R update_tx(F&& func) {
        const int tid = get_tid();
        auto& myopd = op_data_[tid];
        if (myopd.nested > 0) return func();
        inner_update_tx(myopd,
            new trans_func([f = std::forward<F>(func)]() -> uint64_t {
                uint64_t r = 0;
                auto result = f();
                std::memcpy(&r, &result, sizeof(result));
                return r;
            }), tid);
        R ret{};
        uint64_t raw = static_cast<uint64_t>(results_[tid]);
        std::memcpy(&ret, &raw, sizeof(R));
        return ret;
    }

    /// Void update transaction.
    template <typename F>
    void update_tx_void(F&& func) {
        const int tid = get_tid();
        auto& myopd = op_data_[tid];
        if (myopd.nested > 0) { func(); return; }
        inner_update_tx(myopd,
            new trans_func([f = std::forward<F>(func)]() -> uint64_t {
                f(); return 0;
            }), tid);
    }

    // ── Read transaction ────────────────────────────────────────────────

    /// Execute a read-only transaction. Lock-free (up to kMaxReadTries),
    /// then falls back to update_tx for wait-free guarantee.
    template <typename R, typename F>
    R read_tx(F&& func) {
        const int tid = get_tid();
        auto& myopd = op_data_[tid];
        if (myopd.nested > 0) return func();
        ++myopd.nested;
        tl_opdata = &myopd;
        tl_is_read_only = true;
        R retval{};
        write_sets_[tid].num_stores = 0;
        myopd.num_allocs = 0;
        myopd.num_retires = 0;
        for (int iter = 0; iter < kMaxReadTries; ++iter) {
            myopd.cur_tx = cur_tx.load(std::memory_order_acquire);
            help_apply(myopd.cur_tx, tid);
            he_.set(myopd.cur_tx, tid);
            write_sets_[tid].num_stores = 0;
            if (myopd.cur_tx != cur_tx.load()) continue;
            try {
                retval = func();
            } catch (aborted_tx&) {
                continue;
            }
            --myopd.nested;
            tl_opdata = nullptr;
            he_.clear(tid);
            return retval;
        }
        --myopd.nested;
        // Fallback: use update_tx_void with captured result to avoid
        // the uint64_t packing limitation (R may be > 8 bytes).
        // Heap-allocate the result to avoid cross-thread stack access
        // when the helping mechanism executes this lambda.
        auto result_box = std::make_unique<R>();
        R* rp = result_box.get();
        update_tx_void([rp, f = std::forward<F>(func)] { *rp = f(); });
        return std::move(*result_box);
    }

    // ── Transactional allocation ────────────────────────────────────────

    template <typename T, typename... Args>
    T* tm_new(Args&&... args) {
        auto* ptr = static_cast<T*>(std::malloc(sizeof(T)));
        new (ptr) T(std::forward<Args>(args)...);
        if constexpr (std::is_base_of_v<tm_base, T>) {
            ptr->new_era = tx_seq(cur_tx.load(std::memory_order_acquire));
        }
        if (tl_opdata) {
            assert(tl_opdata->num_allocs < kMaxAllocs);
            auto& d = tl_opdata->alloc_log[tl_opdata->num_allocs++];
            d.obj = ptr;
            d.reclaim = [](void* o) {
                static_cast<T*>(o)->~T();
                std::free(o);
            };
        }
        return ptr;
    }

    template <typename T>
    void tm_delete(T* obj) {
        if (!obj) return;
        obj->~T();
        if (!tl_opdata) { std::free(obj); return; }
        assert(tl_opdata->num_retires < kMaxRetires);
        static_assert(std::is_base_of_v<tm_base, T>,
                      "tm_delete requires T derived from tm_base");
        tl_opdata->retire_log[tl_opdata->num_retires++] = obj;
    }

    // ── Access to write_sets for tmtype ─────────────────────────────────

    write_set& ws(int tid) { return write_sets_[tid]; }

    // ── Non-helping update (for retry/orElse) ────────────────────────────
    //
    // Like update_tx, but does NOT announce the operation for helping.
    // The lambda is executed only by the calling thread — safe for retry()
    // which captures mutable state on the caller's stack.
    //
    // Lock-free (not wait-free): the CAS on curTx may fail and retry.
    // Acceptable for blocking_tx — a blocking operation is inherently
    // not wait-free.

    template <typename R, typename F>
    std::pair<R, bool> try_update_no_help(F&& func) {
        const int tid = get_tid();
        auto& myopd = op_data_[tid];
        if (myopd.nested > 0) {
            // Already in a transaction — just execute directly
            try { return {func(), false}; }
            catch (retry_requested&) { return {R{}, true}; }
        }
        ++myopd.nested;
        tl_opdata = &myopd;

        R result{};
        bool retried = false;

        for (int iter = 0; iter < 4; ++iter) {
            tl_is_read_only = true;
            delete_allocs(myopd);
            write_sets_[tid].num_stores = 0;
            myopd.num_retires = 0;
            myopd.cur_tx = cur_tx.load(std::memory_order_acquire);
            help_apply(myopd.cur_tx, tid);
            write_sets_[tid].num_stores = 0;
            he_.set(myopd.cur_tx, tid);
            if (myopd.cur_tx != cur_tx.load()) continue;

            try {
                result = func();
            } catch (aborted_tx&) {
                continue;
            } catch (retry_requested&) {
                retried = true;
                write_sets_[tid].num_stores = 0;
                break;
            }

            // Commit writes
            if (write_sets_[tid].num_stores == 0 && myopd.num_retires == 0)
                break;
            if (myopd.cur_tx != cur_tx.load(std::memory_order_acquire))
                continue;
            uint64_t seq = tx_seq(myopd.cur_tx);
            uint64_t new_tx = pack_tx(seq + 1, static_cast<uint64_t>(tid));
            myopd.request.store(new_tx, std::memory_order_release);
            uint64_t lcur = myopd.cur_tx;
            if (cur_tx.compare_exchange_strong(lcur, new_tx)) {
                THETIS_ATOMIC_NOTIFY_ALL(cur_tx);  // Wake blocking_tx waiters
                help_apply(new_tx, tid);
                retire_from_log(myopd, tid);
                myopd.num_allocs = 0;
                break;
            }
        }

        delete_allocs(myopd);
        tl_opdata = nullptr;
        --myopd.nested;
        he_.clear(tid);
        return {result, retried};
    }

    // Void version
    template <typename F>
    bool try_update_no_help_void(F&& func) {
        auto [_, retried] = try_update_no_help<int>(
            [&func]() -> int { func(); return 0; });
        return retried;
    }

private:
    // ── Core wait-free helping ──────────────────────────────────────────

    void inner_update_tx(op_data& myopd, trans_func* funcptr, int tid) {
        ++myopd.nested;
        uint64_t first_era = tx_seq(cur_tx.load(std::memory_order_acquire));
        operations_[tid].raw_store(funcptr, results_[tid].get_seq());
        tl_opdata = &myopd;
        for (;;) {
            tl_is_read_only = true;
            delete_allocs(myopd);
            write_sets_[tid].num_stores = 0;
            myopd.num_retires = 0;
            myopd.cur_tx = cur_tx.load(std::memory_order_acquire);
            // Help-apply BEFORE checking result so the DCAS for
            // results_[tid] is applied before we test it.
            help_apply(myopd.cur_tx, tid);
            if (results_[tid].get_seq() > operations_[tid].get_seq()) break;
            write_sets_[tid].num_stores = 0;
            he_.set(myopd.cur_tx, tid);
            if (myopd.cur_tx != cur_tx.load()) continue;
            try {
                if (!transform_all(myopd.cur_tx, tid)) continue;
            } catch (aborted_tx&) { continue; }
            if (commit_tx(myopd, tid)) break;
        }
        delete_allocs(myopd);
        tl_opdata = nullptr;
        --myopd.nested;
        he_.clear(tid);
        retire_func(tid, funcptr, first_era);
    }

    bool commit_tx(op_data& myopd, int tid) {
        if (write_sets_[tid].num_stores == 0 && myopd.num_retires == 0)
            return true;
        if (myopd.cur_tx != cur_tx.load(std::memory_order_acquire))
            return false;
        uint64_t seq = tx_seq(myopd.cur_tx);
        uint64_t new_tx = pack_tx(seq + 1, static_cast<uint64_t>(tid));
        myopd.request.store(new_tx, std::memory_order_release);
        uint64_t lcur = myopd.cur_tx;
        if (!cur_tx.compare_exchange_strong(lcur, new_tx))
            return false;
        THETIS_ATOMIC_NOTIFY_ALL(cur_tx);  // Wake blocking_tx waiters
        help_apply(new_tx, tid);
        retire_from_log(myopd, tid);
        myopd.num_allocs = 0;
        return true;
    }

    void help_apply(uint64_t lcur_tx, int tid) {
        const auto idx = static_cast<int>(tx_tid(lcur_tx));
        const uint64_t seq = tx_seq(lcur_tx);
        auto& opd = op_data_[idx];
        if (lcur_tx != opd.request.load(std::memory_order_acquire)) return;
        if (idx != tid) {
            write_sets_[tid] = write_sets_[idx];
            he_.set(lcur_tx, tid);
            if (lcur_tx != cur_tx.load()) return;
            if (lcur_tx != opd.request.load(std::memory_order_acquire)) return;
        }
        write_sets_[tid].apply(seq, tid);
        uint64_t new_req = pack_tx(seq + 1, static_cast<uint64_t>(idx));
        if (idx == tid) {
            opd.request.store(new_req, std::memory_order_release);
        } else {
            uint64_t exp = lcur_tx;
            opd.request.compare_exchange_strong(exp, new_req);
        }
    }

    bool transform_all(uint64_t lcur_tx, [[maybe_unused]] int tid) {
        for (unsigned i = 0; i < global_registry().max_threads(); ++i) {
            trans_func* txfunc{};
            uint64_t res{}, op_seq{}, res_seq{};
            if (!operations_[i].raw_load(txfunc, op_seq)) continue;
            if (!results_[i].raw_load(res, res_seq)) continue;
            if (res_seq > op_seq) continue;
            if (lcur_tx != cur_tx.load(std::memory_order_acquire)) return false;
            results_[i] = txfunc->func();
        }
        return true;
    }

    void delete_allocs(op_data& myopd) {
        for (unsigned i = 0; i < myopd.num_allocs; ++i)
            myopd.alloc_log[i].reclaim(myopd.alloc_log[i].obj);
        myopd.num_allocs = 0;
    }

    void retire_from_log(op_data& myopd, int tid) {
        uint64_t lseq = tx_seq(cur_tx.load(std::memory_order_acquire));
        for (unsigned i = 0; i < myopd.num_retires; ++i) {
            myopd.retire_log[i]->del_era = lseq;
            he_.add_retired(myopd.retire_log[i], tid);
        }
        he_.clean(lseq, tid, global_registry().max_threads());
        myopd.num_retires = 0;
    }

    void retire_func(int tid, trans_func* f, uint64_t first_era) {
        f->new_era = first_era;
        f->del_era = tx_seq(cur_tx.load(std::memory_order_acquire)) + 1;
        he_.add_retired_tx(f, tid);
    }
};

// ── Global STM instance ─────────────────────────────────────────────────────

inline onefile_wf& global_stm() {
    static onefile_wf instance;
    return instance;
}

// ── tmtype method definitions (depend on global_stm()) ──────────────────────

template <typename T>
T tmtype<T>::pload() const {
    uint64_t lval = val.load(std::memory_order_acquire);
    if (!tl_opdata) return from_u64(lval);
    uint64_t lseq = seq.load(std::memory_order_acquire);
    if (lseq > tx_seq(tl_opdata->cur_tx)) throw aborted_tx_exception;
    if (tl_is_read_only) return from_u64(lval);
    return from_u64(global_stm().ws(tl_tid).lookup(this, lval));
}

template <typename T>
bool tmtype<T>::raw_load(T& out_val, uint64_t& out_seq) const {
    out_seq = seq.load(std::memory_order_acquire);
    out_val = from_u64(val.load(std::memory_order_acquire));
    return (out_seq == seq.load(std::memory_order_acquire));
}

template <typename T>
void tmtype<T>::pstore(T v) {
    if (!tl_opdata) {
        val.store(to_u64(v), std::memory_order_relaxed);
    } else {
        if (tl_is_read_only) tl_is_read_only = false;
        global_stm().ws(tl_tid).add_or_replace(
            const_cast<tmtype<T>*>(this), to_u64(v));
    }
}

// ── User-facing API ─────────────────────────────────────────────────────────

/// Execute a mutative transaction. Wait-free.
/// Usage: auto val = update_tx<int>([&] { a.pstore(1); return a.pload(); });
template <typename R, typename F>
R update_tx(F&& func) {
    return global_stm().update_tx<R>(std::forward<F>(func));
}

/// Execute a void mutative transaction. Wait-free.
template <typename F>
void update_tx(F&& func) {
    global_stm().update_tx_void(std::forward<F>(func));
}

/// Execute a read-only transaction. Lock-free, falls back to wait-free.
template <typename R, typename F>
R read_tx(F&& func) {
    return global_stm().read_tx<R>(std::forward<F>(func));
}

/// Allocate an object within a transaction.
template <typename T, typename... Args>
T* tm_new(Args&&... args) {
    return global_stm().tm_new<T>(std::forward<Args>(args)...);
}

/// Retire an object within a transaction (freed after all readers finish).
template <typename T>
void tm_delete(T* obj) {
    global_stm().tm_delete(obj);
}

// ── retry / orElse (Haskell-style composability) ─────────────────────────────
///
/// retry() signals that a transaction's precondition is not met. The thread
/// blocks until some transactional variable changes, then re-executes.
///
/// or_else(f1, f2) tries f1; if f1 retries, rolls back f1's writes and
/// tries f2. If both retry, blocks until state changes.
///
/// Implementation: retry() sets tl_retry_flag (thread-local) and throws
/// aborted_tx_exception. This integrates cleanly with OneFile-WF's helping
/// mechanism — a helper thread executing our lambda sees an abort (normal),
/// and only the originating thread checks tl_retry_flag afterward.
///
/// No mutable captured references cross thread boundaries — the only
/// shared state is the tmtype variables themselves (DCAS-protected).
///
/// Example: blocking queue
///   auto item = blocking_tx<int>([&] {
///       auto head = queue_head.pload();
///       if (head == EMPTY) retry();     // block until non-empty
///       queue_head.pstore(head + 1);
///       return queue_data[head].pload();
///   });
///
/// Example: or_else (try queue A, else queue B)
///   auto item = or_else_tx<int>(
///       [&] { return take_from(queue_a); },
///       [&] { return take_from(queue_b); }
///   );

/// Signal that the current transaction should retry when state changes.
/// Must be called inside a blocking_tx or or_else_tx lambda.
[[noreturn]] inline void retry() {
    throw retry_requested{};
}

/// Blocking update transaction with retry support.
/// Re-executes func until it completes without calling retry().
/// When retry() is called, blocks until curTx advances (some
/// transaction committed → state may have changed), then re-executes.
///
/// Uses try_update_no_help internally — the lambda is NOT announced
/// for helping (safe for retry, which accesses caller-local state).
/// Lock-free, not wait-free — acceptable for a blocking operation.
template <typename R, typename F>
R blocking_tx(F&& func) {
    for (;;) {
        uint64_t snap = global_stm().cur_tx.load(std::memory_order_acquire);

        auto [result, retried] =
            global_stm().try_update_no_help<R>(std::forward<F>(func));

        if (!retried) return result;

        // Block until any transaction commits (C++20 atomic wait).
        // Imprecise (wakes on ANY commit), but correct and simple.
        THETIS_ATOMIC_WAIT(global_stm().cur_tx, snap, std::memory_order_acquire);
    }
}

/// Void blocking update transaction.
template <typename F>
void blocking_tx_void(F&& func) {
    for (;;) {
        uint64_t snap = global_stm().cur_tx.load(std::memory_order_acquire);

        bool retried =
            global_stm().try_update_no_help_void(std::forward<F>(func));

        if (!retried) return;
        THETIS_ATOMIC_WAIT(global_stm().cur_tx, snap, std::memory_order_acquire);
    }
}

/// Try f1; if it calls retry(), try f2. If both retry, block.
template <typename R, typename F1, typename F2>
R or_else_tx(F1&& f1, F2&& f2) {
    for (;;) {
        uint64_t snap = global_stm().cur_tx.load(std::memory_order_acquire);

        auto [r1, retry1] =
            global_stm().try_update_no_help<R>(std::forward<F1>(f1));
        if (!retry1) return r1;

        auto [r2, retry2] =
            global_stm().try_update_no_help<R>(std::forward<F2>(f2));
        if (!retry2) return r2;

        THETIS_ATOMIC_WAIT(global_stm().cur_tx, snap, std::memory_order_acquire);
    }
}

/// Void or_else.
template <typename F1, typename F2>
void or_else_tx(F1&& f1, F2&& f2) {
    for (;;) {
        uint64_t snap = global_stm().cur_tx.load(std::memory_order_acquire);

        if (!global_stm().try_update_no_help_void(std::forward<F1>(f1)))
            return;
        if (!global_stm().try_update_no_help_void(std::forward<F2>(f2)))
            return;

        THETIS_ATOMIC_WAIT(global_stm().cur_tx, snap, std::memory_order_acquire);
    }
}

} // namespace thetis::stm
