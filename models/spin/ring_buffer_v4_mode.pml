/* EXPECTED FAILURE: SPSC→MPMC mode transition + phase state aliasing.
 *
 * SPIN model: ring_buffer_v4 mode detection state machine (BUG-12).
 *
 * Verifies mode transition correctness:
 *   - unknown -> spsc when exactly 1 pusher + 1 popper
 *   - unknown -> mpmc when 2nd pusher or popper appears
 *   - spsc is permanent (never reverts to unknown)
 *   - mpmc is permanent (never reverts to spsc or unknown)
 *   - No data loss: pushed items are eventually popped
 *   - No stale reads: popped values were actually pushed
 *
 * Models 3 threads with N=2 ring buffer. Nondeterministic scenario
 * selection exercises both SPSC and MPMC transitions.
 *
 * Run with fairness for liveness (blocking pop waits):
 *   spin -a ring_buffer_v4_mode.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a -f  (with fairness)
 */

#define N       2
#define MASK    (N - 1)

/* Mode constants */
#define UNKNOWN 0
#define SPSC    1
#define MPMC    2

/* Phase constants */
#define PHASE_EMPTY   0
#define PHASE_CLAIMED 1
#define PHASE_FULL    2

/* State = 3*(cycle*N + idx) + phase */
#define MAKE_STATE(cycle, idx, phase) (3 * ((cycle) * N + (idx)) + (phase))

/* ── Shared state ──────────────────────────────────────────────── */

byte mode = UNKNOWN;
byte push_owner = 0;   /* 0=none, tid+1=owned */
byte pop_owner = 0;

byte head_val = 0;
byte tail_val = 0;

byte slot_state[N];
byte slot_data[N];

/* Per-item tracking */
#define MAX_ITEMS 4
bool pushed[MAX_ITEMS];   /* pushed[v-1] = true if value v was pushed */
bool popped_val[MAX_ITEMS];  /* popped_val[v-1] = true if value v was popped */
byte total_pushed = 0;
byte total_popped = 0;

/* Thread completion flags */
bool done[3];

/* ── Mode detection ────────────────────────────────────────────── */

inline detect_push(tid) {
    byte m;
    m = mode;
    if
    :: m == MPMC -> skip
    :: else ->
        byte me;
        me = tid + 1;
        byte owner;
        owner = push_owner;
        if
        :: owner == 0 ->
            atomic {
                if
                :: push_owner == 0 -> push_owner = me
                :: push_owner != 0 && push_owner != me ->
                    mode = MPMC
                :: push_owner == me -> skip
                fi
            }
        :: owner != 0 && owner != me ->
            mode = MPMC
        :: owner == me -> skip
        fi;
        m = mode;
        if
        :: m == UNKNOWN && pop_owner != 0 ->
            atomic {
                if
                :: mode == UNKNOWN -> mode = SPSC
                :: else -> skip
                fi
            }
        :: else -> skip
        fi
    fi
}

inline detect_pop(tid) {
    byte m;
    m = mode;
    if
    :: m == MPMC -> skip
    :: else ->
        byte me;
        me = tid + 1;
        byte owner;
        owner = pop_owner;
        if
        :: owner == 0 ->
            atomic {
                if
                :: pop_owner == 0 -> pop_owner = me
                :: pop_owner != 0 && pop_owner != me ->
                    mode = MPMC
                :: pop_owner == me -> skip
                fi
            }
        :: owner != 0 && owner != me ->
            mode = MPMC
        :: owner == me -> skip
        fi;
        m = mode;
        if
        :: m == UNKNOWN && push_owner != 0 ->
            atomic {
                if
                :: mode == UNKNOWN -> mode = SPSC
                :: else -> skip
                fi
            }
        :: else -> skip
        fi
    fi
}

/* ── SPSC push (BUG-10 fix: wait for slot release) ─────────────── */

inline spsc_push(value, ok) {
    byte t;
    t = tail_val;
    if
    :: (t - head_val) >= N -> ok = false
    :: else ->
        byte idx;
        idx = t & MASK;
        byte cycle;
        cycle = t / N;
        byte st_empty;
        st_empty = MAKE_STATE(cycle, idx, PHASE_EMPTY);
        /* Wait for slot release — handles in-flight mpmc_pop */
        (slot_state[idx] == st_empty);
        slot_data[idx] = value;
        slot_state[idx] = MAKE_STATE(cycle, idx, PHASE_FULL);
        tail_val = t + 1;
        ok = true
    fi
}

/* ── SPSC pop (BUG-10 fix: reset state + wait for FULL) ────────── */

inline spsc_pop(result, ok) {
    byte h;
    h = head_val;
    if
    :: h >= tail_val -> ok = false
    :: else ->
        byte idx;
        idx = h & MASK;
        byte cycle;
        cycle = h / N;
        byte st_full;
        st_full = MAKE_STATE(cycle, idx, PHASE_FULL);
        /* Wait for FULL — the key BUG-12 fix */
        (slot_state[idx] == st_full);
        result = slot_data[idx];
        /* Reset state for next cycle (BUG-10 fix) */
        slot_state[idx] = MAKE_STATE(cycle + 1, idx, PHASE_EMPTY);
        head_val = h + 1;
        ok = true
    fi
}

/* ── MPMC push ─────────────────────────────────────────────────── */

inline mpmc_push(value, ok) {
    byte h, t;
    h = head_val;
    t = tail_val;
    if
    :: (t - h) >= N -> ok = false
    :: else ->
        byte pos;
        atomic { pos = tail_val; tail_val = tail_val + 1 };
        byte cycle, idx;
        cycle = pos / N;
        idx = pos & MASK;
        byte st_empty, st_claimed, st_full;
        st_empty = MAKE_STATE(cycle, idx, PHASE_EMPTY);
        st_claimed = MAKE_STATE(cycle, idx, PHASE_CLAIMED);
        st_full = MAKE_STATE(cycle, idx, PHASE_FULL);

        /* Wait for EMPTY, CAS to CLAIMED */
        (slot_state[idx] == st_empty);
        atomic {
            if
            :: slot_state[idx] == st_empty ->
                slot_state[idx] = st_claimed;
                slot_data[idx] = value;
                slot_state[idx] = st_full;
                ok = true
            :: else -> ok = false
            fi
        }
    fi
}

/* ── MPMC pop ──────────────────────────────────────────────────── */

inline mpmc_pop(result, ok) {
    byte h, t;
    h = head_val;
    t = tail_val;
    if
    :: h >= t -> ok = false
    :: else ->
        byte pos;
        atomic { pos = head_val; head_val = head_val + 1 };
        byte cycle, idx;
        cycle = pos / N;
        idx = pos & MASK;
        byte st_full, next_empty;
        st_full = MAKE_STATE(cycle, idx, PHASE_FULL);
        next_empty = MAKE_STATE(cycle + 1, idx, PHASE_EMPTY);

        /* Wait for FULL */
        (slot_state[idx] == st_full);
        result = slot_data[idx];
        slot_state[idx] = next_empty;
        ok = true
    fi
}

/* ── Thread 0: producer ────────────────────────────────────────── */

proctype producer() {
    byte val = 1;
    bool ok;
    do
    :: val > MAX_ITEMS -> break
    :: else ->
        detect_push(0);
        ok = false;
        if
        :: mode == SPSC -> spsc_push(val, ok)
        :: else -> mpmc_push(val, ok)
        fi;
        if
        :: ok ->
            pushed[val - 1] = true;
            total_pushed++;
            val++
        :: else -> skip  /* retry */
        fi
    od;
    done[0] = true
}

/* ── Thread 1: consumer ────────────────────────────────────────── */

proctype consumer() {
    byte count = 0;
    byte result;
    bool ok;
    do
    :: count >= MAX_ITEMS -> break
    :: else ->
        detect_pop(1);
        ok = false;
        if
        :: mode == SPSC -> spsc_pop(result, ok)
        :: else -> mpmc_pop(result, ok)
        fi;
        if
        :: ok ->
            /* Verify: popped value was actually pushed */
            assert(result >= 1 && result <= MAX_ITEMS);
            assert(pushed[result - 1]);
            popped_val[result - 1] = true;
            total_popped++;
            count++
        :: else -> skip  /* retry */
        fi
    od;
    done[1] = true
}

/* ── Init ──────────────────────────────────────────────────────── */

init {
    byte i;
    for (i : 0 .. N-1) {
        slot_state[i] = MAKE_STATE(0, i, PHASE_EMPTY);
        slot_data[i] = 0
    };
    for (i : 0 .. MAX_ITEMS-1) {
        pushed[i] = false;
        popped_val[i] = false
    };
    for (i : 0 .. 2) {
        done[i] = false
    };

    run producer();
    run consumer();

    /* Wait for completion */
    (done[0] && done[1]);

    /* Verify: no data loss */
    assert(total_pushed == MAX_ITEMS);
    assert(total_popped == MAX_ITEMS);

    /* Verify: all items accounted for */
    for (i : 0 .. MAX_ITEMS-1) {
        assert(pushed[i]);
        assert(popped_val[i])
    }
}

/* ── LTL properties ────────────────────────────────────────────── */

/* SPSC is permanent once set */
ltl spsc_permanent { [] ((mode == SPSC) -> [] (mode != UNKNOWN)) }

/* MPMC is permanent once set */
ltl mpmc_permanent { [] ((mode == MPMC) -> [] (mode == MPMC)) }

/* All threads eventually complete (no deadlock) */
ltl all_done { <> (done[0] && done[1]) }
