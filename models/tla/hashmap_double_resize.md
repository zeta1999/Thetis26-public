# Concurrent Double Resize — TLA+ Model

**File**: `hashmap_double_resize.tla` / `hashmap_double_resize.cfg`
**Bug**: Related to BUG-5 (concurrent resize safety)
**Tool**: TLA+ / TLC model checker
**Status**: PASS (2,065 states, 758 distinct, depth 12)

## What This Model Proves

This model proves that when two threads call `force_resize()` concurrently,
only one allocates `next_table`. The loser detects the allocation and helps
migrate instead of creating a second table.

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `NumSlots` | 4 | Table capacity |

### Variables

Three actors (inserter + resizer1 + resizer2):

| Variable | Type | Meaning |
|----------|------|---------|
| `table[s]`/`new_table[s]` | String | Slot states |
| `phase` | String | "normal"/"migrating"/"swapped" |
| `next_table_set` | Bool | Whether next_table has been CAS-allocated |
| `r1_state`/`r2_state` | String | Resizer states ("idle"/"try_alloc"/"migrating"/"done") |
| `inserter_state` | String | Inserter progress |
| `alloc_count` | Int | Safety counter: number of allocations |

### Key Actions

**`R1TryAlloc_Wins`/`R2TryAlloc_Wins`**: CAS `next_table_set: FALSE -> TRUE`.
Only one can win — the first to reach this step.

**`R1TryAlloc_Loses`/`R2TryAlloc_Loses`**: CAS fails (`next_table_set = TRUE`).
Loser transitions directly to "migrating" to help.

**`DoMigrateSlot`**: Shared — any migrating resizer can process slots.

**`DoCASInsert_WithSelfMigration`**: Inserter detects active migration and
self-migrates (v6 fix).

## Properties Verified

### `SingleAllocation` (`alloc_count <= 1`)
At most one table allocation per resize. Two concurrent `force_resize()` calls
must NOT both succeed.

### `KeySafety`
After swap, if a key was inserted, it's in the new table.

### `TypeInvariant`
All variables in valid domains. `alloc_count` in 0..2.

## Assumptions & Limitations

- Two resizers + one inserter (3 actors total).
- Does not model cascading resizes (A -> B -> C).
- Does not model memory ordering.

## How to Run

```bash
docker run --rm --entrypoint tlc thetis-mc-tla hashmap_double_resize.tla
```
