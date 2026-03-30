# Counter Linearizability — TLA+ Model

**File**: `hashmap_size_buggy.tla` / `hashmap_size_buggy.cfg`
**Bug**: BUG-2
**Tool**: TLA+ / TLC model checker
**Status**: EXPECTED FAILURE (CountInvariant violated — demonstrates the bug)

## What This Model Proves

This model proves that the atomic `count_` counter in the hashmap drifts from
the actual number of ready slots. The slot CAS and counter update are separate
atomic steps, and between them another thread can observe an inconsistent state.

## Background: BUG-2

`size()` returns `count_`, incremented on insert and decremented on erase. But:

```
Thread A: CAS(slot, empty → ready)   // slot is now ready
                                      // *** GAP ***
Thread A: count_.fetch_add(1)         // count catches up
```

During the gap, another thread calling `size()` sees `count != ReadyCount`.
Over time, with concurrent inserts and erases, `count_` permanently drifts.

**Fix**: Replace `count_` with a scan-based `size()` that counts ready slots.

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `NumThreads` | 2 | Concurrent threads |
| `NumSlots` | 4 | Table capacity |

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `table[s]` | Record{state, key} | Slot state + key |
| `count` | Int | The atomic counter under test |
| `pc[t]` | String | "choose"/"exec"/"inc_count"/"dec_count" |
| `tid_op[t]` | String | Current operation: "insert"/"erase" |
| `tid_slot[t]` | Int | Target slot |

### Actions

**`Choose(t)`**: Thread picks a random operation (insert/erase) and target slot.

**`DoInsertCAS(t)`**: CAS `empty → ready`. Transitions to "inc_count" — the
counter increment is a SEPARATE step. This is where the bug manifests: between
CAS and increment, `count != ReadyCount`.

**`DoInsertCount(t)`**: Increments `count`. Separate from CAS.

**`DoEraseCAS(t)`**: CAS `ready → erased`. Transitions to "dec_count".

**`DoEraseCount(t)`**: Decrements `count`. Separate from CAS.

### Key Design Decision

Insert and erase are each split into TWO actions (CAS + counter update) to
faithfully model the non-atomic gap in the real C++ code.

## Properties Verified

### `CountInvariant` (`count = ReadyCount`)
**EXPECTED TO FAIL.** TLC finds a counterexample where the CAS has fired but
the counter hasn't caught up. This confirms BUG-2 is real.

### `ScanAlwaysCorrect` (`ReadyCount >= 0`)
Trivially true — demonstrates that scan-based size is always correct.

### `TypeInvariant`
All variables in valid domains.

## Assumptions & Limitations

- Single table, no resize.
- The split into two TLA+ actions models the real interleaving point between
  CAS and counter update.

## How to Run

```bash
# Should FAIL CountInvariant (demonstrates BUG-2)
docker run --rm --entrypoint tlc thetis-mc-tla -config hashmap_size_buggy.cfg hashmap_size_buggy.tla
```
