# Insert/Find Visibility — GenMC Model

**File**: `insert_ordering.c`
**Bug**: Related to BUG-1 (insert correctness)
**Tool**: GenMC (C11 memory model exploration)
**Status**: PASS (3 executions)

## What This Model Proves

Verifies that the `release` store on the slot head (marking `st_ready`) creates
a happens-before relationship with the `acquire` load by a concurrent reader,
making the non-atomic value write visible.

## Model Structure

### Shared State

| Variable | Type | Meaning |
|----------|------|---------|
| `head` | `_Atomic uint64_t` | Slot head: packed state (top 8 bits) + key (bottom 56 bits) |
| `value` | `uint64_t` (non-atomic) | Entry value, protected by the CAS protocol |

State encoding: `ST_EMPTY = 0<<56`, `ST_WRITING = 1<<56`, `ST_READY = 2<<56`.

### Threads

**Writer (Thread 1)**:
1. CAS `head`: `ST_EMPTY -> ST_WRITING | TEST_KEY` with `memory_order_acquire`.
   Acquires exclusive write access to the slot.
2. Write `value = TEST_VAL` (non-atomic). Safe because slot is in WRITING state.
3. Store `head = ST_READY | TEST_KEY` with `memory_order_release`.
   Publishes the value to concurrent readers.

**Reader (Thread 2)**:
1. Load `head` with `memory_order_acquire`.
2. If state is `ST_READY` and key matches, assert `value == TEST_VAL`.

### Memory Orderings

- **CAS acquire**: Writer acquires the slot. Prevents reordering of value write
  before the CAS.
- **Store release**: Writer publishes the value. All prior writes (including
  non-atomic `value`) are visible to any thread that acquires this release.
- **Load acquire**: Reader synchronizes with writer's release. If it sees
  `ST_READY`, the happens-before chain guarantees `value` is visible.

## Assertion

If the reader sees `ST_READY | TEST_KEY`, `value` must equal `TEST_VAL`.
A violation would mean the non-atomic value write is not properly published
by the release/acquire protocol.

## How to Run

```bash
genmc -- insert_ordering.c
```

**Expected**: PASS — 3 executions explored (reader sees empty, writing, or ready).
