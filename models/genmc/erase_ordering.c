/*
 * GenMC model: Verify memory ordering for hashmap erase + find.
 *
 * Slot starts as ready with a valid value.
 * Thread 1 erases (CAS ready → erased, acq_rel).
 * Thread 2 loads head with acquire — if it still sees ready, value must be intact.
 *
 * Property: concurrent erase doesn't cause a reader to see a torn state.
 *
 * Run: genmc -- erase_ordering.c
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <pthread.h>

#define ST_READY   (2ULL << 56)
#define ST_ERASED  (3ULL << 56)
#define STATE_MASK (0xFFULL << 56)
#define KEY_MASK   ((1ULL << 56) - 1)

#define TEST_KEY 42ULL
#define TEST_VAL 0xDEADBEEFULL

_Atomic uint64_t head;
uint64_t         value;

void *eraser(void *arg) {
    (void)arg;

    uint64_t expected = ST_READY | TEST_KEY;
    uint64_t desired  = ST_ERASED | TEST_KEY;

    /* CAS ready → erased with acq_rel */
    atomic_compare_exchange_strong_explicit(&head, &expected, desired,
        memory_order_acq_rel, memory_order_relaxed);

    return NULL;
}

void *reader(void *arg) {
    (void)arg;

    uint64_t h = atomic_load_explicit(&head, memory_order_acquire);
    uint64_t state = h & STATE_MASK;

    if (state == ST_READY) {
        /* Still ready — value must be valid */
        assert(value == TEST_VAL);
    }
    /* If erased — logically deleted, no assertion needed.
     * Just verifying the reader doesn't see a torn state. */

    return NULL;
}

int main(void) {
    /* Pre-condition: slot contains a ready key with valid value */
    atomic_store_explicit(&head, ST_READY | TEST_KEY, memory_order_relaxed);
    value = TEST_VAL;

    pthread_t t1, t2;
    pthread_create(&t1, NULL, eraser, NULL);
    pthread_create(&t2, NULL, reader, NULL);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);

    return 0;
}
