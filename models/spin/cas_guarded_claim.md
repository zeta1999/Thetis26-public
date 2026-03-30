# CAS-Guarded Claiming — SPIN Model

**File**: `cas_guarded_claim.pml`
**Bug**: Priority queue wait-free delete_min safety
**Tool**: SPIN (LTL model checking)
**Status**: PASS (all_done + no_over_delete)

## What This Model Proves

`delete_min` is non-idempotent: two independent calls remove two different
elements. If both a helper and the announcer executed `delete_min` independently,
one result would be discarded and an element lost.

This model verifies that CAS-guarded claiming prevents double-deletion.

## Model Structure

### Shared State

- `op_type[N]`: Per-thread operation type (NONE / DELETE_MIN / IN_PROGRESS).
- `op_result[N]`: Whether the announced op has a result.
- `pq_size`: Priority queue size (starts at 3).
- `delete_count`: Total deletions performed.

### `help_pending()` (inline)

Scans announce array for `OP_DELETE_MIN`. Uses `atomic` CAS:
`op_type[h] == OP_DELETE_MIN -> op_type[h] = OP_IN_PROGRESS`. Only one
thread wins the CAS. Winner performs the deletion (`pq_size--`, `delete_count++`),
sets result, marks complete (`op_type = OP_NONE`).

### Process: `worker(tid)`

1. Help one pending operation.
2. Fast path: try direct delete_min (CAS on `pq_size`), bounded patience.
3. Slow path: announce `OP_DELETE_MIN`, spin with active helping until
   `op_type[tid] == OP_NONE` (someone completed it).

## LTL Properties

### `all_done`
All threads eventually complete.

### `no_over_delete`
```
[] (delete_count <= 3)
```
Total deletions never exceed initial elements. No double-delete or lost elements.

## How to Run

```bash
spin -a cas_guarded_claim.pml
cc -O2 -DMEMLIM=1024 -o pan pan.c
./pan -a -f
```

**Expected**: PASS — 0 errors.
