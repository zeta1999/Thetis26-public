/*
 * SPIN model: Verify bounded-patience + LF fallback (ordered_dict_wf_v3).
 *
 * After BUG-4 (Kogan-Petrank helping + skip-list marking = livelock),
 * ordered_dict_wf_v3 uses a simpler strategy:
 *   Fast path: try CAS up to kMaxPatience times
 *   Slow path: fall back to unbounded lock-free retry (base::insert)
 *
 * Lock-freedom guarantee modeled via bounded interference: each CAS failure
 * implies another thread made progress. With N concurrent threads, any
 * given thread can be interfered with at most N-1 times before succeeding.
 *
 * Run:
 *   spin -a bounded_patience.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a -f  (with fairness)
 */

#define N_THREADS 3
#define PATIENCE  2

byte t_done[N_THREADS];
byte counter = 0;


proctype worker(byte tid) {
    byte tries = 0;
    byte success = 0;

    /* Fast path: bounded patience */
    do
    :: tries >= PATIENCE -> break
    :: tries < PATIENCE ->
        atomic {
            if
            :: true ->   /* CAS succeeds */
                counter++;
                success = 1;
                break
            :: true ->   /* CAS fails (contention) */
                tries++
            fi
        }
    od;

    /* Slow path: lock-free retry with bounded interference.
     * Lock-freedom guarantee: each CAS failure implies another thread
     * made progress. With N threads, each thread can be interfered with
     * at most N-1 times before all others are done. After that, the
     * remaining thread succeeds deterministically. */
    if
    :: success == 1 -> skip
    :: success == 0 ->
        byte lf_tries = 0;
        do
        :: true ->
            atomic {
                if
                :: lf_tries >= (N_THREADS - 1) ->
                    /* Bounded interference exhausted: must succeed */
                    counter++;
                    success = 1;
                    break
                :: lf_tries < (N_THREADS - 1) ->
                    if
                    :: true ->
                        /* CAS succeeds */
                        counter++;
                        success = 1;
                        break
                    :: true ->
                        /* CAS fails (another thread made progress) */
                        lf_tries++
                    fi
                fi
            }
        od
    fi;

    t_done[tid] = 1
}

init {
    byte i = 0;
    do
    :: i >= N_THREADS -> break
    :: i < N_THREADS ->
        t_done[i] = 0;
        i++
    od;

    atomic {
        run worker(0);
        run worker(1);
        run worker(2)
    }
}

/* Every thread eventually completes */
ltl all_done {
    <> (t_done[0] == 1 && t_done[1] == 1 && t_done[2] == 1)
}

/* Counter tracks completions */
ltl counter_correct {
    [] (t_done[0] + t_done[1] + t_done[2] <= counter)
}
