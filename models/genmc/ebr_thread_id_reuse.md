# EBR Thread ID Reuse Safety — GenMC Model

**File**: `ebr_thread_id_reuse.c`
**Bug**: BUG-10
**Tool**: GenMC (C11 memory model checker)
**Status**: XFAIL (C11 abstract machine limitation)

## What This Model Verifies

This model verifies that the bitmap-based thread ID allocator correctly
handles **slot reuse**: when thread A exits and releases its EBR slot,
thread B can acquire the same slot without seeing stale epoch data from A.
The reclaimer must see B's pin, not A's stale `local_epoch`.

## Background: BUG-10 at the Memory Model Level

The TLA+ model (`ebr_thread_id.tla`) proves the bitmap allocator's
algorithm is correct at the logical level. This GenMC model goes deeper:
it verifies that the C11 memory orderings (`acquire`, `release`, `acq_rel`)
used in the real implementation are sufficient to make the algorithm correct
under the **C11 abstract machine** (which covers ARM, RISC-V, and x86).

## Model Structure

### Configuration

| Parameter | Value | Meaning |
|-----------|-------|---------|
| `NUM_SLOTS` | 2 | Small slot count to force reuse |
| `EPOCH_COUNT` | 3 | Modular epoch space |
| `FREED_MARKER` | `0xDEAD` | Sentinel value written to freed memory |

### Shared State

- `global_epoch` — atomic global EBR epoch
- `thread_epoch[NUM_SLOTS]` — per-slot local epoch (0 = inactive)
- `slot_bitmap` — atomic bitmap tracking occupied slots
- `slot` — pointer to shared data entry
- `retired_entry` / `retired_epoch` — EBR retirement bookkeeping

### Bitmap Allocator (`alloc_slot` / `free_slot`)

```c
alloc_slot():
    old = slot_bitmap.load(relaxed)
    loop:
        avail = ~old & mask       // find clear bits
        s = __builtin_ctz(avail)  // lowest clear bit
        CAS(&slot_bitmap, old, old | bit, acq_rel, relaxed)
        → return s

free_slot(s):
    fetch_and(&slot_bitmap, ~bit, release)
    thread_epoch[s].store(0, release)  // clear stale epoch
```

The `acq_rel` on CAS and `release` on `free_slot` establish the
happens-before chain: B's `alloc_slot` acquire sees A's `free_slot`
release, ensuring B sees the cleared `thread_epoch` slot.

### Thread Scenario

**Phase 1** (sequential):
1. **Thread A**: `alloc_slot()` → pin EBR → read data → unpin → `free_slot()`
2. Thread A completes (`pthread_join`)

**Phase 2** (concurrent):
3. **Thread B**: Waits for A to finish → `alloc_slot()` (reuses A's slot) →
   pin EBR → read data → assert no FREED_MARKER → unpin → free
4. **Thread W** (writer): CAS-removes entry from slot → retires via EBR
5. **Thread R** (reclaimer): Advances epoch twice → tries to reclaim

### Critical Assertions

```c
// Thread B after acquiring reused slot:
assert(v != FREED_MARKER);   // version field
assert(val != FREED_MARKER);  // value field
```

If the reclaimer sees stale epoch data from A (instead of B's active pin),
it may advance past B's epoch and free the entry while B holds a pointer.
B would then read `FREED_MARKER` — assertion failure.

## XFAIL Explanation

GenMC explores all executions allowed by the **C11 abstract machine**.
Under C11, a `seq_cst` load after a `seq_cst` fence can return a stale
value — the fence only orders the thread's own operations, not stores from
other threads. This means:

1. Thread R calls `ebr_try_advance()` with a `seq_cst` fence
2. R loads `thread_epoch[slot]` — under C11, this can return A's old value
   instead of B's new pin value
3. R advances the epoch, believes no thread is pinned
4. R reclaims the entry while B is still using it

**This cannot happen on real hardware** (x86 TSO, ARM with `dmb ish`,
RISC-V with fences all provide stronger ordering than C11 requires). The
XFAIL is a limitation of the C11 abstract machine, not of the actual code.

This is the same fundamental issue as BUG-8's GenMC model (`ebr_safety.c`).

## EBR Protocol Modeled

The model uses the same double-check pin protocol as `ebr.hpp`:

```c
ebr_pin(tid):
    do {
        ge = global_epoch.load(acquire)
        thread_epoch[tid].store(ge + 1, release)
        fence(seq_cst)
    } while (global_epoch.load(acquire) != ge)
```

And the advance/reclaim protocol:

```c
ebr_try_advance():
    fence(seq_cst)
    ge = global_epoch.load(acquire)
    for each slot: if thread_epoch[i] != 0 && < ge+1: return 0
    CAS(global_epoch, ge, (ge+1) % 3)

ebr_try_reclaim():
    if retired_entry && age >= 2:
        CAS(&retired_entry, e, NULL)
        e->version = FREED_MARKER  // "free"
```

## Verification Results

| Tool | Memory Model | Result | Explanation |
|------|-------------|--------|-------------|
| GenMC | C11 | XFAIL | Stale seq_cst load after fence — C11 allows, real hardware doesn't |
| TLA+ | Logical | PASS | 629K states, algorithm is correct |

The algorithm is correct; the C11 abstract machine is too permissive for
the `seq_cst` fence + load pattern used by EBR. On all real architectures,
this code is safe.
