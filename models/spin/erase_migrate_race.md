# Erase-During-Migration Race — SPIN Model

**File**: `erase_migrate_race.pml`
**Bug**: BUG-13 Races 2 & 3
**Tool**: SPIN (LTL model checking)
**Status**: PASS — `no_ghost` (308 states, 0 errors); `eraser_terminates` (277 states, with fairness)

## What This Model Proves

Verifies that the erase retry logic prevents ghost entries when erase races
with concurrent migration.  Three threads interact: a migrator that moves a
key from the old table to the new table, a swinger that swings the table
pointer after migration completes, and an eraser that attempts to erase the
key.

The model checks two properties:
1. **Safety (`no_ghost`)**: If the eraser reports success, the key is not
   present in whichever table is current.
2. **Liveness (`eraser_terminates`)**: The eraser eventually finishes
   (no infinite retry loop).

## Model Structure

### State Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `old_slot` | byte | Slot state in old table: EMPTY/VALID/ERASED/MIGRATED |
| `new_slot` | byte | Slot state in new table |
| `next_table` | bool | Whether migration has started (old->next_table set) |
| `migrate_done` | bool | Whether migration has completed |
| `table_swung` | bool | Whether current_table_ has been swung |
| `current` | byte | Current table: 0=old, 1=new |
| `erase_ok` | bool | Whether eraser succeeded |
| `eraser_done` | bool | Whether eraser has finished |

### Processes

**`migrator`**: Sets `next_table`, CAS old slot from VALID to MIGRATED,
inserts key into new table, marks migration done.  Models
`force_resize() + migrate_slot() + migrate_entry_to()`.

**`swinger`**: Waits for `migrate_done`, then CAS `current` from 0 to 1.
Models the `help_migrate()` spin-wait + table swing.

**`eraser`**: Retry loop (up to 8 retries):
1. Load `current` table
2. Check `next_table` — if migration in progress, wait and retry
3. Attempt `erase_from` on current table:
   - VALID + key match → CAS to ERASED (success)
   - MIGRATED → retry (models `erase_result::migrating`)
   - ERASED/EMPTY → not found
4. **BUG-13 FIX**: If not found, re-check `next_table` — if migration
   started during the scan, retry on the new table

### CAS Modeling

CAS operations are modeled as SPIN `atomic` blocks: load + conditional
store in a single indivisible step.

## LTL Properties

### `no_ghost` (safety)

```promela
ltl no_ghost {
    [] ((eraser_done && erase_ok) ->
        ((current == 0 -> old_slot != VALID) &&
         (current == 1 -> new_slot != VALID)))
}
```

If the eraser reports success, the key must not be VALID in the current
table.  Checked without fairness — holds for all interleavings.

### `eraser_terminates` (liveness)

```promela
ltl eraser_terminates { <> eraser_done }
```

The eraser eventually finishes.  Requires fairness (`./pan -a -f`) because
without fairness, the migrator could be starved and the eraser spins
forever waiting for migration to complete.

## Assumptions & Limitations

- Single key, single slot per table (no probe chain).  The probe chain
  interaction is abstracted: the model shows that the retry logic
  correctly routes the erase to the right table.
- Sequential consistency (SPIN's default).  ARM64 weak ordering effects
  are modeled by the TLA+ `hashmap_migrate_fence` model.
- No cascading resizes.

## How to Run

```bash
cd /tmp
spin -a /path/to/models/spin/erase_migrate_race.pml
gcc -O2 -DMEMLIM=1024 -o pan pan.c

# Safety: no ghost entries
./pan -a -N no_ghost

# Liveness: eraser eventually finishes (with fairness)
./pan -a -N eraser_terminates -f
```

**Expected**: Both PASS — 0 errors.
