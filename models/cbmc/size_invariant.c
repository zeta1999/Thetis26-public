// UNWIND: 8
//
// CBMC model: Verify that count_ tracks the number of ready slots
// after a sequence of insert + erase operations.
//
// Phase 3 (BUG-2): Expected to find a counterexample showing drift
// when slot CAS and count update are separate steps.

#include <assert.h>
#include <stdbool.h>

// Use CBMC's nondeterministic choice
extern int nondet_int(void);
extern bool nondet_bool(void);

#define NUM_SLOTS 4
#define MAX_OPS   6

typedef enum { EMPTY, WRITING, READY, ERASED } slot_state_t;

typedef struct {
    slot_state_t state;
    int key;
} slot_t;

static slot_t table[NUM_SLOTS];
static int count = 0;  // The counter under test

// Count actually-ready slots (ground truth)
static int count_ready(void) {
    int n = 0;
    for (int i = 0; i < NUM_SLOTS; i++) {
        if (table[i].state == READY)
            n++;
    }
    return n;
}

// Insert: empty → ready, then count++
// Models the real code where CAS(slot) and fetch_add(count) are separate.
static bool do_insert(int key) {
    int start = key % NUM_SLOTS;
    for (int step = 0; step < NUM_SLOTS; step++) {
        int idx = (start + step) % NUM_SLOTS;
        if (table[idx].state == EMPTY) {
            table[idx].state = WRITING;
            table[idx].key = key;
            table[idx].state = READY;
            // *** GAP: another thread could observe ready but count hasn't incremented ***
            count++;
            return true;
        }
        if (table[idx].state == READY && table[idx].key == key) {
            return true;  // Duplicate
        }
    }
    return false;  // Full
}

// Erase: ready → erased, then count--
static bool do_erase(int key) {
    int start = key % NUM_SLOTS;
    for (int step = 0; step < NUM_SLOTS; step++) {
        int idx = (start + step) % NUM_SLOTS;
        if (table[idx].state == READY && table[idx].key == key) {
            table[idx].state = ERASED;
            // *** GAP: slot is erased but count hasn't decremented ***
            count--;
            return true;
        }
        if (table[idx].state == EMPTY) {
            return false;  // Not found
        }
    }
    return false;
}

int main(void) {
    // Initialize
    for (int i = 0; i < NUM_SLOTS; i++) {
        table[i].state = EMPTY;
        table[i].key = 0;
    }
    count = 0;

    // Run a nondeterministic sequence of operations
    for (int op = 0; op < MAX_OPS; op++) {
        int key = nondet_int();
        __CPROVER_assume(key >= 0 && key < 8);  // Bounded key range

        if (nondet_bool()) {
            do_insert(key);
        } else {
            do_erase(key);
        }
    }

    // Invariant check: count must equal actual ready slots
    assert(count == count_ready());

    return 0;
}
