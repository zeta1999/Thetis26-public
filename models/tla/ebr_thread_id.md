# EBR Bitmap Thread ID Allocator — TLA+ Model

**File**: `ebr_thread_id.tla` / `ebr_thread_id.cfg`
**Bug**: BUG-10
**Tool**: TLA+ / TLC model checker
**Status**: PASS (629,211 states, <1s)

## What This Model Proves

This model proves that the CAS-based bitmap allocator in `ebr.hpp` correctly
assigns **exclusive** EBR thread IDs. No two live threads can ever hold the
same slot, and the bitmap perfectly tracks which slots are in use.

## Background: BUG-10

The original EBR implementation used `counter++ % kMaxThreads` to assign
thread IDs. After 64+ thread creations/destructions, the counter wraps and
silently assigns the **same slot** to two live threads. Both threads share
the same `local_epoch` entry, corrupting EBR's quiescent-state tracking.
The reclaimer sees a pinned epoch from thread A but reads thread B's stale
data, leading to premature reclamation and use-after-free.

**Fix**: Replace `counter++ % kMaxThreads` with a CAS-based bitmap allocator.
Each bit in an `atomic<uint64_t>` represents one slot. Acquisition atomically
sets a bit via CAS; release clears it via `fetch_and(~bit)`.

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `NumSlots` | 3 | Number of EBR slots (bitmap width) |
| `NumThreads` | 5 | Number of threads competing (> NumSlots forces reuse) |

The configuration intentionally sets `NumThreads > NumSlots` to exercise
the thread ID reuse path — threads must wait for others to release before
acquiring.

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `bitmap` | Set of slot indices | Models `atomic<uint64_t> used` — set bits = occupied slots |
| `state[t]` | Thread lifecycle | `"idle"` → `"trying"` → `"cas_pending"` → `"active"` → `"done"` |
| `slot[t]` | Slot index or -1 | The slot assigned to thread `t` |
| `snap[t]` | Set of slot indices | Thread's local snapshot of bitmap at load time |

### Actions (State Transitions)

1. **`DoStart(t)`**: Thread `t` transitions from `idle` to `trying`.
   Models the call to `thread_id()` which triggers `acquire()`.

2. **`DoRead(t)`**: Thread loads the bitmap, finds the lowest clear bit
   (models `__builtin_ctzll(~old)`), and records a snapshot. The `Min(S)`
   operator selects the lowest available slot, matching the real
   `__builtin_ctzll` behavior. Precondition: at least one slot is free.

3. **`DoCAS_Win(t)`**: CAS succeeds — bitmap hasn't changed since snapshot.
   Thread atomically sets its bit in the bitmap and becomes `active`.
   Models `used.compare_exchange_weak(old, old | bit, acq_rel, relaxed)`.

4. **`DoCAS_Fail(t)`**: CAS fails — another thread modified the bitmap
   between the load and the CAS. Thread goes back to `trying` with slot
   reset to -1. Models the retry loop in `acquire()`.

5. **`DoRelease(t)`**: Active thread releases its slot. Clears the bit
   from the bitmap and transitions to `done`. Models the destructor
   `~thread_id_handle()` which calls `release(slot)`.

6. **`Done`**: Stuttering step when all threads are `done`. Prevents
   spurious deadlock reports from TLC.

## Properties Verified

### `TypeInvariant`
All variables stay in valid domains. `bitmap ⊆ Slots`, states are valid
strings, slots are valid indices or -1, snapshots are valid subsets.

### `SlotExclusive` (Core Safety Property)
```tla
∀ t1, t2 ∈ Threads :
    (t1 ≠ t2 ∧ state[t1] = "active" ∧ state[t2] = "active")
    ⇒ slot[t1] ≠ slot[t2]
```
**No two active threads hold the same slot.** This is the exact property
that BUG-10's `counter++ % kMaxThreads` violated. The bitmap CAS makes
this impossible: the CAS that sets bit `i` only succeeds if bit `i` is
currently clear, guaranteeing exclusive ownership.

### `ActiveInBitmap`
```tla
∀ t ∈ Threads : state[t] = "active" ⇒ slot[t] ∈ bitmap
```
Every active thread's slot is reflected in the bitmap. The bitmap is a
complete record of who holds what.

### `BitmapComplete`
```tla
∀ s ∈ bitmap : ∃ t ∈ Threads : state[t] = "active" ∧ slot[t] = s
```
Every set bit in the bitmap has exactly one active owner. No phantom bits
from released-but-not-cleared slots. Combined with `ActiveInBitmap`, this
establishes a bijection between active threads and set bits.

## Key Modeling Decisions

- **Bitmap as a set**: The TLA+ model represents the bitmap as a set of
  integers rather than a bitvector. This is mathematically equivalent and
  makes the spec cleaner. Set union = bitwise OR, set difference = AND NOT.

- **`Min(S)` for `__builtin_ctzll`**: The real code finds the lowest clear
  bit using `__builtin_ctzll(~old)`. The model uses `Min(Slots \ bitmap)`,
  which selects the smallest element of the free set — identical semantics.

- **CAS snapshot**: The `snap` variable records the bitmap at load time.
  `DoCAS_Win` checks `snap[t] = bitmap` (unchanged), `DoCAS_Fail` checks
  `snap[t] ≠ bitmap` (changed). This faithfully models CAS semantics.

- **No thread recycling**: Each thread goes from `idle` → `done` exactly
  once. This is sufficient because the model exercises reuse via
  `NumThreads > NumSlots` — thread 4 can't acquire until thread 1 releases.

## Verification Results

| Config | Threads | Slots | States | Distinct | Time | Result |
|--------|---------|-------|--------|----------|------|--------|
| Default | 5 | 3 | 629,211 | — | <1s | PASS |

All four invariants hold for every reachable state. The bitmap allocator
is correct.
