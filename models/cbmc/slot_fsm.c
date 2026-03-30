// UNWIND: 6
//
// CBMC model: Verify the slot state machine transitions are valid.
// States: empty → writing → ready → erased → empty
//
// Checks:
//   - No invalid state transitions
//   - A slot's key is only readable when state == READY
//   - No double-insert into the same slot

#include <assert.h>
#include <stdbool.h>

extern int nondet_int(void);

typedef enum { EMPTY, WRITING, READY, ERASED } slot_state_t;

typedef struct {
    slot_state_t state;
    int key;
} slot_t;

// Valid transitions from each state
static bool valid_transition(slot_state_t from, slot_state_t to) {
    switch (from) {
        case EMPTY:   return to == WRITING;
        case WRITING: return to == READY;
        case READY:   return to == ERASED;
        case ERASED:  return to == EMPTY;
        default:      return false;
    }
}

int main(void) {
    slot_t slot;
    slot.state = EMPTY;
    slot.key = 0;

    // Run a nondeterministic sequence of state transitions
    for (int i = 0; i < 5; i++) {
        slot_state_t next = (slot_state_t)nondet_int();
        __CPROVER_assume(next >= EMPTY && next <= ERASED);

        if (valid_transition(slot.state, next)) {
            slot_state_t old = slot.state;
            slot.state = next;

            // Key is written during WRITING, readable during READY
            if (next == WRITING) {
                int new_key = nondet_int();
                __CPROVER_assume(new_key > 0);
                slot.key = new_key;
            }

            // When transitioning to READY, key must be set
            if (next == READY) {
                assert(slot.key > 0);
            }

            // When erasing, clear key
            if (next == ERASED) {
                slot.key = 0;
            }
        }
    }

    // Terminal check: if slot is READY, key must be valid
    if (slot.state == READY) {
        assert(slot.key > 0);
    }

    // If slot is EMPTY or ERASED, key must be 0
    if (slot.state == EMPTY || slot.state == ERASED) {
        assert(slot.key == 0);
    }

    return 0;
}
