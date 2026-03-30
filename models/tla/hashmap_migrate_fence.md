# Migration Fence Visibility — TLA+ Model

**File**: `hashmap_migrate_fence.tla` / `hashmap_migrate_fence.cfg` / `hashmap_migrate_fence_buggy.cfg`
**Bug**: BUG-13 Race 3 (ARM64 IRIW)
**Tool**: TLA+ / TLC model checker
**Status**: PASS with `UseFence=TRUE`; `SwingOnlyWhenVisible` VIOLATED with `UseFence=FALSE`

## What This Model Proves

This model proves that a `seq_cst` fence (`DMB ISH` on ARM64) between the
`migrate_done` spin-wait and the `current_table_` CAS swing is necessary to
prevent stale slot reads in the new table.

Without the fence, a thread can observe the table swing but read empty
(stale) slots in the new table — the IRIW (Independent Reads of Independent
Writes) pattern.  With the fence, all migration slot stores are globally
visible before any thread can see the new table.

## Background: ARM64 IRIW

On ARM64's weak memory model, `release/acquire` pairs only synchronize the
specific atomic variable they operate on.  Migration stores entries into the
new table's slot array (locations Y₁, Y₂, ...) and then swings
`current_table_` (location X).  The `release` on `migrate_done` and
`acquire` on `current_table_` do NOT form a transitive barrier that makes
the slot stores visible to all cores.

The `seq_cst` fence acts as a cumulative barrier: it ensures all prior
stores from all threads are globally visible before any subsequent store.

## Model Structure

Extends `hashmap_migrate_done` with two new variables:

### Additional Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `slots_visible` | Bool | Whether new table slots are globally visible |
| `erased_keys` | Set | Keys erased after migration |

### Key Actions

**`FenceAndSwing(t)`** (fix path, `UseFence=TRUE`):
Sets `slots_visible = TRUE` before swinging.  Models the `seq_cst` fence.

**`BuggySwing(t)`** (bug path, `UseFence=FALSE`):
Swings without setting `slots_visible`.  Models the missing fence on ARM64.

**`EraseKey(t)`**: After swing, erases key 1.  Only meaningful when
`slots_visible = TRUE` (the erase can find the key in the probe chain).

### Constants

| Constant | FIX Config | BUGGY Config | Meaning |
|----------|-----------|-------------|---------|
| `NumThreads` | 3 | 3 | Migration threads |
| `NumBatches` | 4 | 4 | Migration batches |
| `NumKeys` | 4 | 4 | Keys to track |
| `UseFence` | TRUE | FALSE | Whether seq_cst fence is present |

## Properties Verified

### `NoGhostEntries` (`swung => old_table subset of new_table`)
After swing, all keys are in the new table.  Holds in both configs.

### `SwingOnlyWhenComplete` (`swung => all batches complete`)
Table only swings after all batches finish.  Holds in both configs.

### `SwingOnlyWhenVisible` (`swung => slots_visible`)
**KEY PROPERTY**.  The table swing only happens after slot stores are
globally visible.
- With `UseFence=TRUE`: HOLDS (fence sets `slots_visible` before swing).
- With `UseFence=FALSE`: VIOLATED (swing happens without visibility guarantee).

### `MigrationTerminates` (liveness: `<>swung`)
Migration eventually completes.  Requires weak fairness.

## Assumptions & Limitations

- `slots_visible` is a boolean abstraction of ARM64 cache coherence.
  The real hardware has per-cacheline visibility; the model simplifies
  to all-or-nothing.
- Does not model the actual probe chain — only that the fence makes
  slot stores visible.  The SPIN model `erase_migrate_race.pml` covers
  the probe-level interaction.
- Single migration (old -> new), no cascading resizes.

## How to Run

```bash
# FIX path (expect PASS)
tlc hashmap_migrate_fence.tla -config hashmap_migrate_fence.cfg

# BUGGY path (expect SwingOnlyWhenVisible VIOLATED)
tlc hashmap_migrate_fence.tla -config hashmap_migrate_fence_buggy.cfg
```
