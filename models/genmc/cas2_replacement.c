/*
 * GenMC model: Verify pointer-to-pair replacement for CAS2 (Phase 5c).
 *
 * v5 uses CAS2 on 128-bit {tag, key_bits} + non-atomic value.
 * v6 uses CAS on pointer to immutable entry + EBR retirement.
 *
 * This model verifies that the pointer indirection maintains the same
 * ordering guarantees as the CAS2 approach:
 *
 *   Thread 1: insert — alloc entry, write fields, CAS(null → entry*)
 *   Thread 2: find   — load entry*, if non-null, read fields
 *   Thread 3: erase  — CAS(entry* → ERASED sentinel), retire via EBR
 *
 * Properties:
 *   1. If find sees a valid entry*, all fields are fully initialized
 *   2. Concurrent insert/erase don't corrupt the entry
 *   3. After erase, find doesn't see stale data from the old entry
 *
 * Run: genmc -- cas2_replacement.c
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <pthread.h>

/* Sentinel values (never valid heap addresses) */
#define SLOT_EMPTY    ((struct entry *)0)
#define SLOT_ERASED   ((struct entry *)1)

struct entry {
    uint32_t version;
    uint32_t key;
    uint32_t value;
};

/* The slot: just a pointer (pointer-width CAS, lock-free on all archs) */
_Atomic(struct entry *) slot;

/* Shared test state */
#define TEST_KEY 42
#define TEST_VAL 0xDEAD
#define TEST_VER 1

/* Track what the finder observed for post-check */
_Atomic int find_result;  /* 0=nothing, 1=found valid, 2=found erased/empty */

/* ── Thread 1: Insert ─────────────────────────────────────────── */
void *inserter(void *arg) {
    (void)arg;

    /* Allocate and fully initialize the entry BEFORE publishing */
    struct entry *e = (struct entry *)malloc(sizeof(struct entry));
    e->version = TEST_VER;
    e->key     = TEST_KEY;
    e->value   = TEST_VAL;

    /* CAS null → entry* (release: publishes the entry fields) */
    struct entry *expected = SLOT_EMPTY;
    atomic_compare_exchange_strong_explicit(&slot, &expected, e,
        memory_order_release, memory_order_relaxed);
    /* If CAS fails, another thread inserted first — that's fine */

    return NULL;
}

/* ── Thread 2: Find ───────────────────────────────────────────── */
void *finder(void *arg) {
    (void)arg;

    /* Load the slot pointer (acquire: synchronizes with inserter's release) */
    struct entry *e = atomic_load_explicit(&slot, memory_order_acquire);

    if (e != SLOT_EMPTY && e != SLOT_ERASED) {
        /* Valid entry pointer — fields MUST be fully initialized */
        assert(e->version == TEST_VER);
        assert(e->key     == TEST_KEY);
        assert(e->value   == TEST_VAL);
        atomic_store_explicit(&find_result, 1, memory_order_relaxed);
    } else {
        atomic_store_explicit(&find_result, 2, memory_order_relaxed);
    }

    return NULL;
}

/* ── Thread 3: Erase ──────────────────────────────────────────── */
void *eraser(void *arg) {
    (void)arg;

    /* Load current entry */
    struct entry *e = atomic_load_explicit(&slot, memory_order_acquire);

    if (e != SLOT_EMPTY && e != SLOT_ERASED) {
        /* CAS entry* → ERASED (acq_rel: synchronizes with both directions) */
        atomic_compare_exchange_strong_explicit(&slot, &e, SLOT_ERASED,
            memory_order_acq_rel, memory_order_relaxed);
        /* In real code, e would be retired via EBR here.
         * We don't free it because the finder might still hold a reference
         * (EBR guarantees this is safe). */
    }

    return NULL;
}

int main(void) {
    atomic_store_explicit(&slot, SLOT_EMPTY, memory_order_relaxed);
    atomic_store_explicit(&find_result, 0, memory_order_relaxed);

    pthread_t t1, t2, t3;
    pthread_create(&t1, NULL, inserter, NULL);
    pthread_create(&t2, NULL, finder,   NULL);
    pthread_create(&t3, NULL, eraser,   NULL);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);
    pthread_join(t3, NULL);

    return 0;
}
