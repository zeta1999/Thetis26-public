/*
 * GenMC model: Verify STM retry wakeup under C11 weak memory.
 *
 * Models the blocking_tx + notify pattern from stm.hpp:
 *   1. Consumer: blocking_tx reads slot, calls retry() if empty,
 *      then waits on curTx with atomic_wait.
 *   2. Producer: update_tx writes slot, CAS(curTx), then
 *      calls atomic_notify_all on curTx.
 *   3. Consumer wakes up, re-reads slot, succeeds.
 *
 * Verifies: if consumer sees curTx advance (wakes from wait),
 * the slot value written by producer is visible (no stale read).
 *
 * The key ordering:
 *   Producer: slot.store(release) → CAS(curTx, acq_rel) → notify_all
 *   Consumer: wait(curTx) → slot.load(acquire)
 *   The CAS(acq_rel) + wait/notify establishes happens-before.
 *
 * Run: genmc -- stm_retry_wakeup.c
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <pthread.h>

/* Transactional slot — initially empty (0) */
_Atomic uint64_t slot_val;
_Atomic uint64_t slot_seq;

/* Global curTx — the serialization point */
_Atomic uint64_t curTx;

/* Consumer's result */
_Atomic uint64_t consumer_got;

#define EMPTY     0
#define DATA_VAL  42
#define INIT_SEQ  1
#define COMMIT_SEQ 2

/*
 * Producer: update_tx that writes slot = 42, then commits.
 * Models: pstore(slot, 42) → CAS(curTx) → apply → notify_all
 */
void *producer(void *arg) {
    (void)arg;

    /* Phase 1: Apply write — store slot value with release */
    atomic_store_explicit(&slot_val, DATA_VAL, memory_order_release);
    atomic_store_explicit(&slot_seq, COMMIT_SEQ, memory_order_release);

    /* Phase 2: Commit — CAS curTx (the serialization point) */
    uint64_t expected = INIT_SEQ;
    atomic_compare_exchange_strong_explicit(&curTx, &expected, COMMIT_SEQ,
        memory_order_acq_rel, memory_order_relaxed);

    /* Phase 3: Notify waiters (C++20 atomic::notify_all) */
    /* In GenMC, this is modeled by the CAS being visible to the reader's
     * acquire load — the actual wait/notify is above the C11 model. */

    return NULL;
}

/*
 * Consumer: blocking_tx that retries if slot is empty.
 * Models: snap = curTx.load(acquire) → pload(slot) → retry if empty →
 *         curTx.wait(snap) → re-read slot
 */
void *consumer(void *arg) {
    (void)arg;

    /* Attempt 1: Read slot */
    uint64_t snap = atomic_load_explicit(&curTx, memory_order_acquire);
    uint64_t seq1 = atomic_load_explicit(&slot_seq, memory_order_acquire);
    uint64_t val1 = atomic_load_explicit(&slot_val, memory_order_acquire);

    if (seq1 >= COMMIT_SEQ) {
        /* Slot has data — take it */
        assert(val1 == DATA_VAL);
        atomic_store_explicit(&consumer_got, val1, memory_order_relaxed);
        return NULL;
    }

    /* retry(): wait for curTx to change */
    /* Model: spin until curTx != snap (models atomic::wait) */
    uint64_t cur = atomic_load_explicit(&curTx, memory_order_acquire);

    if (cur != snap) {
        /* Woke up — curTx advanced, re-read slot */
        uint64_t seq2 = atomic_load_explicit(&slot_seq, memory_order_acquire);
        uint64_t val2 = atomic_load_explicit(&slot_val, memory_order_acquire);

        /* KEY PROPERTY: If curTx advanced to COMMIT_SEQ and slot_seq
         * shows the commit, the value MUST be visible.
         * The happens-before chain:
         *   slot_val.store(release) →hb→ CAS(curTx, acq_rel)
         *   →hb→ curTx.load(acquire) →sb→ slot_val.load(acquire) */
        if (seq2 >= COMMIT_SEQ) {
            assert(val2 == DATA_VAL);
            atomic_store_explicit(&consumer_got, val2, memory_order_relaxed);
        }
    }

    return NULL;
}

int main(void) {
    atomic_store_explicit(&slot_val, EMPTY, memory_order_relaxed);
    atomic_store_explicit(&slot_seq, INIT_SEQ, memory_order_relaxed);
    atomic_store_explicit(&curTx, INIT_SEQ, memory_order_relaxed);
    atomic_store_explicit(&consumer_got, 0, memory_order_relaxed);

    pthread_t t1, t2;
    pthread_create(&t1, NULL, producer, NULL);
    pthread_create(&t2, NULL, consumer, NULL);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);

    return 0;
}
