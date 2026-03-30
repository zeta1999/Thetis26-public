# GenMC Model: STM Commit Ordering

## What it verifies

Memory ordering correctness of the OneFile-WF commit protocol under the
C11 weak memory model. Specifically:

1. **WriteSet → Apply ordering**: The acq_rel CAS on curTx establishes a
   happens-before edge that makes non-atomic WriteSet contents visible to
   the applier thread.

2. **Apply → Read ordering**: The release store on tmtype (during apply)
   synchronizes-with the acquire load in pload(), ensuring committed values
   are visible to subsequent readers.

## Memory ordering chain

```
Writer:                              Reader:
  ws_val = NEW_VAL  (plain)            snap = load(curTx, acquire)
          ↓ sb                                    ↓ sb
  CAS(curTx, acq_rel)                 seq = load(tm_seq, acquire)
          ↓ sb                                    ↓ sb
  store(tm_val, release) ──→hb→──     val = load(tm_val, acquire)
  store(tm_seq, release) ──→hb→──     assert(seq >= 2 → val == 42)
```

## Property

If a reader sees `tm_seq >= COMMIT_SEQ`, it **must** see `tm_val == NEW_VAL`.
GenMC explores all C11-legal executions to verify no reordering can violate
this invariant.

## Run

```bash
genmc -- stm_commit_ordering.c
```
