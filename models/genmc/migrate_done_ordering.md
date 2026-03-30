# Migration Completion Ordering — GenMC Model

**File**: `migrate_done_ordering.c`
**Bug**: BUG-13 (Race 1: premature table swing)
**Tool**: GenMC (C11 memory model exploration)
**Status**: PASS (6 executions)

## What This Model Proves

Verifies that the C11 release sequence on `migrate_done.fetch_add()` correctly
propagates all prior migration stores from multiple migrator threads to the
swinger thread. This is the C11 memory-model-level proof for the TLA+ model's
`NoGhostEntries` property.

## Model Structure

### Shared State

- `old_slots[2]`: Old table slots (`_Atomic uint64_t`).
- `new_slots[2]`: New table slots (`_Atomic uint64_t`).
- `migrate_done`: Completion counter (`_Atomic uint64_t`).
- `values[2]`: Non-atomic payloads (the data being migrated).

### Threads

**Migrator 0 (Thread 1)**:
1. Write `values[0] = 0xAAAA` (non-atomic migration work).
2. Store `old_slots[0] = MIGRATED` (release).
3. Store `new_slots[0] = KEY` (release).
4. `fetch_add(migrate_done, 1, release)` — signals completion.

**Migrator 1 (Thread 2)**: Same pattern for slot 1 with `values[1] = 0xBBBB`.

**Swinger (Thread 3)**:
1. Load `migrate_done` with `acquire`.
2. If `>= NUM_SLOTS`: assert all values and new_slots are visible.

### Release Sequence Guarantee

The key insight: migrator_0's `fetch_add(release)` writes 1 to `migrate_done`.
Migrator_1's `fetch_add(release)` reads 1 (RMW) and writes 2. This forms a
**release sequence** from migrator_0 through migrator_1.

The swinger's `acquire` load reads 2 (from migrator_1). Through the release
sequence, it synchronizes with BOTH migrators' releases, making all prior
stores (including non-atomic `values[]`) visible.

## Assertions

If `migrate_done >= NUM_SLOTS`:
- `values[0] == 0xAAAA` and `values[1] == 0xBBBB` (non-atomic data visible).
- `new_slots[0] == KEY` and `new_slots[1] == KEY` (atomic data visible).

## How to Run

```bash
genmc -- migrate_done_ordering.c
```

**Expected**: PASS — 6 executions (various orderings of 2 migrators + swinger).
