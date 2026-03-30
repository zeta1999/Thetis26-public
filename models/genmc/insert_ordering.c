/*
 * GenMC model: Verify memory ordering for hashmap insert + find.
 *
 * Thread 1 inserts (key, value) via the CAS protocol:
 *   CAS(empty → writing, acquire), write value, store(ready, release)
 * Thread 2 loads head with acquire — if it sees st_ready, value must be visible.
 *
 * Property: release/acquire on head establishes happens-before for the
 * non-atomic value write. GenMC explores all C11 executions.
 *
 * Run: genmc -- insert_ordering.c
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <pthread.h>

#define ST_EMPTY   (0ULL << 56)
#define ST_WRITING (1ULL << 56)
#define ST_READY   (2ULL << 56)
#define STATE_MASK (0xFFULL << 56)
#define KEY_MASK   ((1ULL << 56) - 1)

#define TEST_KEY 42ULL
#define TEST_VAL 0xDEADBEEFULL

_Atomic uint64_t head;
uint64_t         value;  /* Non-atomic — protected by head CAS protocol */

void *writer(void *arg) {
    (void)arg;

    /* Step 1: CAS empty → writing (acquire the slot) */
    uint64_t expected = ST_EMPTY;
    uint64_t writing  = ST_WRITING | TEST_KEY;
    if (atomic_compare_exchange_strong_explicit(&head, &expected, writing,
            memory_order_acquire, memory_order_relaxed)) {

        /* Step 2: Write value (non-atomic, slot is in writing state) */
        value = TEST_VAL;

        /* Step 3: Store ready (release — publishes the value) */
        uint64_t ready = ST_READY | TEST_KEY;
        atomic_store_explicit(&head, ready, memory_order_release);
    }
    return NULL;
}

void *reader(void *arg) {
    (void)arg;

    uint64_t h = atomic_load_explicit(&head, memory_order_acquire);

    if ((h & STATE_MASK) == ST_READY && (h & KEY_MASK) == TEST_KEY) {
        /* Key visible and ready — value MUST be visible due to
         * release/acquire on head */
        assert(value == TEST_VAL);
    }
    return NULL;
}

int main(void) {
    atomic_store_explicit(&head, ST_EMPTY, memory_order_relaxed);
    value = 0;

    pthread_t t1, t2;
    pthread_create(&t1, NULL, writer, NULL);
    pthread_create(&t2, NULL, reader, NULL);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);

    return 0;
}
