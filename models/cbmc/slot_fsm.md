# Slot State Machine Correctness — CBMC Model

**File**: `slot_fsm.c`
**Bug**: Slot FSM invariant verification
**Tool**: CBMC (bounded model checking / symbolic verification)
**Status**: PASS (all invariants hold)

## What This Model Proves

Verifies that the slot state machine transitions are valid and that key
visibility invariants hold at every step. The FSM itself is correct — bugs
are in the multi-step interaction between FSM and counter (BUG-2), not in
the FSM alone.

## State Machine

```
empty -> writing -> ready -> erased -> empty (cycle)
```

Only valid transitions are allowed. Any other transition is rejected by
`valid_transition()`.

## Model Structure

### CBMC Harness

Runs 5 nondeterministic transitions:
1. Pick a random target state (`nondet_int()`, constrained to EMPTY..ERASED).
2. Check if transition is valid via `valid_transition(from, to)`.
3. If valid, apply the transition and check invariants.

### Invariants Checked

**During WRITING**: Key is written (`slot.key = new_key`, constrained `> 0`).

**Entering READY**: Key must be set (`assert(slot.key > 0)`).

**Entering ERASED**: Key is cleared (`slot.key = 0`).

**Terminal checks**:
- If `READY`: `key > 0` (readable).
- If `EMPTY` or `ERASED`: `key == 0` (no stale data).

## How to Run

```bash
cbmc --unwind 6 slot_fsm.c
```

**Expected**: VERIFICATION SUCCESSFUL — all assertions hold for every possible
transition sequence.
