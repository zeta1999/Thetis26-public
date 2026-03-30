/*
 * GenMC model: BUG-13 — migrate_done release/acquire ordering.
 *
 * Verifies that the release on migrate_done.fetch_add() makes all
 * migrate_slot() stores visible to the thread that swings the table.
 *
 * Setup:
 *   - Two slots in old table, each owned by a different batch.
 *   - Non-atomic data (values) written during migration.
 *   - migrate_done counter with release/acquire synchronization.
 *
 * Thread A (migrator batch 1):
 *   1. Write value[0] (non-atomic migration work)
 *   2. CAS slot[0] → MIGRATED (release)
 *   3. Store new_slot[0] = KEY (release)
 *   4. fetch_add(migrate_done, 1, release)
 *
 * Thread B (migrator batch 2):
 *   1. Write value[1] (non-atomic migration work)
 *   2. CAS slot[1] → MIGRATED (release)
 *   3. Store new_slot[1] = KEY (release)
 *   4. fetch_add(migrate_done, 1, release)
 *
 * Thread C (swinger + reader):
 *   1. load(migrate_done, acquire) — if >= 2, all migration done
 *   2. Assert: both values are visible, both new_slots contain KEY
 *
 * Property: release/acquire on migrate_done creates a release sequence
 * from both migrators to the swinger, making all stores visible.
 *
 * Run: genmc -- models/genmc/migrate_done_ordering.c
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <pthread.h>

#define EMPTY     0ULL
#define MIGRATED  2ULL
#define KEY       0x1000ULL
#define NUM_SLOTS 2

_Atomic uint64_t old_slots[NUM_SLOTS];
_Atomic uint64_t new_slots[NUM_SLOTS];
_Atomic uint64_t migrate_done;

/* Non-atomic data written during migration (the "payload") */
uint64_t values[NUM_SLOTS];

void *migrator_0(void *arg) {
    (void)arg;

    /* Migration work: write non-atomic payload */
    values[0] = 0xAAAA;

    /* Mark old slot as migrated (release) */
    atomic_store_explicit(&old_slots[0], MIGRATED, memory_order_release);

    /* Insert into new table (release) */
    atomic_store_explicit(&new_slots[0], KEY, memory_order_release);

    /* Signal completion (release) — must happen AFTER all migration stores */
    atomic_fetch_add_explicit(&migrate_done, 1, memory_order_release);

    return NULL;
}

void *migrator_1(void *arg) {
    (void)arg;

    values[1] = 0xBBBB;
    atomic_store_explicit(&old_slots[1], MIGRATED, memory_order_release);
    atomic_store_explicit(&new_slots[1], KEY, memory_order_release);
    atomic_fetch_add_explicit(&migrate_done, 1, memory_order_release);

    return NULL;
}

void *swinger(void *arg) {
    (void)arg;

    /* Wait for both batches to complete (acquire) */
    uint64_t done = atomic_load_explicit(&migrate_done, memory_order_acquire);
    if (done >= NUM_SLOTS) {
        /*
         * Release sequence guarantee:
         *
         * migrator_0: fetch_add(release) writes 1
         * migrator_1: fetch_add(release) writes 2 (RMW reads 1)
         *
         * migrator_1's RMW is in migrator_0's release sequence because
         * it's an atomic RMW that reads from the release sequence.
         *
         * Our acquire load reads 2 (from migrator_1's release), which
         * synchronizes-with migrator_1's release. And through the
         * release sequence, we also synchronize-with migrator_0's
         * release. So ALL migration stores are visible.
         */

        /* Both non-atomic values must be visible */
        assert(values[0] == 0xAAAA);
        assert(values[1] == 0xBBBB);

        /* Both new table slots must contain the key */
        uint64_t s0 = atomic_load_explicit(&new_slots[0], memory_order_relaxed);
        uint64_t s1 = atomic_load_explicit(&new_slots[1], memory_order_relaxed);
        assert(s0 == KEY);
        assert(s1 == KEY);
    }

    return NULL;
}

int main(void) {
    for (int i = 0; i < NUM_SLOTS; i++) {
        atomic_store_explicit(&old_slots[i], KEY, memory_order_relaxed);
        atomic_store_explicit(&new_slots[i], EMPTY, memory_order_relaxed);
        values[i] = 0;
    }
    atomic_store_explicit(&migrate_done, 0, memory_order_relaxed);

    pthread_t t0, t1, ts;
    pthread_create(&t0, NULL, migrator_0, NULL);
    pthread_create(&t1, NULL, migrator_1, NULL);
    pthread_create(&ts, NULL, swinger, NULL);
    pthread_join(t0, NULL);
    pthread_join(t1, NULL);
    pthread_join(ts, NULL);

    return 0;
}
