# Ring Buffer v4 Mode Transition — GenMC Model

**File**: `ring_buffer_v4_transition.c`
**Bug**: BUG-12
**Tool**: GenMC (C11 memory model checker)
**Status**: EXPECTED PASS

## What This Model Verifies

This model verifies that ring_buffer_v4's UNKNOWN→SPSC mode transition
is safe under the **C11 memory model**: items pushed via the MPMC path
during UNKNOWN mode are correctly readable via the SPSC path after mode
transition, with correct FIFO ordering and no data corruption.

## Relation to TLA+ Model

The TLA+ model (`ring_buffer_v4_spsc_mpmc.tla`) proves the algorithm is
correct at the logical level. This GenMC model verifies that the specific
`memory_order_relaxed`, `memory_order_acquire`, and `memory_order_release`
annotations in the C implementation create sufficient happens-before edges.

## Model Structure

### Configuration

| Parameter | Value | Meaning |
|-----------|-------|---------|
| `N` | 2 | Ring buffer capacity (power of 2) |
| `ITEMS` | 4 | Total items pushed (2 full wrap-arounds) |

### Slot State Encoding

```c
state = 3 * (cycle * N + idx) + phase
```

Three phases per slot per cycle:
- `PHASE_EMPTY (0)` — available for writing
- `PHASE_CLAIMED (1)` — MPMC push has claimed position, writing in progress
- `PHASE_FULL (2)` — data written, ready to read

The encoding packs cycle + index + phase into a single integer, matching
the production code's approach.

### Mode Detection

```c
detect_push_mode(tid):
    if mode == MPMC: return
    CAS push_owner from 0 → tid+1
    if mode == UNKNOWN && pop_owner != 0:
        CAS mode from UNKNOWN → SPSC
```

Both push and pop sides register ownership. When both sides have a single
owner and mode is still UNKNOWN, it transitions to SPSC.

All mode detection uses `memory_order_relaxed` — mode transitions are
advisory (wrong mode just means using the slower MPMC path, not correctness
issues).

### SPSC Push

```c
spsc_push(value):
    slot_data[idx].store(value, relaxed)
    slot_state[idx].store(FULL, relaxed)    // Key: mark FULL before tail
    tail.store(t + 1, release)              // Publish
```

The `release` on tail ensures that the `relaxed` stores to data and state
are visible to the consumer when it acquires tail.

### SPSC Pop (BUG-12 Fix)

```c
spsc_pop(out):
    cached_tail = tail.load(acquire)
    // Key BUG-12 fix: wait for FULL
    while (slot_state[idx].load(acquire) != FULL)
        ;
    *out = slot_data[idx].load(relaxed)
    head.store(h + 1, release)
```

The `acquire` on `slot_state` synchronizes with the MPMC push's `release`
on `slot_state`, creating a happens-before edge that makes `slot_data`
visible. Without this wait, SPSC pop could read stale data from an
in-flight MPMC push.

### MPMC Push (3-Phase Protocol)

```c
mpmc_push(value):
    pos = tail.fetch_add(1, relaxed)       // 1. Claim position (BEFORE data)
    CAS(slot_state, EMPTY, CLAIMED)        // 2. CAS to CLAIMED
    slot_data[idx].store(value, relaxed)   // 3. Write data
    slot_state[idx].store(FULL, release)   // 4. Mark FULL (publish)
```

The FAA increments tail **before** data is written — this is the root cause
of BUG-12. The CLAIMED→FULL transition with `release` ordering is what the
SPSC pop's `acquire` load synchronizes with.

### MPMC Pop

```c
mpmc_pop(out):
    pos = head.fetch_add(1, relaxed)
    while (slot_state[idx].load(acquire) != FULL) ;
    *out = slot_data[idx].load(relaxed)
    slot_state[idx].store(next_EMPTY, release)
```

### Thread Scenario

- **Producer**: Pushes items 1, 2, 3, 4. First 1-2 may use MPMC path
  (mode UNKNOWN), remaining use SPSC after mode transitions.
- **Consumer**: Pops all 4 items. May start with MPMC path, then switch
  to SPSC.

### Final Verification

```c
// After both threads join:
assert(pop_count == ITEMS);
for (i = 0; i < ITEMS; i++)
    assert(popped[i] == i + 1);  // FIFO order
```

## Key Memory Ordering Chains

The critical happens-before chain for cross-mode correctness:

```
MPMC Push:                          SPSC Pop:
  slot_data.store(relaxed)
  slot_state.store(FULL, release)
        ─────────────────────→
                                    slot_state.load(acquire) == FULL
                                    slot_data.load(relaxed)   ← visible
```

The `release`/`acquire` pair on `slot_state` ensures the `relaxed` data
store is visible to the `relaxed` data load.

## Verification Results

| Tool | Memory Model | Result | Notes |
|------|-------------|--------|-------|
| GenMC | C11 | EXPECTED PASS | No EBR involved — no seq_cst fence issue |

Unlike the EBR-based models, this model does not use `seq_cst` fences,
so it is not affected by the C11 abstract machine's stale-load limitation.
The `release`/`acquire` pairs on `slot_state` and `tail`/`head` are
standard and correctly modeled by GenMC.
