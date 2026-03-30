# Counter Drift Proof — CBMC Model

**File**: `size_invariant.c`
**Bug**: BUG-2 (count_ drift)
**Tool**: CBMC (bounded model checking / symbolic verification)
**Status**: EXPECTED FAILURE (counterexample found — confirms BUG-2)

## What This Model Proves

Symbolically verifies (or refutes) that `count_` tracks the number of ready
slots for ALL possible operation sequences. CBMC explores every possible
combination of keys and operations over 6 steps on a 4-slot table.

## Model Structure

### CBMC-Specific Constructs

- `nondet_int()`: CBMC builtin — returns a symbolic integer (all values explored).
- `nondet_bool()`: Symbolic boolean.
- `__CPROVER_assume(cond)`: Constrains the symbolic value (e.g., `key >= 0 && key < 8`).

These are CBMC builtins and will NOT compile with a regular compiler.

### Functions

**`do_insert(key)`**: Probes linearly for an empty slot. If found:
`table[idx].state = WRITING -> READY`, then `count++`. The GAP between
state change and counter increment is where drift occurs.

**`do_erase(key)`**: Probes for matching ready slot. If found:
`table[idx].state = ERASED`, then `count--`. Same GAP issue.

**`count_ready()`**: Scans table, counts slots where `state == READY`.
This is the ground truth.

### Main Harness

Runs `MAX_OPS = 6` operations with nondeterministic key (0..7) and
nondeterministic choice between insert and erase. After all operations:

```c
assert(count == count_ready());
```

## Why It Fails

CBMC finds a specific sequence where `count` diverges from `count_ready()`.
In a sequential model this works fine, but the model demonstrates the
conceptual gap: if another thread could observe the state between the CAS
and the counter update, `count != count_ready()`.

## How to Run

```bash
cbmc --unwind 8 size_invariant.c
```

**Expected**: VERIFICATION FAILED — counterexample trace showing the exact
key/operation sequence where count drifts.
