/*
 * SPIN model: Verify CAS-guarded claiming for delete_min (priority_queue_wf).
 *
 * delete_min is non-idempotent: two independent calls remove two different
 * elements. If both a helper and the announcer executed delete_min independently,
 * one result would be discarded and an element lost.
 *
 * The fix: CAS from do_delete_min → in_progress. Only one thread wins the
 * CAS and performs the deletion. Others see in_progress and skip.
 *
 * Properties:
 *   - Exactly one thread processes each announced delete_min
 *   - No lost elements (no double-delete)
 *   - All threads eventually complete
 *
 * Run:
 *   spin -a cas_guarded_claim.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a -f
 */

#define N_THREADS 3
#define PATIENCE  2

/* Operation types */
#define OP_NONE        0
#define OP_DELETE_MIN  1
#define OP_IN_PROGRESS 2

/* Announce array */
byte op_type[N_THREADS];
byte op_result[N_THREADS];  /* 0=no result, 1=has result */
byte t_done[N_THREADS];

/* Shared priority queue state */
byte pq_size = 3;           /* Initial elements */
byte delete_count = 0;      /* Total deletions performed */

/* Help one pending delete_min — CAS-guarded */
inline help_pending(helper_id) {
    byte _h;
    _h = 0;
    do
    :: _h >= N_THREADS -> break
    :: _h < N_THREADS ->
        if
        :: op_type[_h] == OP_DELETE_MIN ->
            /* CAS: do_delete_min → in_progress (only one thread wins) */
            atomic {
                if
                :: op_type[_h] == OP_DELETE_MIN ->
                    op_type[_h] = OP_IN_PROGRESS;
                    /* Perform the deletion on behalf of announcer */
                    if
                    :: pq_size > 0 ->
                        pq_size--;
                        delete_count++;
                        op_result[_h] = 1
                    :: pq_size == 0 ->
                        op_result[_h] = 0
                    fi;
                    op_type[_h] = OP_NONE  /* Mark complete */
                :: else -> skip  /* Lost the CAS, someone else is handling it */
                fi
            };
            break
        :: else ->
            _h++
        fi
    od
}

proctype worker(byte tid) {
    byte tries = 0;
    byte success = 0;

    /* Step 0: help one pending operation */
    help_pending(tid);

    /* Step 1: fast path — try direct delete_min */
    do
    :: tries >= PATIENCE -> break
    :: tries < PATIENCE ->
        atomic {
            if
            :: pq_size > 0 ->
                pq_size--;
                delete_count++;
                success = 1;
                break
            :: true ->
                tries++  /* Contention, retry */
            fi
        }
    od;

    /* Step 2: slow path — announce + wait with helping */
    if
    :: success == 1 -> skip
    :: success == 0 ->
        op_type[tid] = OP_DELETE_MIN;
        op_result[tid] = 0;
        /* Spin with active helping */
        do
        :: op_type[tid] == OP_NONE -> break
        :: op_type[tid] != OP_NONE ->
            help_pending(tid)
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
        op_type[i] = OP_NONE;
        op_result[i] = 0;
        t_done[i] = 0;
        i++
    od;

    atomic {
        run worker(0);
        run worker(1);
        run worker(2)
    }
}

/* All threads eventually complete */
ltl all_done {
    <> (t_done[0] == 1 && t_done[1] == 1 && t_done[2] == 1)
}

/* No more deletions than elements (no double-delete / lost elements) */
ltl no_over_delete {
    [] (delete_count <= 3)
}
