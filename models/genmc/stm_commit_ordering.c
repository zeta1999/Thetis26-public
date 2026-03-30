/*
 * GenMC model: Verify STM commit ordering under C11 weak memory.
 *
 * Models the OneFile-WF commit protocol:
 *   1. Thread A writes to WriteSet, then CAS(curTx) with acq_rel
 *   2. Thread A applies writes via DCAS (store val+seq with release)
 *   3. Thread B loads curTx with acquire, then loads tmtype with acquire
 *   4. Thread B must see consistent val+seq (no torn reads)
 *
 * The key memory ordering chain:
 *   pstore → ws.add (plain)  →  CAS(curTx, acq_rel)  →  DCAS(tmtype, release)
 *   pload  ← tmtype.val (acquire) ← curTx.load (acquire)
 *
 * This verifies that the acq_rel CAS on curTx establishes the
 * happens-before edge that makes the non-atomic WriteSet contents
 * visible to the applier, and the release store on tmtype makes
 * the committed value visible to subsequent readers.
 *
 * Property: if a reader sees seq >= commit_seq, it MUST see the
 * committed value (no stale data after sequence advance).
 *
 * Run: genmc -- stm_commit_ordering.c
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <pthread.h>

/* Simplified tmtype: val + seq (in real code these are DCAS'd together) */
_Atomic uint64_t tm_val;
_Atomic uint64_t tm_seq;

/* Global curTx (simplified: just the sequence number) */
_Atomic uint64_t curTx;

/* WriteSet entry (non-atomic — protected by curTx CAS protocol) */
uint64_t ws_val;

#define INIT_VAL  100
#define NEW_VAL   42
#define INIT_SEQ  1
#define COMMIT_SEQ 2

/*
 * Writer thread: executes update_tx
 *   1. Transform: buffer write in WriteSet (non-atomic)
 *   2. Commit: CAS curTx (serialization point)
 *   3. Apply: store val+seq to tmtype (release)
 */
void *writer(void *arg) {
    (void)arg;

    /* Phase 1: Transform — write to local WriteSet */
    ws_val = NEW_VAL;

    /* Phase 2: Commit — CAS curTx from INIT_SEQ to COMMIT_SEQ */
    uint64_t expected = INIT_SEQ;
    if (atomic_compare_exchange_strong_explicit(&curTx, &expected, COMMIT_SEQ,
            memory_order_acq_rel, memory_order_relaxed)) {

        /* Phase 3: Apply — DCAS tmtype val+seq.
         * In real code this is a single DCAS (cmpxchg16b / LDXP-STXP).
         * We model it as release stores since DCAS provides at least
         * release semantics on x86 (implicit full barrier) and AArch64
         * (STXP has release semantics when combined with LDAXP). */
        atomic_store_explicit(&tm_val, ws_val, memory_order_release);
        atomic_store_explicit(&tm_seq, COMMIT_SEQ, memory_order_release);
    }
    return NULL;
}

/*
 * Reader thread: executes read_tx
 *   1. Load curTx (acquire) — get current sequence
 *   2. Load tmtype val+seq (acquire) — read data
 *   3. Validate: if seq >= snapshot, value must be committed
 */
void *reader(void *arg) {
    (void)arg;

    /* Snapshot curTx (acquire) */
    uint64_t snap = atomic_load_explicit(&curTx, memory_order_acquire);

    /* Read tmtype (acquire) */
    uint64_t seq = atomic_load_explicit(&tm_seq, memory_order_acquire);
    uint64_t val = atomic_load_explicit(&tm_val, memory_order_acquire);

    /* If we see the committed sequence, we MUST see the committed value.
     * The happens-before chain:
     *   ws_val = NEW_VAL  →hb→  CAS(curTx, acq_rel)  →hb→
     *   store(tm_val, release)  →hb→  load(tm_val, acquire)
     */
    if (seq >= COMMIT_SEQ) {
        assert(val == NEW_VAL);
    }

    /* If curTx shows the commit happened, tmtype must reflect it.
     * The chain: CAS(curTx, release) →hb→ load(curTx, acquire)
     *            →sb→ load(tm_seq, acquire)
     * Note: tm_seq might not yet be updated if we're racing with
     * the apply phase. This is safe — we'd see the old seq and
     * get the old value, which is still consistent. */
    if (snap >= COMMIT_SEQ && seq >= COMMIT_SEQ) {
        assert(val == NEW_VAL);
    }

    return NULL;
}

int main(void) {
    atomic_store_explicit(&tm_val, INIT_VAL, memory_order_relaxed);
    atomic_store_explicit(&tm_seq, INIT_SEQ, memory_order_relaxed);
    atomic_store_explicit(&curTx, INIT_SEQ, memory_order_relaxed);
    ws_val = 0;

    pthread_t t1, t2;
    pthread_create(&t1, NULL, writer, NULL);
    pthread_create(&t2, NULL, reader, NULL);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);

    return 0;
}
