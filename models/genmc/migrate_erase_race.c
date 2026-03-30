/*
 * GenMC model: BUG-13 — erase-during-migration race in dense_hashmap_v6.
 *
 * Models the race between migrate_slot() and erase() on the same key's slot.
 *
 * The eraser runs AFTER migration completes (sequenced by pthread_join),
 * which eliminates the spin-wait modeling problem.  GenMC still explores
 * all C11 memory orderings for the atomic operations.
 *
 * This models the scenario: migration finished, eraser starts on old table
 * (stale current_table_ reference), encounters MIGRATED slots.
 *
 * Thread M (migrator):
 *   1. CAS slot: KEY_PTR → MIGRATED  (release)
 *   2. Store key into new_table_slot  (release)
 *   3. fetch_add(migrate_done, 1, release)
 *
 * After join(M):
 *
 * Thread E (eraser):
 *   FIX: detects MIGRATED → loads migrate_done (acquire) → retries on new table
 *   BUGGY: ignores MIGRATED → returns not_found → ghost entry
 *
 * Property: after eraser completes, key is NOT alive in new table.
 *
 * Run:
 *   genmc -- models/genmc/migrate_erase_race.c          # FIX (should PASS)
 *   genmc -- -DBUGGY models/genmc/migrate_erase_race.c  # BUG (should FAIL)
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <pthread.h>

/* Slot sentinel values (matching dense_hashmap_v6) */
#define EMPTY     0ULL
#define ERASED    1ULL
#define MIGRATED  2ULL
#define KEY_PTR   0x1000ULL

/* Shared state */
_Atomic uint64_t old_slot;
_Atomic uint64_t new_slot;
_Atomic uint64_t migrate_done;

/*
 * Thread M: Migrator
 */
void *migrator(void *arg) {
    (void)arg;

    /* CAS old slot: KEY_PTR → MIGRATED (release) */
    uint64_t expected = KEY_PTR;
    if (atomic_compare_exchange_strong_explicit(
            &old_slot, &expected, MIGRATED,
            memory_order_release, memory_order_relaxed)) {

        /* Insert key into new table (release) */
        atomic_store_explicit(&new_slot, KEY_PTR, memory_order_release);

        /* Signal completion (release) */
        atomic_fetch_add_explicit(&migrate_done, 1, memory_order_release);
    }

    return NULL;
}

/*
 * Thread E: Eraser (runs after migration completes)
 *
 * Models the case where erase() gets a stale table reference from
 * before migration started, then encounters MIGRATED slots.
 */
void *eraser(void *arg) {
    (void)arg;

    /* erase_from(old_table, key) — scanning stale table reference */
    uint64_t cur = atomic_load_explicit(&old_slot, memory_order_acquire);

    if (cur == KEY_PTR) {
        /* Key still in old table (migration hasn't reached it) — erase */
        uint64_t expected = KEY_PTR;
        if (atomic_compare_exchange_strong_explicit(
                &old_slot, &expected, ERASED,
                memory_order_release, memory_order_relaxed)) {
            return NULL;  /* Erased before migration */
        }
        /* CAS failed — cur updated */
        cur = expected;
    }

    if (cur == MIGRATED) {
#ifdef BUGGY
        /* BUGGY: erase_from treats MIGRATED same as ERASED — skips it.
         * Returns not_found.  Key survives in new table. */
        return NULL;
#else
        /* FIX: erase_from returns erase_result::migrating.
         * erase() calls help_migrate() which acquires migrate_done.
         * This synchronizes with migrator's release, making new_slot
         * visible.  Then retries erase on new table. */

        /* Model help_migrate(): acquire migrate_done */
        uint64_t done = atomic_load_explicit(&migrate_done,
                                             memory_order_acquire);
        /* Since migrator thread was joined before eraser started,
         * migrate_done must be >= 1 (migrator's fetch_add happened).
         * The acquire here synchronizes with the release, making
         * new_slot = KEY_PTR visible. */
        (void)done;

        /* Retry: erase from new table */
        uint64_t cur2 = atomic_load_explicit(&new_slot,
                                             memory_order_acquire);
        if (cur2 == KEY_PTR) {
            uint64_t exp2 = KEY_PTR;
            atomic_compare_exchange_strong_explicit(
                &new_slot, &exp2, ERASED,
                memory_order_release, memory_order_relaxed);
        }
        return NULL;
#endif
    }

    /* Empty or erased — nothing to do */
    return NULL;
}

int main(void) {
    /* Initial state: key exists in old table, new table empty */
    atomic_store_explicit(&old_slot, KEY_PTR, memory_order_relaxed);
    atomic_store_explicit(&new_slot, EMPTY, memory_order_relaxed);
    atomic_store_explicit(&migrate_done, 0, memory_order_relaxed);

    /* Phase 1: Migration (always completes before erase) */
    pthread_t tm;
    pthread_create(&tm, NULL, migrator, NULL);
    pthread_join(tm, NULL);

    /* Phase 2: Erase (uses stale old-table reference) */
    pthread_t te;
    pthread_create(&te, NULL, eraser, NULL);
    pthread_join(te, NULL);

    /* Post-condition: key must NOT be alive in new table.
     *
     * After migration: old_slot = MIGRATED, new_slot = KEY_PTR
     * After FIX erase: new_slot = ERASED (eraser detected MIGRATED, retried)
     * After BUGGY erase: new_slot = KEY_PTR (ghost entry!)
     */
    uint64_t final_new = atomic_load_explicit(&new_slot,
                                              memory_order_acquire);
    assert(final_new != KEY_PTR &&
           "Ghost entry: key migrated but erase missed it!");

    return 0;
}
