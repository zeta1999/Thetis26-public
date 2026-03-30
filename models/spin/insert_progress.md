# Insert Livelock Freedom — SPIN Model

**File**: `insert_progress.pml`
**Bug**: BUG-1 (insert probe livelock)
**Tool**: SPIN (LTL model checking)
**Status**: PASS (no livelock with the fix)

## What This Model Proves

Verifies that two threads inserting keys hashing to the same slot both
eventually complete. SPIN exhaustively explores all interleavings and checks
the LTL liveness property under fairness.

## Model Structure

### Processes

**inserter0**: Inserts key=1 (hashes to slot 1).
**inserter1**: Inserts key=5 (hashes to slot 1 — same bucket, forces collision).

Both probe linearly through a 4-slot table:
- If slot empty: `atomic { CAS check + claim }`.
- CAS success: mark slot READY with key, set done.
- CAS failure: advance to next slot (`idx = (idx + 1) % NUM_SLOTS`), increment steps.
- If slot has same key: done (duplicate).
- Steps exhausted: done with "full" result.

### SPIN's `atomic` Blocks

CAS is modeled as an `atomic` block: check-and-set in one step. This is
standard SPIN practice for modeling hardware CAS.

## LTL Property

```
ltl progress { <> (t_done[0] == 1 && t_done[1] == 1) }
```

Both threads eventually finish. With the fix (advance on CAS failure), this
always holds. With the bug (retry same slot), SPIN would find a livelock
counterexample.

## How to Run

```bash
spin -a insert_progress.pml
cc -O2 -DMEMLIM=1024 -o pan pan.c
./pan -a
```

**Expected**: PASS — no errors, all states explored.
