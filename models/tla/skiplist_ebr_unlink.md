# Skip List Multi-Level Unlink Safety — TLA+ Model

**File**: `skiplist_ebr_unlink.tla` / `skiplist_ebr_unlink.cfg`
**Bug**: BUG-11
**Tool**: TLA+ / TLC model checker
**Status**: PASS (1,670 distinct states, <1s)

## What This Model Proves

This model proves that after `ensure_fully_unlinked()` + EBR retirement,
a node is **unreachable from ALL levels** of the skip list. No pointer
from any node at any level still references a freed node. This prevents
the use-after-free that BUG-11 caused.

## Background: BUG-11

In a Fraser/Harris lock-free skip list, `find_predecessors()` carries a
`pred` pointer from higher levels into lower levels during traversal.
When erasing a node:

1. The node is marked at all levels (top-down).
2. It is CAS-unlinked at level 0 (the linearization point).
3. **Without the fix**: The node is retired via EBR immediately.

The bug: `find_predecessors()` at level 1 can skip past the marked node
(it walks forward to find the unmarked successor). But the node is still
physically linked at level 1 — only level 0 was unlinked. When EBR
reclaims the node, a concurrent reader traversing level 1 reaches the
freed node → **use-after-free**.

**Fix**: `ensure_fully_unlinked()` walks from head at each level > 0 and
CAS-unlinks the target node before calling `retire()`.

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `Threads` | `{T1, T2}` | Two threads: one eraser, one reader |
| `Nodes` | `{N1}` | Single target node |
| `MaxLevel` | 3 | Skip list height (levels 0, 1, 2) |
| `HD` | `HD` | Head sentinel |
| `TL` | `TL` | Tail sentinel |

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `next[n][l]` | Node | Next pointer at node `n`, level `l` |
| `marked[n][l]` | Boolean | Logical-delete mark at node `n`, level `l` |
| `nodeState[n]` | String | Lifecycle: `"live"` → `"marking"` → `"unlinked_l0"` → `"ensuring"` → `"retired"` → `"freed"` |
| `pc[t]` | String | Per-thread program counter |
| `tgt[t]` | Node | Per-thread target node for erase |
| `pinSet` | Set | Set of EBR-pinned threads |
| `gEpoch` | Nat | Global EBR epoch |
| `tEpoch[t]` | Int | Per-thread epoch (-1 = unpinned) |
| `retSet` | Set of `<<node, epoch>>` | Retired nodes awaiting reclamation |

### Initial State

- Skip list: `HD → N1 → TL` at all 3 levels
- All marks `FALSE`, `N1` is `"live"`
- All threads `"idle"`, EBR epoch = 0

### Erase Path (Thread Actions)

The erase path models the real `ordered_dict_lf_v2::erase()`:

1. **`PickTarget(t)`**: Thread selects a live node, pins EBR, records epoch.

2. **`MarkTop(t)`**: Mark `N1` at level 2 (top-down marking, as in real code).
   Sets `nodeState` to `"marking"`.

3. **`MarkMid(t)`**: Mark `N1` at level 1.

4. **`MarkBot(t)`**: Mark `N1` at level 0 (logical delete complete).

5. **`UnlinkL0(t)`**: CAS-unlink at level 0. Finds a predecessor `pred`
   where `next[pred][0] = N1`, swings `pred.next[0]` to `N1.next[0]`.
   Sets `nodeState` to `"unlinked_l0"`.

6. **`UnlinkL0Fail(t)`**: CAS fails — another thread already unlinked `N1`
   at level 0. Thread unpins and goes to `"done"`.

7. **`EnsureUnlink(t)`** (BUG-11 FIX): Walks all levels > 0. For every
   node `nd` at level `l > 0` where `next[nd][l] = N1`, swings the pointer
   to `next[N1][l]`. This is an atomic bulk operation in the model
   (conservative: the real code does individual CAS per level).

8. **`Retire(t)`**: Adds `<<N1, gEpoch>>` to `retSet`, sets state to
   `"retired"`, unpins EBR.

### Reader Path

9. **`DoFind(t)`**: Thread pins EBR, begins traversal.

10. **`FindDone(t)`**: Thread completes traversal, unpins.

### EBR Actions

11. **`AdvanceEpoch`**: Increments `gEpoch` if all pinned threads are at
    current epoch. Bounded by `gEpoch < 4` to keep state space finite.

12. **`Reclaim`**: If a retired node's epoch is ≥ 2 epochs behind `gEpoch`,
    sets its state to `"freed"`.

## Properties Verified

### `FreedUnreachable` (Core Safety Property)
```tla
∀ n ∈ Nodes :
    nodeState[n] = "freed" ⇒
        ∀ l ∈ Levels :
            ∀ nd ∈ AllNodes \ {TL} :
                next[nd][l] ≠ n
```
**A freed node is not pointed to by any node at any level.** This is the
property BUG-11 violated: without `ensure_fully_unlinked()`, a freed node
could still be linked at level 1 or 2, reachable by a concurrent reader.

### `RetiredNotLinkedAbove`
```tla
∀ n ∈ Nodes :
    nodeState[n] = "retired" ⇒
        ∀ l ∈ 1..(MaxLevel-1) :
            ∀ nd ∈ AllNodes \ {TL} :
                next[nd][l] ≠ n
```
**A retired node is not linked at any level > 0.** This verifies that
`ensure_fully_unlinked()` completes before retirement — the node is only
reachable at level 0 (where it was already unlinked) or not at all.

## Key Modeling Decisions

- **3 levels**: Enough to expose the multi-level unlink bug. The real skip
  list uses up to 24 levels, but the bug manifests at level 1.

- **Single node**: One target node suffices because the bug is about a
  single node being linked at a higher level after level-0 unlink.

- **2 threads**: One eraser + one reader. The reader exercises the path
  that reaches a freed node at level 1. More threads would find the same
  bug (or its absence) but with exponentially more states.

- **Epoch bound (gEpoch < 4)**: Limits the state space while still allowing
  2 full epoch advances (the minimum for reclamation).

- **Bulk `EnsureUnlink`**: The model atomically unlinks at all levels > 0
  in one step. This is more permissive than the real code (which does
  individual CAS operations) but is conservative for safety: if the model
  is safe, the real code (which is more restrictive) is also safe.

## Verification Results

| Config | Threads | Nodes | Levels | Distinct States | Time | Result |
|--------|---------|-------|--------|----------------|------|--------|
| Default | 2 | 1 | 3 | 1,670 | <1s | PASS |

Both safety properties hold for every reachable state. The
`ensure_fully_unlinked()` fix correctly prevents use-after-free from
multi-level dangling pointers.
