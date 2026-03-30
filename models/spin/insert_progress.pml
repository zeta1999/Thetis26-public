/*
 * SPIN model: Verify insert livelock freedom.
 *
 * Two threads insert into a 4-slot table. Each probes linearly.
 * Verifies LTL: every inserting thread eventually finishes.
 *
 * Run:
 *   spin -a insert_progress.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a
 */

#define NUM_SLOTS  4
#define MAX_PROBE  4
#define NUM_THREADS 2

/* Slot states */
#define EMPTY  0
#define READY  1

byte table[NUM_SLOTS];  /* slot state */
byte table_key[NUM_SLOTS]; /* slot key (0 = none) */

/* Per-thread state */
byte t_done[NUM_THREADS];

/* Thread 0: insert key=1 (hashes to slot 1) */
active proctype inserter0() {
    byte idx = 1;  /* hash(1) % 4 */
    byte steps = 0;
    byte key = 1;

    do
    :: steps >= MAX_PROBE ->
        t_done[0] = 1;
        break
    :: steps < MAX_PROBE ->
        if
        :: table[idx] == EMPTY ->
            atomic {
                if
                :: table[idx] == EMPTY ->   /* CAS succeeds */
                    table[idx] = READY;
                    table_key[idx] = key;
                    t_done[0] = 1;
                    break
                :: else ->                  /* CAS fails — advance (FIX) */
                    idx = (idx + 1) % NUM_SLOTS;
                    steps++
                fi
            }
        :: table[idx] == READY && table_key[idx] == key ->
            t_done[0] = 1;  /* duplicate */
            break
        :: else ->
            idx = (idx + 1) % NUM_SLOTS;
            steps++
        fi
    od
}

/* Thread 1: insert key=5 (hashes to slot 1 — same bucket!) */
active proctype inserter1() {
    byte idx = 1;  /* hash(5) % 4 = 1 */
    byte steps = 0;
    byte key = 5;

    do
    :: steps >= MAX_PROBE ->
        t_done[1] = 1;
        break
    :: steps < MAX_PROBE ->
        if
        :: table[idx] == EMPTY ->
            atomic {
                if
                :: table[idx] == EMPTY ->
                    table[idx] = READY;
                    table_key[idx] = key;
                    t_done[1] = 1;
                    break
                :: else ->
                    idx = (idx + 1) % NUM_SLOTS;
                    steps++
                fi
            }
        :: table[idx] == READY && table_key[idx] == key ->
            t_done[1] = 1;
            break
        :: else ->
            idx = (idx + 1) % NUM_SLOTS;
            steps++
        fi
    od
}

/* LTL: both threads eventually finish */
ltl progress { <> (t_done[0] == 1 && t_done[1] == 1) }
