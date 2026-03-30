/*
 * SPIN model: Verify Kogan-Petrank wait-free helping protocol.
 *
 * Models the actual ring_buffer_wf_v3 / priority_queue_wf pattern:
 * - Before each operation: help_one()
 * - Fast path: try CAS up to PATIENCE times
 * - Slow path: announce, then SPIN WITH HELPING until completed
 *
 * The key insight is that threads in the slow-path spin loop
 * continuously call help_one(), which is what guarantees bounded
 * progress: if all N threads are in slow path, each one helps
 * another, guaranteeing every announced op completes in O(N) rounds.
 *
 * Run:
 *   spin -a wf_helping.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a -f  (with fairness)
 */

#define N_THREADS  3
#define PATIENCE   2

/* Announce array: 0 = no op, 1 = pending */
byte announce[N_THREADS];
/* Whether the announced op has been completed */
byte completed[N_THREADS];
/* Thread done flags */
byte t_done[N_THREADS];

/* Shared counter (the data structure's logical state) */
byte counter = 0;

/* Help one pending operation — round-robin scan */
inline help_one(helper_id) {
    byte _v;
    _v = 0;
    do
    :: _v >= N_THREADS -> break
    :: _v < N_THREADS ->
        if
        :: announce[_v] != 0 && completed[_v] == 0 ->
            /* Help this thread's announced operation */
            atomic {
                if
                :: completed[_v] == 0 ->
                    completed[_v] = 1;
                    counter++
                :: else -> skip  /* Already helped by someone else */
                fi
            };
            break
        :: else ->
            _v++
        fi
    od
}

/* Worker: tries to increment the shared counter (wait-free) */
proctype worker(byte tid) {
    byte tries = 0;
    byte success = 0;

    /* Step 0: help one pending operation before own work */
    help_one(tid);

    /* Step 1: fast path — try direct CAS with bounded patience */
    do
    :: tries >= PATIENCE -> break
    :: tries < PATIENCE ->
        atomic {
            if
            :: true ->   /* CAS succeeds (nondeterministic) */
                counter++;
                success = 1;
                break
            :: true ->   /* CAS fails (contention) */
                tries++
            fi
        }
    od;

    /* Step 2: slow path — announce and help while waiting */
    if
    :: success == 1 -> skip  /* Fast path succeeded */
    :: success == 0 ->
        announce[tid] = 1;
        /* Spin WITH HELPING — this is the critical fix.
         * Threads don't just passively wait; they actively help
         * other threads. This creates the bounded progress guarantee:
         * in each round of helping, at least one announced op completes. */
        do
        :: completed[tid] == 1 -> break
        :: completed[tid] == 0 ->
            help_one(tid)  /* Active helping while waiting */
        od;
        success = 1
    fi;

    t_done[tid] = 1
}

init {
    byte i = 0;
    do
    :: i >= N_THREADS -> break
    :: i < N_THREADS ->
        announce[i] = 0;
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

/* LTL: every thread eventually completes */
ltl all_done {
    <> (t_done[0] == 1 && t_done[1] == 1 && t_done[2] == 1)
}

/* LTL: every announced op eventually completes */
ltl help_guarantee {
    [] ((announce[0] == 1) -> <> (completed[0] == 1)) &&
    [] ((announce[1] == 1) -> <> (completed[1] == 1)) &&
    [] ((announce[2] == 1) -> <> (completed[2] == 1))
}
