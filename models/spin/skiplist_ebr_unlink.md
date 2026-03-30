# Skip List EBR Unlink — SPIN Model

**File**: `skiplist_ebr_unlink.pml`
**Bug**: BUG-11 (skip list use-after-free)
**Tool**: SPIN (LTL model checking)
**Status**: PASS

## What This Model Proves

Verifies that `ensure_fully_unlinked()` combined with EBR epoch pinning prevents
use-after-free in the skip list. A finder that pins the current epoch before
traversal is guaranteed that the deleter cannot free the node until the finder
unpins.

## Model Structure

### Processes

**`deleter`**: Marks the node as logically deleted, unlinks all levels
(`ensure_fully_unlinked`), retires via EBR, advances the global epoch, waits
until no thread is pinned to the old epoch, then frees the node.

**`finder`**: Runs 3 traversal rounds. Each round pins the current epoch,
traverses level 1 and level 0, asserts the node has not been freed if it is
still linked, then unpins.

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `node_level0/1` | LINKED/UNLINKED | Link state at each skip list level |
| `global_epoch` | byte | Global EBR epoch counter |
| `finder_pinned_epoch` | byte | Epoch pinned by finder (255 = not pinned) |
| `node_retired` | Boolean | Has the node been retired to EBR? |
| `node_retire_epoch` | byte | Epoch at which node was retired |
| `node_freed` | Boolean | Has the node been freed? |

### EBR Protocol

The deleter follows the 2-epoch-advance rule: a retired node can only be freed
when no thread is pinned to an epoch <= the retire epoch. The deleter advances
the global epoch and blocks until the finder unpins.

## Assertions

```
assert(!node_freed)
```

Checked whenever the finder accesses a linked node while pinned. If this fails,
EBR did not protect the traversal — a use-after-free.

## How to Run

```bash
spin -a skiplist_ebr_unlink.pml
cc -O2 -DMEMLIM=1024 -o pan pan.c
./pan -a
```

**Expected**: PASS — no errors, all states explored.

## Related Source

`include/thetis/ordered_dict_lf.hpp` (ensure_fully_unlinked / EBR)
