# Migration Completion Tracking — TLA+ Model

**File**: `hashmap_migrate_done.tla` / `hashmap_migrate_done.cfg`
**Bug**: BUG-13
**Tool**: TLA+ / TLC model checker
**Status**: PASS (14,818 states, 5,641 distinct, <1s)

## What This Model Proves

This model proves that tracking completed work (`migrate_done`) separately
from claimed work (`migrate_idx`) prevents premature table swings. The table
is only swung after ALL batches have been physically migrated, not just claimed.

## Background: BUG-13

The original `help_migrate()` checked `migrate_idx >= capacity` (all batches
claimed) to decide when to swing `current_table_`. But claiming a batch
(incrementing `migrate_idx`) happens BEFORE migrating the slots. A thread
can claim the last batch, another thread sees `migrate_idx >= capacity` and
swings the table, while the first thread is still migrating.

On ARM64 (weak memory ordering), the migration stores may not be visible to
other threads even after the `migrate_idx` increment, making the race window
much larger than on x86 (TSO).

**Fix**: Track `migrate_done` separately. Each batch increments `migrate_done`
with `memory_order_release` AFTER completing migration. The swinger loads
`migrate_done` with `memory_order_acquire` and only swings when
`migrate_done >= capacity`.

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `NumThreads` | 3 | Concurrent migration threads |
| `NumBatches` | 4 | Migration batches (capacity / batch_size) |
| `NumKeys` | 4 | Keys to track (1 per batch) |

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `migrate_idx` | Int | Next batch to claim (fetch_add counter) |
| `migrate_done` | Int | Completed batches (release counter) |
| `current_table` | String | "old"/"new" |
| `old_table`/`new_table` | Set | Keys in each table |
| `batch_owner[b]` | Int | Which thread claimed batch b |
| `batch_complete[b]` | Bool | Whether batch b is done |
| `thread_pc[t]` | String | Per-thread state machine |
| `thread_batch[t]` | Int | Current batch being processed |
| `swung` | Bool | Whether table has been swung |

### Thread State Machine

```
claim -> migrate -> inc_done -> claim (loop)
  | (all claimed)
wait_done -> done (if migrate_done >= NumBatches)
wait_done -> wait_done (spin if migrate_done < NumBatches)
```

### Actions

**`ClaimBatch(t)`**: Atomically increment `migrate_idx`, claim batch.
Models `migrate_idx.fetch_add(kBatchSize, relaxed)`.

**`AllClaimed(t)`**: `migrate_idx >= NumBatches` — no more work. Go to wait.

**`MigrateBatch(t)`**: Move keys from old to new table. Mark batch complete.

**`IncrementDone(t)`**: Increment `migrate_done` after work completes.
Models `migrate_done.fetch_add(batch_size, release)`.

**`WaitAndSwing(t)`**: Check `migrate_done >= NumBatches`. If true and not
yet swung, swing `current_table = "new"`. This is the FIX.

**`StillWaiting(t)`**: `migrate_done < NumBatches` — spin.

**`Done`**: Stuttering step when all threads are done.

### Commented-Out Buggy Version (lines 134-145)

`BuggySwing` checks `migrate_idx >= NumBatches` instead of `migrate_done`.
Uncommenting causes TLC to find a `NoGhostEntries` violation.

## Properties Verified

### `NoGhostEntries` (`swung => old_table subset of new_table`)
After swing, every key from the old table is in the new table.

### `SwingOnlyWhenComplete` (`swung => all batches complete`)
Table only swings after every batch has finished.

### `DoneNeverExceedsWork` (`migrate_done <= completed_batches`)
The completion counter never over-reports.

### `MigrationTerminates` (liveness: `<>swung`)
Migration eventually completes. Requires weak fairness.

## Assumptions & Limitations

- Batch-level abstraction (does not model individual slots).
- Does not model memory ordering (TLA+ is SC). See GenMC models for C11.
- Does not model concurrent insert/erase during migration.
- Single migration (old -> new), no cascading resizes.

## How to Run

```bash
docker run --rm --entrypoint tlc thetis-mc-tla -config hashmap_migrate_done.cfg hashmap_migrate_done.tla
```
