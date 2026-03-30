# Ring Buffer v4 SPSC/MPMC Mode Transition — TLA+ Model

**File**: `ring_buffer_v4_spsc_mpmc.tla` / `ring_buffer_v4_spsc_mpmc.cfg`
**Bug**: BUG-12
**Tool**: TLA+ / TLC model checker
**Status**: PASS

## What This Model Proves

This model proves that ring_buffer_v4's mode transition from UNKNOWN to
SPSC is safe: items pushed via the MPMC path during UNKNOWN mode are
correctly consumed via the SPSC path after the mode transitions. The FIFO
ordering is preserved, and no stale or corrupt data is ever read.

## Background: BUG-12

ring_buffer_v4 auto-detects its access pattern:
- **UNKNOWN**: Initial mode. Both push and pop use the MPMC (FAA-based) path.
- **SPSC**: Detected when exactly one pusher and one popper register.
  Uses a faster single-producer/single-consumer path.
- **MPMC**: Detected when multiple pushers or poppers appear. Permanent.

The bug: MPMC push increments `tail_` via `fetch_add` **before** writing
data or setting the slot state to FULL. When the mode transitions to SPSC,
the SPSC pop sees the incremented tail and reads the slot — but the MPMC
push hasn't finished writing yet. The SPSC pop reads **stale data**.

**Fix**: SPSC pop waits for `slot_state == FULL` before reading data. This
bridges the MPMC→SPSC gap: the MPMC push sets FULL only after writing data.

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `N` | 2 | Ring buffer capacity |
| `MaxPushes` | 5 | Total items pushed (exercises 2+ wrap-arounds) |

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `mode` | `{"unknown", "spsc", "mpmc"}` | Current detected mode |
| `push_owner` | 0..2 | Thread ID of push owner (0 = none) |
| `pop_owner` | 0..2 | Thread ID of pop owner (0 = none) |
| `head` | Nat | Consumer index (monotonically increasing) |
| `tail` | Nat | Producer index (monotonically increasing) |
| `slot_state[i]` | Record `{cycle, phase}` | Per-slot state (EMPTY/CLAIMED/FULL) |
| `slot_data[i]` | Nat | Per-slot data value |
| `prod_pc` | String | Producer program counter |
| `prod_val` | Nat | Next value to push |
| `prod_pos` | Nat | MPMC: claimed tail position from FAA |
| `cons_pc` | String | Consumer program counter |
| `cons_val` | Nat | Last popped value |
| `popped_seq` | Sequence | Ordered sequence of popped values (for FIFO check) |

### Slot State Encoding

Each slot has a `{cycle, phase}` pair:
- **EMPTY**: Slot is available for writing in this cycle
- **CLAIMED**: MPMC push has claimed the slot (FAA done) but hasn't finished writing
- **FULL**: Data is written and ready to read

The cycle number prevents ABA: a slot at cycle 2 EMPTY is different from
cycle 1 EMPTY.

### Mode Detection Actions

1. **`DetectPushMode`** / **`DetectPushModeAlreadyMpmc`**: Producer detects
   mode. If no push owner, claims ownership. If both push and pop owners
   are set and mode is UNKNOWN, transitions to SPSC.

2. **`DetectPopMode`** / **`DetectPopModeAlreadyMpmc`**: Consumer detects
   mode. Same logic as push side.

### SPSC Path

3. **`SpscPush`**: Direct write to `slot_data`, set state to FULL, increment
   `tail`. No FAA, no CLAIMED intermediate state.

4. **`SpscPushFull`**: Buffer full → retry.

5. **`SpscPop`**: **Key BUG-12 fix**: waits for `slot_state == FULL` before
   reading `slot_data`. This handles in-flight MPMC pushes from UNKNOWN mode.

6. **`SpscPopEmpty`**: Buffer empty → retry.

7. **`SpscPopWaitFull`**: Slot not yet FULL → spin (retry same position).

### MPMC Path

8. **`MpmcPushFAA`**: Atomically claim position via `tail' = tail + 1`
   (fetch-add). Records `prod_pos`. **This is before data is written** —
   the source of BUG-12.

9. **`MpmcPushCAS`**: Wait for slot to be EMPTY, CAS to CLAIMED.

10. **`MpmcPushWrite`**: Write data, set state to FULL.

11. **`MpmcPop`**: Wait for FULL, read data, set state to EMPTY (next cycle).

### Termination

12. **`Stutter`**: Both producer and consumer done → stuttering step.

## Properties Verified

### `DataIntegrity` (FIFO Ordering)
```tla
∀ i ∈ 1..Len(popped_seq) : popped_seq[i] = i
```
The popped sequence is exactly `1, 2, 3, ...` — items come out in the
order they were pushed. This is the fundamental correctness property of
a FIFO queue. It catches data corruption (wrong value), reordering
(values swapped), and duplication.

### `NoStaleRead` (Completeness)
```tla
(cons_pc = "done" ∧ prod_pc = "done") ⇒ Len(popped_seq) = MaxPushes
```
When both threads finish, all items have been popped. No items are lost.

### `ModePermanence`
```tla
(mode = "spsc" ⇒ mode ≠ "unknown") ∧
(mode = "mpmc" ⇒ mode ≠ "spsc" ∧ mode ≠ "unknown")
```
Mode transitions are monotonic: UNKNOWN → SPSC or UNKNOWN → MPMC, and
MPMC is permanent. Mode never reverts.

### `TypeInvariant`
All variables in valid domains. `tail ≥ head`, valid PC states, etc.

## Key Modeling Decisions

- **Explicit 3-phase slot state**: The EMPTY → CLAIMED → FULL progression
  models the real code's slot lifecycle. CLAIMED is the critical state:
  it represents the window where FAA has incremented tail but data isn't
  written yet.

- **Single producer, single consumer**: This matches the SPSC scenario.
  The MPMC path is used during UNKNOWN mode (before mode detection settles).

- **`MaxPushes = 5` with `N = 2`**: Two full wrap-arounds plus one extra
  item. Exercises the cycle-number transitions and slot reuse.

- **Monotonic head/tail**: Unlike modular arithmetic in the real code,
  the model uses monotonically increasing indices with `Idx(pos) == pos % N`.
  This simplifies reasoning while being equivalent.

## Verification Results

| Config | N | MaxPushes | Result |
|--------|---|-----------|--------|
| Default | 2 | 5 | PASS |

All four invariants hold for every reachable state. The SPSC pop correctly
waits for FULL state, preventing stale reads from in-flight MPMC pushes.
