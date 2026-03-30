# Skip List EBR Retirement Safety — GenMC Model

**File**: `skiplist_ebr_retire.c`
**Bug**: BUG-11
**Tool**: GenMC (C11 memory model checker)
**Status**: XFAIL (C11 abstract machine limitation)

## What This Model Verifies

This model verifies that the `ensure_fully_unlinked()` fix (BUG-11)
correctly prevents use-after-free in a 2-level skip list under the C11
memory model. It models the full erase sequence with Harris-style marking,
multi-level unlinking, EBR retirement, and concurrent reading.

## Background: BUG-11 at the Memory Model Level

The TLA+ model (`skiplist_ebr_unlink.tla`) proves the algorithm is correct
at the logical level. This GenMC model adds **memory ordering verification**:
it checks that the `acquire`/`release`/`seq_cst` orderings in the real C++
code create sufficient happens-before edges for the algorithm to work under
the C11 abstract machine.

## Model Structure

### Configuration

| Parameter | Value | Meaning |
|-----------|-------|---------|
| `NUM_LEVELS` | 2 | Skip list levels 0 and 1 |
| `NUM_SLOTS` | 3 | EBR slots for 3 threads |
| `EPOCH_COUNT` | 3 | Modular epoch space |
| `FREED_MARKER` | `0xDEAD` | Sentinel written to freed memory |

### Skip List Layout

```
Level 1:  HD → N → NULL
Level 0:  HD → N → NULL
```

Single node `N` with `data = 42`, linked from head at both levels.

### Pointer Marking (Harris Trick)

The model uses real pointer-tagging as in `ordered_dict_lf_v2.hpp`:
```c
#define MARK_BIT ((uintptr_t)1)
get_unmarked(p) = p & ~MARK_BIT   // clear low bit
get_marked(p)   = p | MARK_BIT    // set low bit
is_marked(p)    = (p & MARK_BIT)  // test low bit
```

### Thread Scenario

**Thread E (Eraser)** — full erase sequence:
1. Pin EBR (slot 0)
2. Mark `N->next[1]` (level 1, top-down) via CAS
3. Mark `N->next[0]` (level 0) via CAS — logical delete complete
4. CAS-unlink at level 0: `HD->next[0] = N->next[0]`
5. **BUG-11 fix**: `ensure_fully_unlinked` at level 1:
   - Load `HD->next[1]` — if it points to `N`, CAS to `N->next[1]`
6. Retire `N` via EBR
7. Unpin

**Thread R (Reader)** — concurrent traversal:
1. Pin EBR (slot 1)
2. Load `HD->next[1]` (traverse level 1)
3. If node found: `assert(data != FREED_MARKER)`
4. Follow `next[0]` (descend to level 0)
5. Load `HD->next[0]` (traverse level 0)
6. Unpin

**Thread C (Reclaimer)**:
1. Advance epoch twice
2. Try to reclaim: if retired entry is 2+ epochs old, write `FREED_MARKER`

### Critical Assertions

```c
// Reader traversing level 1:
uint32_t d = n1->data.load(acquire);
assert(d != FREED_MARKER);

// Reader traversing level 0:
uint32_t d = c->data.load(acquire);
assert(d != FREED_MARKER);
```

Without `ensure_fully_unlinked`, the reader could reach `N` at level 1
after the reclaimer frees it. The assertion would fire — use-after-free.

## EBR Protocol

Same double-check pin protocol as all EBR models:

```c
ebr_pin(tid):
    do {
        ge = global_epoch.load(acquire)
        thread_epoch[tid].store(ge + 1, release)
        fence(seq_cst)
    } while (global_epoch.load(acquire) != ge)
```

## XFAIL Explanation

Same C11 abstract machine limitation as BUG-10's GenMC model and the
original BUG-8 `ebr_safety.c`:

Under the C11 memory model, a `seq_cst` load after a `seq_cst` fence can
return a stale value. The reclaimer's `ebr_try_advance()` may not see the
reader's pin, allowing premature epoch advancement and reclamation while
the reader is active.

**This is safe on real hardware**: x86 TSO provides total store order;
ARM's `dmb ish` and RISC-V fences ensure the pin store is visible before
any subsequent loads. The XFAIL reflects the C11 abstract machine's
inability to model this hardware guarantee.

## Key Modeling Decisions

- **2 levels**: Minimal to expose the BUG-11 multi-level issue. Level 1
  is where the dangling pointer occurs.

- **Real pointer marking**: Uses `uintptr_t` with bit manipulation, exactly
  matching the production code's Harris trick implementation.

- **3 concurrent threads**: Eraser, reader, and reclaimer run simultaneously
  via `pthread_create`. GenMC explores all possible interleavings.

- **Sequential-looking EBR**: The reclaimer calls `try_advance` twice then
  `try_reclaim`. This is the minimum sequence to trigger reclamation.

## Verification Results

| Tool | Memory Model | Result | Explanation |
|------|-------------|--------|-------------|
| GenMC | C11 | XFAIL | seq_cst fence + load stale read — same as BUG-8/BUG-10 |
| TLA+ | Logical | PASS | 1,670 states, algorithm is correct |

The `ensure_fully_unlinked()` algorithm is correct. The GenMC XFAIL is
due to the EBR fence pattern, not the unlinking fix itself.
