# Erase/Find Consistency — GenMC Model

**File**: `erase_ordering.c`
**Bug**: Hashmap erase correctness
**Tool**: GenMC (C11 memory model exploration)
**Status**: PASS (2 executions)

## What This Model Proves

Verifies that a concurrent erase (CAS `ready -> erased`) does not cause a
reader to see a torn state. If the reader still sees `ST_READY`, the value
must be intact.

## Model Structure

### Shared State

- `head`: `_Atomic uint64_t` — slot head (state + key).
- `value`: Non-atomic value, set before the slot was made ready.

Initial state: `head = ST_READY | TEST_KEY`, `value = TEST_VAL`.

### Threads

**Eraser (Thread 1)**:
CAS `head`: `ST_READY | TEST_KEY -> ST_ERASED | TEST_KEY` with `acq_rel`.

**Reader (Thread 2)**:
1. Load `head` with `acquire`.
2. If state is `ST_READY`, assert `value == TEST_VAL`.

### Memory Orderings

- **CAS acq_rel**: The eraser's CAS is both an acquire (reads current state)
  and a release (publishes the erased state). This ensures the state transition
  is atomic and visible.
- **Load acquire**: The reader synchronizes with the initial release that made
  the slot ready. If it sees `ST_READY`, the value is guaranteed visible.

## Assertion

If the reader sees `ST_READY`, `value` must be `TEST_VAL`. The eraser cannot
corrupt the value — it only changes the state.

## How to Run

```bash
genmc -- erase_ordering.c
```

**Expected**: PASS — 2 executions (reader sees ready or erased).
