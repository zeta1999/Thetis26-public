# Erase-During-Migration Race — GenMC Model

**File**: `migrate_erase_race.c`
**Bug**: BUG-13 (Race 2: erase misses migrated keys)
**Tool**: GenMC (C11 memory model exploration)
**Status**: FIX PASS (1 execution); BUGGY FAIL (assertion violation)

## What This Model Proves

Verifies the erase-during-migration fix: when `erase()` encounters a `kMigrated`
slot, it must detect the migration, synchronize via `migrate_done` (acquire),
and retry the erase on the new table. Without this fix, the key becomes a
"ghost entry" — present in the new table but logically erased.

## Model Structure

### Shared State

- `old_slot`: Old table slot (`_Atomic uint64_t`). Sentinels: EMPTY=0, ERASED=1, MIGRATED=2, KEY_PTR=0x1000.
- `new_slot`: New table slot.
- `migrate_done`: Completion counter.

### Threads

**Migrator (Thread M)** — runs first (sequenced by pthread_join):
1. CAS `old_slot`: `KEY_PTR -> MIGRATED` (release).
2. Store `new_slot = KEY_PTR` (release).
3. `fetch_add(migrate_done, 1, release)`.

**Eraser (Thread E)** — runs after migrator completes:
1. Load `old_slot` (acquire). Sees `MIGRATED` (migration already done).
2. **FIX path**: Loads `migrate_done` (acquire) — synchronizes with migrator's
   release, making `new_slot = KEY_PTR` visible. Then erases from new table
   via CAS `new_slot: KEY_PTR -> ERASED`.
3. **BUGGY path** (`-DBUGGY`): Ignores MIGRATED sentinel, returns immediately.
   Key survives in new table as a ghost entry.

### Why Sequential (pthread_join)?

GenMC cannot model spin-wait loops (infinite executions). The real scenario is:
migration finishes, then an eraser with a stale table reference encounters
MIGRATED slots. We model this by joining the migrator before starting the
eraser, which is semantically equivalent and GenMC-friendly.

## Assertion

After both threads complete: `new_slot != KEY_PTR` — the key must NOT be alive
in the new table. The erase must have found and removed it.

- **FIX**: Eraser detects MIGRATED, synchronizes, erases from new table. PASS.
- **BUGGY**: Eraser ignores MIGRATED, ghost entry remains. FAIL.

## How to Run

```bash
# FIX (should PASS)
genmc -- migrate_erase_race.c

# BUG (should FAIL with assertion violation)
genmc -- -DBUGGY migrate_erase_race.c
```
