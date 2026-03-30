/*
 * GenMC model: Verify memory ordering for concurrent insert + insert.
 *
 * Two threads insert different keys that hash to the same slot.
 * Exactly one succeeds at slot 0; the loser advances to slot 1.
 *
 * Property: No lost inserts — both keys end up in the table.
 * Tests the CAS failure + advance pattern (BUG-1 fix) under all C11 orderings.
 *
 * Run: genmc -- find_ordering.c
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <pthread.h>

#define NUM_SLOTS 4

#define ST_EMPTY   (0ULL << 56)
#define ST_WRITING (1ULL << 56)
#define ST_READY   (2ULL << 56)
#define STATE_MASK (0xFFULL << 56)
#define KEY_MASK   ((1ULL << 56) - 1)

_Atomic uint64_t table_head[NUM_SLOTS];
uint64_t         table_value[NUM_SLOTS];

_Atomic int insert_count;

void insert(uint64_t key, uint64_t val) {
    int start = (int)(key % NUM_SLOTS);
    for (int step = 0; step < NUM_SLOTS; step++) {
        int idx = (start + step) % NUM_SLOTS;

        uint64_t expected = ST_EMPTY;
        uint64_t writing  = ST_WRITING | key;

        if (atomic_compare_exchange_strong_explicit(&table_head[idx],
                &expected, writing,
                memory_order_acquire, memory_order_relaxed)) {
            table_value[idx] = val;
            atomic_store_explicit(&table_head[idx], ST_READY | key,
                memory_order_release);
            atomic_fetch_add_explicit(&insert_count, 1, memory_order_relaxed);
            return;
        }
        /* CAS failed — slot taken, advance to next (the FIX, not --steps) */
    }
    assert(0 && "insert failed: table full");
}

void *thread1(void *arg) {
    (void)arg;
    insert(1, 0xAAAA);
    return NULL;
}

void *thread2(void *arg) {
    (void)arg;
    insert(1 + NUM_SLOTS, 0xBBBB);  /* Same hash bucket, different key */
    return NULL;
}

int main(void) {
    for (int i = 0; i < NUM_SLOTS; i++) {
        atomic_store_explicit(&table_head[i], ST_EMPTY, memory_order_relaxed);
        table_value[i] = 0;
    }
    atomic_store_explicit(&insert_count, 0, memory_order_relaxed);

    pthread_t t1, t2;
    pthread_create(&t1, NULL, thread1, NULL);
    pthread_create(&t2, NULL, thread2, NULL);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);

    /* Both inserts must have succeeded */
    assert(atomic_load_explicit(&insert_count, memory_order_relaxed) == 2);

    return 0;
}
