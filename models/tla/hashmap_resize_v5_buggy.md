# Erase/Resize Deadlock — TLA+ Model

**File**: `hashmap_resize_v5_buggy.tla` / `hashmap_resize_v5_buggy.cfg`
**Bug**: BUG-3
**Tool**: TLA+ / TLC model checker
**Status**: EXPECTED FAILURE (AlwaysProgress violated — deadlock detected)

## What This Model Proves

This model proves that the v5 hashmap can enter a deadlock state where:
1. `insert_into()` fails (probe exhausted — too many erased slots)
2. `maybe_resize()` rejects resize (load factor under threshold)
3. `erase_from()` encounters a `migrated` slot and calls `help_migrate()`
4. `help_migrate()` sees `next_table == null` and spins forever

## Background: BUG-3

In v5, erased slots count toward probe exhaustion but NOT toward the resize
threshold. When the table is ~70% full with fragmented erased slots:
- Insert probes hit erased slots, exhaust the probe limit, and fail.
- The load factor (counting only `ready` slots) is under threshold, so
  `maybe_resize()` says "no resize needed."
- If a prior migration left `migrated` markers, `erase_from()` calls
  `help_migrate()`, which checks `next_table`. With no active migration,
  `next_table == null`, and `help_migrate()` spins forever.

**Fix**: Count erased slots toward the resize threshold, or clear migrated
markers after migration completes.

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `NumSlots` | 4 | Table capacity |
| `MaxProbe` | 4 | Probe limit |
| `MaxLoadPct` | 70 | Resize threshold (%) |

### Variables

Single-threaded sequential model (the bug is a protocol deadlock, not a
concurrency race):

| Variable | Type | Meaning |
|----------|------|---------|
| `table[s]` | String | "empty"/"ready"/"erased"/"migrated" |
| `count` | Int | Number of ready slots |
| `next_table` | String | "none"/"allocated" |
| `migrate_idx` | Int | Migration progress (0..NumSlots) |
| `pc` | String | Program counter |

### Actions

**`DoInsert`**: Insert into empty slot if load < threshold.
**`InsertFails`**: No empty slot or load too high -> try resize.
**`DoErase`**: CAS ready -> erased, decrement count.
**`EraseHitsMigrated`**: Erase encounters migrated slot -> help_migrate.
**`TryResize`**: If load exceeds threshold, allocate next_table + start migration.
**`DoMigrate`**: Mark ready/erased slots as migrated.
**`FinishMigrate`**: Clear next_table but leave migrated markers (THE BUG).
**`HelpMigrate`**: If next_table allocated, help. If null, SPIN FOREVER.

## Properties Verified

### `AlwaysProgress` (`[](pc /= "choose" => <>(pc = "choose"))`)
Eventually returns to choose state. **FAILS** because `help_migrate` with
`next_table == "none"` is an infinite spin.

### `NoDeadlock` (`ENABLED(Next)`)
Always possible to take a step.

### `TypeInvariant`
All variables in valid domains.

## Assumptions & Limitations

- Single-threaded model — the deadlock is a protocol bug, not a race.
- Fixed-size table (no actual new table allocated).
- Models only the deadlock scenario, not the full resize protocol.

## How to Run

```bash
# Should FAIL AlwaysProgress (demonstrates BUG-3 deadlock)
docker run --rm --entrypoint tlc thetis-mc-tla -config hashmap_resize_v5_buggy.cfg hashmap_resize_v5_buggy.tla
```
