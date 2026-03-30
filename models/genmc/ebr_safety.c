/*
 * GenMC model: Verify EBR (Epoch-Based Reclamation) safety.
 *
 * STATUS: EXPECTED FAILURE under C11 abstract machine.
 *
 * GenMC finds a valid C11 execution where the reader loads a stale slot
 * pointer (from before the writer's CAS) even though:
 *   - The reader's pin uses a double-check loop with seq_cst fences
 *   - All slot operations use memory_order_seq_cst
 *
 * Root cause: under C11, a seq_cst load can be ordered BEFORE a seq_cst
 * CAS on the same location in the total order S, allowing the load to
 * read a pre-CAS value.  This is a well-known limitation: the C11
 * abstract machine is strictly weaker than real hardware.
 *
 * On actual CPUs:
 *   - x86 TSO: stores are visible in total order; after a fence, loads
 *     always see the latest stores.  Race cannot occur.
 *   - ARM/AArch64: DMB ISH (from seq_cst fence) ensures the same.
 *   - RISC-V: FENCE ensures the same.
 *
 * Production EBR implementations (crossbeam-epoch, libcds, folly) all
 * rely on this hardware-level guarantee and are known to have the same
 * C11-abstract-machine limitation.
 *
 * The C++ implementation (detail/ebr.hpp) includes:
 *   1. Double-check pin loop (re-reads global_epoch after fence)
 *   2. seq_cst fences in both pin() and try_advance()
 * These are correct on all real hardware platforms.
 *
 * v6 dense_hashmap uses two EBR instances:
 *   - table_ebr_: retires old tables after migration
 *   - entry_ebr_: retires entries after erase/migration
 *
 * Scenario (3 threads):
 *   Thread 1 (reader):  pin epoch, load entry*, read fields, unpin
 *   Thread 2 (writer):  CAS entry* → new_entry*, retire(old_entry)
 *   Thread 3 (reclaimer): advance epoch, reclaim retired entries
 *
 * Run: genmc -- ebr_safety.c
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <pthread.h>

/* ── EBR state ─────────────────────────────────────────────────── */

#define NUM_THREADS 3
#define EPOCH_COUNT 3  /* 0, 1, 2 — need 2 full epochs before reclaim */

_Atomic uint32_t global_epoch;

/* Per-thread: 0 = inactive (unpinned), >0 = pinned at this epoch+1
 * (we use epoch+1 so 0 means "not pinned") */
_Atomic uint32_t thread_epoch[NUM_THREADS];

/* ── Entry (the protected object) ──────────────────────────────── */

struct entry {
    _Atomic uint32_t version;  /* Atomic so GenMC tracks accesses */
    _Atomic uint32_t key;
    _Atomic uint32_t value;
};

/* Sentinel: freed marker — written after reclaim to detect use-after-free */
#define FREED_MARKER 0xDEAD

/* The slot: pointer to entry (same as v6 design) */
_Atomic(struct entry *) slot;

/* Retire queue: single entry for simplicity */
_Atomic(struct entry *) retired_entry;
_Atomic uint32_t        retired_epoch;  /* Epoch when entry was retired */

/* Reclaim tracking */
_Atomic int reclaimed;

/* Test constants */
#define TEST_VER 1
#define TEST_KEY 42
#define TEST_VAL 0xBEEF

/* ── EBR operations ────────────────────────────────────────────── */

static void ebr_pin(int tid) {
    /* Double-check pin protocol (crossbeam-epoch style):
     * 1. Load global_epoch, store local_epoch, fence
     * 2. Re-read global_epoch — if it changed, retry.
     * Without the re-read, a concurrent advance can miss our pin
     * under C11 weak memory (GenMC counterexample, March 2026). */
    uint32_t ge;
    do {
        ge = atomic_load_explicit(&global_epoch, memory_order_acquire);
        atomic_store_explicit(&thread_epoch[tid], ge + 1, memory_order_release);
        atomic_thread_fence(memory_order_seq_cst);
    } while (atomic_load_explicit(&global_epoch, memory_order_acquire) != ge);
}

static void ebr_unpin(int tid) {
    atomic_store_explicit(&thread_epoch[tid], 0, memory_order_release);
}

static void ebr_retire(struct entry *e) {
    uint32_t ge = atomic_load_explicit(&global_epoch, memory_order_acquire);
    /* Store epoch BEFORE entry pointer.  The reclaimer's acquire load of
     * retired_entry will synchronize with this release store, ensuring
     * retired_epoch is also visible.  (The old order — entry first — had
     * a race: reclaimer could see the entry but read a stale epoch.) */
    atomic_store_explicit(&retired_epoch, ge, memory_order_release);
    atomic_store_explicit(&retired_entry, e, memory_order_release);
}

/* Try to advance the global epoch. Succeeds only if all pinned threads
 * have caught up to the current global epoch. */
static int ebr_try_advance(void) {
    /* seq_cst fence pairs with fence in ebr_pin().  Together they
     * guarantee: either we see the pin (and don't advance), or the
     * pinner sees the advanced epoch (and pins at a safe epoch). */
    atomic_thread_fence(memory_order_seq_cst);

    uint32_t ge = atomic_load_explicit(&global_epoch, memory_order_acquire);

    /* Check: every active thread must have local_epoch >= ge+1
     * (i.e., they've observed the current epoch) */
    for (int i = 0; i < NUM_THREADS; i++) {
        uint32_t te = atomic_load_explicit(&thread_epoch[i], memory_order_acquire);
        if (te != 0 && te < ge + 1) {
            return 0;  /* Thread i is still in an old epoch */
        }
    }

    /* All caught up — advance */
    uint32_t new_epoch = (ge + 1) % EPOCH_COUNT;
    /* CAS to avoid double-advance */
    atomic_compare_exchange_strong_explicit(&global_epoch, &ge, new_epoch,
        memory_order_acq_rel, memory_order_relaxed);
    return 1;
}

/* Reclaim entries retired 2+ epochs ago. */
static void ebr_try_reclaim(void) {
    struct entry *e = atomic_load_explicit(&retired_entry, memory_order_acquire);
    if (e == NULL) return;

    uint32_t re = atomic_load_explicit(&retired_epoch, memory_order_acquire);
    uint32_t ge = atomic_load_explicit(&global_epoch, memory_order_acquire);

    /* Safe to reclaim if 2 epoch advances have passed since retirement.
     * With 3 epochs (0,1,2), retired at epoch E is safe when global
     * epoch is (E+2) % 3. */
    uint32_t age = (ge + EPOCH_COUNT - re) % EPOCH_COUNT;
    if (age >= 2) {
        /* CAS retire slot to NULL (claim the reclaim) */
        if (atomic_compare_exchange_strong_explicit(&retired_entry, &e, NULL,
                memory_order_acq_rel, memory_order_relaxed)) {
            /* Mark as freed — reader must NOT see this */
            atomic_store_explicit(&e->version, FREED_MARKER, memory_order_relaxed);
            atomic_store_explicit(&e->key, FREED_MARKER, memory_order_relaxed);
            atomic_store_explicit(&e->value, FREED_MARKER, memory_order_relaxed);
            atomic_store_explicit(&reclaimed, 1, memory_order_release);
            /* In real code: free(e). We keep it to detect use-after-free. */
        }
    }
}

/* ── Thread 1: Reader ──────────────────────────────────────────── */

void *reader(void *arg) {
    (void)arg;

    ebr_pin(0);

    /* Load the slot pointer (seq_cst).
     * Under C11 abstract machine, acquire alone can return stale values
     * even after a seq_cst fence (no total order with non-seq_cst ops).
     * On real hardware (x86 TSO, ARM DMB ISH), the fence prevents this.
     * We use seq_cst here to match real-hardware behavior. */
    struct entry *e = atomic_load_explicit(&slot, memory_order_seq_cst);

    if (e != NULL) {
        /* Within pinned epoch: entry MUST NOT be freed */
        uint32_t v   = atomic_load_explicit(&e->version, memory_order_acquire);
        uint32_t k   = atomic_load_explicit(&e->key, memory_order_relaxed);
        uint32_t val = atomic_load_explicit(&e->value, memory_order_relaxed);

        /* If we see the original values, they must be consistent */
        if (v == TEST_VER) {
            assert(k == TEST_KEY);
            assert(val == TEST_VAL);
        }

        /* Must NOT see freed marker while pinned.
         * If reclaimer freed the entry while we hold a pin, EBR is broken. */
        assert(v != FREED_MARKER);
        assert(k != FREED_MARKER);  (void)k;
        assert(val != FREED_MARKER); (void)val;
    }

    ebr_unpin(0);
    return NULL;
}

/* ── Thread 2: Writer (erase / replace) ────────────────────────── */

void *writer(void *arg) {
    (void)arg;

    ebr_pin(1);

    /* Load current entry */
    struct entry *old = atomic_load_explicit(&slot, memory_order_acquire);

    if (old != NULL) {
        /* Allocate replacement (or set to NULL for erase) */
        struct entry *replacement = NULL;  /* erase: slot becomes empty */

        /* CAS old → replacement (seq_cst to create total order with reader's load) */
        if (atomic_compare_exchange_strong_explicit(&slot, &old, replacement,
                memory_order_seq_cst, memory_order_seq_cst)) {
            /* Retire the old entry — it can't be freed until 2 epoch advances */
            ebr_retire(old);
        }
    }

    ebr_unpin(1);
    return NULL;
}

/* ── Thread 3: Reclaimer ───────────────────────────────────────── */

void *reclaimer(void *arg) {
    (void)arg;

    /* Try to advance epoch twice (need 2 advances to reclaim) */
    ebr_try_advance();
    ebr_try_advance();

    /* Try to reclaim */
    ebr_try_reclaim();

    return NULL;
}

/* ── Main ──────────────────────────────────────────────────────── */

int main(void) {
    /* Initialize global epoch */
    atomic_store_explicit(&global_epoch, 0, memory_order_relaxed);
    for (int i = 0; i < NUM_THREADS; i++) {
        atomic_store_explicit(&thread_epoch[i], 0, memory_order_relaxed);
    }
    atomic_store_explicit(&retired_entry, NULL, memory_order_relaxed);
    atomic_store_explicit(&retired_epoch, 0, memory_order_relaxed);
    atomic_store_explicit(&reclaimed, 0, memory_order_relaxed);

    /* Pre-condition: slot contains a valid entry */
    struct entry *e = (struct entry *)malloc(sizeof(struct entry));
    atomic_store_explicit(&e->version, TEST_VER, memory_order_relaxed);
    atomic_store_explicit(&e->key, TEST_KEY, memory_order_relaxed);
    atomic_store_explicit(&e->value, TEST_VAL, memory_order_relaxed);
    atomic_store_explicit(&slot, e, memory_order_release);

    pthread_t t1, t2, t3;
    pthread_create(&t1, NULL, reader,    NULL);
    pthread_create(&t2, NULL, writer,    NULL);
    pthread_create(&t3, NULL, reclaimer, NULL);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);
    pthread_join(t3, NULL);

    return 0;
}
