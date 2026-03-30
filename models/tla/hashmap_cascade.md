# Cascading Resize Key Loss — TLA+ Model

**File**: `hashmap_cascade.tla` / `hashmap_cascade.cfg` / `hashmap_cascade_buggy.cfg`
**Bug**: BUG-5 (cascading resize key loss)
**Tool**: TLA+ / TLC model checker
**Status**: PASS (v6 fix); KeySafety FAIL (v5 buggy — 9-state counterexample)

## What This Model Proves

This model proves that v5's insert-during-migration causes key loss, and that
v6's self-migration fix prevents it. When a thread inserts into a slot that
migration has already processed as "empty," the entry is orphaned in the old
table. After table swap, the key is gone.

## Background: BUG-5

In v5:
1. Resizer starts migration, processes slot 0 (empty -> skip).
2. Inserter CASes slot 0 (empty -> ready) — succeeds.
3. Resizer finishes remaining slots, swaps table.
4. Key is in old table (slot 0) but NOT in new table -> lost.

**Fix (v6)**: After a successful insert CAS, the inserter atomically checks
`next_table`. If migration is active, it self-migrates: marks the old slot as
`migrated` and re-inserts into the new table.

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `NumSlots` | 4 | Table capacity |
| `UseSelfMigration` | TRUE/FALSE | v6 fix vs v5 bug |

### Variables

Two actors (inserter + resizer):

| Variable | Type | Meaning |
|----------|------|---------|
| `table[s]`/`new_table[s]` | String | Slot states ("empty"/"ready"/"migrated") |
| `phase` | String | "normal"/"migrating"/"swapped" |
| `migrate_idx` | Int | Migration progress (0..NumSlots) |
| `inserter_state` | String | "idle"/"probing"/"done" |
| `inserter_slot` | Int | Which slot the inserter chose |
| `inserted_key` | Bool | Whether a key was successfully inserted |
| `key_in_new` | Bool | Whether the key ended up in the new table |

### Key Actions

**`DoCASInsert_V5`**: Insert without self-migration check. If migration already
passed this slot, the entry is orphaned.

**`DoCASInsert_V6_NoMigration`**: Insert when no migration active. Normal path.

**`DoCASInsert_V6_WithSelfMigration`**: Insert during active migration.
Atomically marks old slot as `migrated` and inserts into new table. This is the
fix — the entry reaches the new table regardless of migration progress.

**`DoMigrateSlot`**: Resizer processes one slot. Ready -> migrated + copy to
new table. Empty -> skip.

**`DoSwapTable`**: Migration complete -> swap to new table.

**`Done`**: Stuttering step after swap (prevents false deadlock reports).

## Properties Verified

### `KeySafety`
After swap + insert done, if a key was inserted, it MUST be in the new table.
- **v6** (`UseSelfMigration=TRUE`): PASS — self-migration ensures key reaches
  new table.
- **v5** (`UseSelfMigration=FALSE`): FAIL — 9-state counterexample: resizer
  skips empty slot 0, inserter fills it, resizer finishes, key orphaned.

### `TypeInvariant`
All variables in valid domains.

## Configurations

- `hashmap_cascade.cfg`: `UseSelfMigration = TRUE` — PASS (270 states).
- `hashmap_cascade_buggy.cfg`: `UseSelfMigration = FALSE` — FAIL (9-state trace).

## Assumptions & Limitations

- Two actors only (inserter + resizer), not full concurrent hashmap.
- Does not model concurrent resizes (see `hashmap_double_resize.tla`).
- Does not model memory ordering.

## How to Run

```bash
# Fixed version (v6, should PASS)
docker run --rm --entrypoint tlc thetis-mc-tla hashmap_cascade.tla

# Buggy version (v5, should FAIL KeySafety)
docker run --rm --entrypoint tlc thetis-mc-tla -config hashmap_cascade_buggy.cfg hashmap_cascade.tla
```
