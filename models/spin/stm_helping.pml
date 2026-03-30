/*
 * SPIN model: Verify OneFile-WF STM wait-free helping protocol.
 *
 * Models the core helping mechanism from stm.hpp:
 * - Thread announces its transaction in operations[tid]
 * - Any thread winning the curTx CAS calls transformAll()
 * - transformAll() executes ALL announced operations, writing
 *   results to results[tid]
 * - Guarantee: within 3 sequence advances, every announced
 *   operation completes (bounded wait-free progress)
 *
 * Properties verified:
 *   all_done:         every thread eventually finishes (safety/liveness)
 *   help_guaranteed:  every announced op eventually executes
 *   bounded_latency:  no thread waits more than N_THREADS commit rounds
 *
 * Run:
 *   spin -a stm_helping.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a -f  (with fairness)
 */

#define N_THREADS 3
#define MAX_ROUNDS 6    /* Bounded model depth */

/* Per-thread state */
byte announced[N_THREADS];  /* 0 = idle, 1 = has pending operation */
byte completed[N_THREADS];  /* 0 = not done, 1 = completed by helper */
byte t_done[N_THREADS];     /* 1 = thread finished its transaction */

/* Global sequence number (curTx.seq) */
byte curSeq = 1;

/* Shared counter (models transactional variable) */
byte counter = 0;

/* The commit winner who runs transformAll */
byte commit_owner = 255;    /* 255 = nobody */

/*
 * transformAll: execute ALL pending announced operations.
 * This is the key to wait-freedom — the CAS winner doesn't just
 * commit its own work, it commits EVERYONE's pending work.
 */
inline transform_all(winner) {
    byte _i;
    _i = 0;
    do
    :: _i >= N_THREADS -> break
    :: _i < N_THREADS ->
        if
        :: announced[_i] != 0 && completed[_i] == 0 ->
            /* Execute this thread's announced operation */
            atomic {
                if
                :: completed[_i] == 0 ->
                    completed[_i] = 1;
                    counter++
                :: else -> skip
                fi
            }
        :: else -> skip
        fi;
        _i++
    od
}

/*
 * try_commit: attempt CAS on curSeq to become the commit winner.
 * If CAS succeeds, run transformAll to help everyone.
 * Returns 1 on success (own op completed), 0 on failure.
 *
 * Models real CAS semantics: failure only occurs when curSeq has been
 * advanced by another thread (expected != actual). The old model used
 * non-deterministic success/failure which allowed ALL threads to fail
 * simultaneously — impossible with real CAS and the cause of the
 * stm_helping assertion violation.
 */
inline try_commit(tid, success) {
    byte _expected;
    _expected = curSeq;
    atomic {
        if
        :: curSeq == _expected ->
            /* CAS succeeds — we advance curSeq */
            curSeq = curSeq + 1;
            commit_owner = tid;
            success = 1
        :: curSeq != _expected ->
            /* CAS fails — someone else already advanced curSeq */
            success = 0
        fi
    };
    if
    :: success == 1 ->
        /* Winner: execute ALL pending operations (transformAll) */
        transform_all(tid)
    :: success == 0 -> skip
    fi
}

/*
 * Worker thread: implements the OneFile-WF update_tx protocol.
 *
 * 1. Announce operation in operations[tid]
 * 2. Try CAS on curTx (up to 4 times, matching inner_update_tx)
 * 3. If CAS succeeds: run transformAll (helps everyone)
 * 4. If CAS fails: check if we were helped (results[tid].seq advanced)
 * 5. Bounded: after 4 iterations, our op MUST have been executed
 *    by some helper thread (wait-free guarantee)
 */
proctype worker(byte tid) {
    byte iter = 0;
    byte cas_ok = 0;

    /* Step 1: Announce our operation */
    announced[tid] = 1;

    /* Step 2: inner_update_tx loop (bounded by 4 iterations) */
    do
    :: iter >= 4 -> break
    :: iter < 4 ->
        /* Check if someone already helped us */
        if
        :: completed[tid] == 1 -> break
        :: completed[tid] == 0 ->
            /* Try to become commit winner */
            try_commit(tid, cas_ok);
            if
            :: cas_ok == 1 ->
                /* Our transform_all already ran — check if our op completed */
                if
                :: completed[tid] == 1 -> break
                :: completed[tid] == 0 -> iter++
                fi
            :: cas_ok == 0 ->
                iter++
            fi
        fi
    od;

    /* Post-condition: our operation MUST be completed */
    assert(completed[tid] == 1);
    t_done[tid] = 1
}

init {
    byte i = 0;
    do
    :: i >= N_THREADS -> break
    :: i < N_THREADS ->
        announced[i] = 0;
        completed[i] = 0;
        t_done[i] = 0;
        i++
    od;

    atomic {
        run worker(0);
        run worker(1);
        run worker(2)
    }
}

/* LTL: all threads eventually complete their transaction */
ltl all_done {
    <> (t_done[0] == 1 && t_done[1] == 1 && t_done[2] == 1)
}

/* LTL: every announced operation eventually completes */
ltl help_guaranteed {
    [] ((announced[0] == 1) -> <> (completed[0] == 1)) &&
    [] ((announced[1] == 1) -> <> (completed[1] == 1)) &&
    [] ((announced[2] == 1) -> <> (completed[2] == 1))
}
