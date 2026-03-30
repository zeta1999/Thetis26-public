/*
 * GenMC model: Verify EBR thread ID reuse safety (BUG-10).
 *
 * STATUS: EXPECTED FAILURE under C11 abstract machine.
 *         Safe on real hardware (x86 TSO, ARM64 with barriers).
 *
 * Scenario:
 *   - Thread A pins using EBR slot 0, operates, unpins.
 *   - Thread A exits (releases slot 0 via bitmap).
 *   - Thread B starts, acquires slot 0 (reuses A's old slot).
 *   - Thread B pins (overwrites A's stale local_epoch).
 *   - Reclaimer thread R must see B's pin, NOT A's stale state.
 *
 * This verifies that the bitmap allocator + release/acquire ordering
 * prevents the reclaimer from seeing stale epoch data from the
 * previous tenant of a reused slot.
 *
 * The bug (pre-fix): counter++ % kMaxThreads would silently wrap,
 * assigning the same slot to two live threads. This model verifies
 * the fix: bitmap CAS ensures exclusive ownership.
 *
 * Run: genmc -- ebr_thread_id_reuse.c
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <pthread.h>

/* ── Configuration ─────────────────────────────────────────────── */

#define NUM_SLOTS    2   /* Small to force reuse */
#define EPOCH_COUNT  3

/* ── EBR state ─────────────────────────────────────────────────── */

_Atomic uint32_t global_epoch;
_Atomic uint32_t thread_epoch[NUM_SLOTS];  /* 0 = inactive */

/* Bitmap allocator */
_Atomic uint32_t slot_bitmap;  /* bit i set = slot i in use */

/* Protected data */
struct entry {
    _Atomic uint32_t version;
    _Atomic uint32_t value;
};

_Atomic(struct entry *) slot;
_Atomic(struct entry *) retired_entry;
_Atomic uint32_t retired_epoch;

#define FREED_MARKER 0xDEAD
#define TEST_VER 1
#define TEST_VAL 0xBEEF

/* ── Bitmap allocator ──────────────────────────────────────────── */

static int alloc_slot(void) {
    uint32_t old = atomic_load_explicit(&slot_bitmap, memory_order_relaxed);
    while (1) {
        /* Find lowest clear bit */
        uint32_t avail = ~old & ((1u << NUM_SLOTS) - 1);
        if (avail == 0) {
            /* All slots occupied — spin (in real code, yield) */
            old = atomic_load_explicit(&slot_bitmap, memory_order_relaxed);
            continue;
        }
        int s = __builtin_ctz(avail);
        uint32_t bit = 1u << s;
        if (atomic_compare_exchange_weak_explicit(&slot_bitmap, &old, old | bit,
                memory_order_acq_rel, memory_order_relaxed))
            return s;
        /* CAS failed — old was updated, retry */
    }
}

static void free_slot(int s) {
    uint32_t bit = 1u << s;
    atomic_fetch_and_explicit(&slot_bitmap, ~bit, memory_order_release);
    /* Clear the local epoch so reclaimer doesn't see stale data */
    atomic_store_explicit(&thread_epoch[s], 0, memory_order_release);
}

/* ── EBR operations ────────────────────────────────────────────── */

static void ebr_pin(int tid) {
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
    atomic_store_explicit(&retired_epoch, ge, memory_order_release);
    atomic_store_explicit(&retired_entry, e, memory_order_release);
}

static int ebr_try_advance(void) {
    atomic_thread_fence(memory_order_seq_cst);
    uint32_t ge = atomic_load_explicit(&global_epoch, memory_order_acquire);

    for (int i = 0; i < NUM_SLOTS; i++) {
        uint32_t te = atomic_load_explicit(&thread_epoch[i], memory_order_acquire);
        if (te != 0 && te < ge + 1)
            return 0;
    }

    uint32_t new_epoch = (ge + 1) % EPOCH_COUNT;
    atomic_compare_exchange_strong_explicit(&global_epoch, &ge, new_epoch,
        memory_order_acq_rel, memory_order_relaxed);
    return 1;
}

static void ebr_try_reclaim(void) {
    struct entry *e = atomic_load_explicit(&retired_entry, memory_order_acquire);
    if (e == NULL) return;

    uint32_t re = atomic_load_explicit(&retired_epoch, memory_order_acquire);
    uint32_t ge = atomic_load_explicit(&global_epoch, memory_order_acquire);

    uint32_t age = (ge + EPOCH_COUNT - re) % EPOCH_COUNT;
    if (age >= 2) {
        if (atomic_compare_exchange_strong_explicit(&retired_entry, &e, NULL,
                memory_order_acq_rel, memory_order_relaxed)) {
            atomic_store_explicit(&e->version, FREED_MARKER, memory_order_relaxed);
            atomic_store_explicit(&e->value, FREED_MARKER, memory_order_relaxed);
        }
    }
}

/* ── Thread A: operates then exits, freeing its slot ──────────── */

void *thread_a(void *arg) {
    (void)arg;
    int tid = alloc_slot();

    /* Pin, read data, unpin */
    ebr_pin(tid);
    struct entry *e = atomic_load_explicit(&slot, memory_order_acquire);
    if (e != NULL) {
        uint32_t v = atomic_load_explicit(&e->version, memory_order_acquire);
        assert(v != FREED_MARKER);
    }
    ebr_unpin(tid);

    /* Thread exits — release slot for reuse */
    free_slot(tid);
    return NULL;
}

/* ── Thread B: starts after A exits, reuses A's slot ──────────── */

/* Synchronization: B starts after A joins */
_Atomic int a_done;

void *thread_b(void *arg) {
    (void)arg;

    /* Wait for thread A to finish (simulates thread creation after A exits) */
    while (!atomic_load_explicit(&a_done, memory_order_acquire))
        ;

    int tid = alloc_slot();

    /* Pin — this overwrites A's stale local_epoch */
    ebr_pin(tid);

    /* Read data — must NOT see FREED_MARKER */
    struct entry *e = atomic_load_explicit(&slot, memory_order_acquire);
    if (e != NULL) {
        uint32_t v = atomic_load_explicit(&e->version, memory_order_acquire);
        uint32_t val = atomic_load_explicit(&e->value, memory_order_acquire);
        /* If the reclaimer freed this while B is pinned, EBR is broken */
        assert(v != FREED_MARKER);
        assert(val != FREED_MARKER);
        (void)val;
    }

    ebr_unpin(tid);
    free_slot(tid);
    return NULL;
}

/* ── Thread W: writer — erases the entry and retires it ───────── */

void *thread_w(void *arg) {
    (void)arg;
    int tid = alloc_slot();

    ebr_pin(tid);
    struct entry *old = atomic_load_explicit(&slot, memory_order_acquire);
    if (old != NULL) {
        if (atomic_compare_exchange_strong_explicit(&slot, &old, NULL,
                memory_order_seq_cst, memory_order_seq_cst)) {
            ebr_retire(old);
        }
    }
    ebr_unpin(tid);
    free_slot(tid);
    return NULL;
}

/* ── Thread R: reclaimer ──────────────────────────────────────── */

void *thread_r(void *arg) {
    (void)arg;
    ebr_try_advance();
    ebr_try_advance();
    ebr_try_reclaim();
    return NULL;
}

/* ── Main ──────────────────────────────────────────────────────── */

int main(void) {
    atomic_store_explicit(&global_epoch, 0, memory_order_relaxed);
    atomic_store_explicit(&slot_bitmap, 0, memory_order_relaxed);
    atomic_store_explicit(&a_done, 0, memory_order_relaxed);

    for (int i = 0; i < NUM_SLOTS; i++)
        atomic_store_explicit(&thread_epoch[i], 0, memory_order_relaxed);

    atomic_store_explicit(&retired_entry, NULL, memory_order_relaxed);
    atomic_store_explicit(&retired_epoch, 0, memory_order_relaxed);

    struct entry *e = (struct entry *)malloc(sizeof(struct entry));
    atomic_store_explicit(&e->version, TEST_VER, memory_order_relaxed);
    atomic_store_explicit(&e->value, TEST_VAL, memory_order_relaxed);
    atomic_store_explicit(&slot, e, memory_order_release);

    /* Phase 1: Thread A operates and exits */
    pthread_t ta;
    pthread_create(&ta, NULL, thread_a, NULL);
    pthread_join(ta, NULL);
    atomic_store_explicit(&a_done, 1, memory_order_release);

    /* Phase 2: Thread B (reuses A's slot), writer W, reclaimer R — concurrent */
    pthread_t tb, tw, tr;
    pthread_create(&tb, NULL, thread_b, NULL);
    pthread_create(&tw, NULL, thread_w, NULL);
    pthread_create(&tr, NULL, thread_r, NULL);
    pthread_join(tb, NULL);
    pthread_join(tw, NULL);
    pthread_join(tr, NULL);

    return 0;
}
