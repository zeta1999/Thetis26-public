# Concurrent Insert Collision — GenMC Model

**File**: `find_ordering.c`
**Bug**: BUG-1 (CAS failure + advance fix)
**Tool**: GenMC (C11 memory model exploration)
**Status**: PASS (8 executions)

## What This Model Proves

Verifies that when two threads insert different keys hashing to the same slot,
both keys end up in the table. The CAS failure + advance pattern (the BUG-1
fix) correctly handles collisions under all C11 memory orderings.

## Model Structure

### Shared State

- `table_head[NUM_SLOTS]`: Array of `_Atomic uint64_t` slot heads.
- `table_value[NUM_SLOTS]`: Non-atomic values per slot.
- `insert_count`: Atomic counter of successful inserts.

### Threads

**Thread 1**: Inserts key=1 (hashes to slot 1).
**Thread 2**: Inserts key=1+NUM_SLOTS=5 (also hashes to slot 1 — collision).

Both use the `insert()` function which probes linearly:
1. CAS `table_head[idx]`: `ST_EMPTY -> ST_WRITING | key` (acquire).
2. Write value (non-atomic).
3. Store `ST_READY | key` (release).
4. On CAS failure: advance `idx = (idx + 1) % NUM_SLOTS` (the BUG-1 fix).

### Why This Tests BUG-1

The BUG-1 code retried the same slot on CAS failure (`--steps` canceled
`++steps`). The fix advances to the next slot. This model verifies that both
keys are placed in different slots under all interleavings.

## Assertion

After both threads complete: `insert_count == 2`. Both inserts succeeded.

## How to Run

```bash
genmc -- find_ordering.c
```

**Expected**: PASS — 8 executions (all orderings of two competing CAS operations).
