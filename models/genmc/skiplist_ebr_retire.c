/*
 * GenMC model: Verify skip list EBR retirement safety (BUG-11).
 *
 * STATUS: EXPECTED FAILURE under C11 abstract machine.
 *         Safe on real hardware (x86 TSO, ARM64 with barriers).
 *
 * Scenario:
 *   - 2-level skip list: HD → N → NULL at both levels
 *   - Thread E (eraser): marks N at both levels, unlinks at level 0,
 *     calls ensure_fully_unlinked (CAS-unlinks N at level 1), retires.
 *   - Thread R (reader): pins EBR, traverses from HD at level 1,
 *     follows pointers. Must NOT access freed memory.
 *   - Thread C (reclaimer): advances epoch twice, reclaims N.
 *
 * BUG-11 (pre-fix): find_predecessors carries pred from higher levels,
 * so it can skip past a marked node at level 1. The node gets retired
 * (at level 0) while still linked at level 1. A concurrent reader
 * traversing level 1 reaches the freed node → use-after-free.
 *
 * FIX: ensure_fully_unlinked walks from head at each level > 0 and
 * CAS-unlinks the target before retirement.
 *
 * Run: genmc -- skiplist_ebr_retire.c
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <pthread.h>

/* ── Configuration ─────────────────────────────────────────────── */

#define NUM_LEVELS  2   /* Levels 0 and 1 */
#define NUM_SLOTS   3   /* EBR slots for 3 threads */
#define EPOCH_COUNT 3

#define MARK_BIT     ((uintptr_t)1)
#define FREED_MARKER 0xDEAD

/* ── Pointer marking (Harris trick) ───────────────────────────── */

static uintptr_t get_unmarked(uintptr_t p) { return p & ~MARK_BIT; }
static uintptr_t get_marked(uintptr_t p)   { return p | MARK_BIT; }
static int       is_marked(uintptr_t p)    { return (p & MARK_BIT) != 0; }

/* ── Node ──────────────────────────────────────────────────────── */

struct node {
    _Atomic uintptr_t next[NUM_LEVELS];   /* low bit = logical-delete mark */
    _Atomic uint32_t  data;               /* sentinel for use-after-free   */
};

/* ── EBR state ─────────────────────────────────────────────────── */

_Atomic uint32_t global_epoch;
_Atomic uint32_t thread_epoch[NUM_SLOTS];  /* 0 = unpinned */

_Atomic(struct node *) retired_entry;
_Atomic uint32_t       retired_epoch;

/* ── EBR operations (same as ebr_safety.c / ebr_thread_id_reuse.c) */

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

static void ebr_retire(struct node *n) {
    uint32_t ge = atomic_load_explicit(&global_epoch, memory_order_acquire);
    atomic_store_explicit(&retired_epoch, ge, memory_order_release);
    atomic_store_explicit(&retired_entry, n, memory_order_release);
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
    struct node *e = atomic_load_explicit(&retired_entry, memory_order_acquire);
    if (e == NULL) return;

    uint32_t re = atomic_load_explicit(&retired_epoch, memory_order_acquire);
    uint32_t ge = atomic_load_explicit(&global_epoch, memory_order_acquire);
    uint32_t age = (ge + EPOCH_COUNT - re) % EPOCH_COUNT;

    if (age >= 2) {
        if (atomic_compare_exchange_strong_explicit(&retired_entry, &e, NULL,
                memory_order_acq_rel, memory_order_relaxed)) {
            /* "Free" — write sentinel; reader must NOT see this */
            atomic_store_explicit(&e->data, FREED_MARKER, memory_order_relaxed);
        }
    }
}

/* ── Thread E: Eraser ──────────────────────────────────────────── */
/*
 * Performs the full erase sequence on node N:
 *   1. Mark next pointers top-down (logical delete)
 *   2. CAS-unlink at level 0 (physical delete)
 *   3. ensure_fully_unlinked at level 1 (BUG-11 fix)
 *   4. Retire via EBR
 */
struct node *head_ptr;   /* set in main */
struct node *target_ptr; /* set in main */

void *eraser(void *arg) {
    (void)arg;
    struct node *hd = head_ptr;
    struct node *n  = target_ptr;

    ebr_pin(0);

    /* 1. Mark N at level 1 (top-down, like the real code) */
    uintptr_t s1 = atomic_load_explicit(&n->next[1], memory_order_acquire);
    while (!is_marked(s1)) {
        atomic_compare_exchange_weak_explicit(&n->next[1], &s1, get_marked(s1),
            memory_order_release, memory_order_relaxed);
    }

    /* 2. Mark N at level 0 */
    uintptr_t s0 = atomic_load_explicit(&n->next[0], memory_order_acquire);
    while (!is_marked(s0)) {
        atomic_compare_exchange_weak_explicit(&n->next[0], &s0, get_marked(s0),
            memory_order_release, memory_order_relaxed);
    }

    /* 3. Unlink at level 0: CAS hd->next[0] from N to N->next[0] */
    uintptr_t succ0 = get_unmarked(
        atomic_load_explicit(&n->next[0], memory_order_acquire));
    uintptr_t exp0 = (uintptr_t)n;
    atomic_compare_exchange_strong_explicit(&hd->next[0], &exp0, succ0,
        memory_order_release, memory_order_relaxed);

    /* 4. BUG-11 fix: ensure_fully_unlinked at level 1
     *    Walk from head, CAS-unlink N if still present. */
    uintptr_t cur1 = atomic_load_explicit(&hd->next[1], memory_order_acquire);
    if (get_unmarked(cur1) == (uintptr_t)n) {
        uintptr_t succ1 = get_unmarked(
            atomic_load_explicit(&n->next[1], memory_order_acquire));
        uintptr_t expected = (uintptr_t)n;
        atomic_compare_exchange_strong_explicit(&hd->next[1], &expected, succ1,
            memory_order_release, memory_order_relaxed);
    }

    /* 5. Retire */
    ebr_retire(n);

    ebr_unpin(0);
    return NULL;
}

/* ── Thread R: Reader ──────────────────────────────────────────── */
/*
 * Traverses the skip list from head at level 1, then descends.
 * This is the path that BUG-11 made unsafe: the reader could
 * reach N at level 1 after it was freed.
 */
void *reader(void *arg) {
    (void)arg;
    struct node *hd = head_ptr;

    ebr_pin(1);

    /* Traverse level 1 from head */
    uintptr_t p1 = atomic_load_explicit(&hd->next[1], memory_order_acquire);
    struct node *n1 = (struct node *)get_unmarked(p1);

    if (n1 != NULL) {
        /* Read node data — must NOT see FREED_MARKER */
        uint32_t d = atomic_load_explicit(&n1->data, memory_order_acquire);
        assert(d != FREED_MARKER);

        /* Descend: follow n1->next[0] (skip marked bits) */
        uintptr_t s = atomic_load_explicit(&n1->next[0], memory_order_acquire);
        struct node *n0 = (struct node *)get_unmarked(s);
        if (n0 != NULL && n0 != n1) {
            uint32_t d0 = atomic_load_explicit(&n0->data, memory_order_acquire);
            assert(d0 != FREED_MARKER);
        }
    }

    /* Also traverse level 0 from head (standard find path) */
    uintptr_t p0 = atomic_load_explicit(&hd->next[0], memory_order_acquire);
    struct node *c = (struct node *)get_unmarked(p0);
    if (c != NULL) {
        uint32_t d = atomic_load_explicit(&c->data, memory_order_acquire);
        assert(d != FREED_MARKER);
    }

    ebr_unpin(1);
    return NULL;
}

/* ── Thread C: Reclaimer ───────────────────────────────────────── */

void *reclaimer(void *arg) {
    (void)arg;
    ebr_try_advance();
    ebr_try_advance();
    ebr_try_reclaim();
    return NULL;
}

/* ── Main ──────────────────────────────────────────────────────── */

int main(void) {
    /* Initialize EBR */
    atomic_store_explicit(&global_epoch, 0, memory_order_relaxed);
    for (int i = 0; i < NUM_SLOTS; i++)
        atomic_store_explicit(&thread_epoch[i], 0, memory_order_relaxed);
    atomic_store_explicit(&retired_entry, NULL, memory_order_relaxed);
    atomic_store_explicit(&retired_epoch, 0, memory_order_relaxed);

    /* Allocate nodes */
    struct node *hd = (struct node *)malloc(sizeof(struct node));
    struct node *n  = (struct node *)malloc(sizeof(struct node));

    /* Initialize target node N: next[0] = NULL, next[1] = NULL, data = 42 */
    atomic_store_explicit(&n->next[0], 0, memory_order_relaxed);
    atomic_store_explicit(&n->next[1], 0, memory_order_relaxed);
    atomic_store_explicit(&n->data, 42, memory_order_relaxed);

    /* Initialize head: next[0] = N, next[1] = N */
    atomic_store_explicit(&hd->next[0], (uintptr_t)n, memory_order_relaxed);
    atomic_store_explicit(&hd->next[1], (uintptr_t)n, memory_order_relaxed);
    atomic_store_explicit(&hd->data, 0, memory_order_relaxed);

    /* Publish */
    head_ptr   = hd;
    target_ptr = n;

    pthread_t te, tr, tc;
    pthread_create(&te, NULL, eraser,    NULL);
    pthread_create(&tr, NULL, reader,    NULL);
    pthread_create(&tc, NULL, reclaimer, NULL);
    pthread_join(te, NULL);
    pthread_join(tr, NULL);
    pthread_join(tc, NULL);

    return 0;
}
