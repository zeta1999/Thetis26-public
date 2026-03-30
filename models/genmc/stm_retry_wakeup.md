# STM Retry Wakeup — GenMC Model

**File**: `stm_retry_wakeup.c`
**Category**: Concurrency (STM retry/notify)
**Tool**: GenMC (C11 memory model exploration)
**Status**: PASS

## What This Model Proves

Verifies that the `blocking_tx` + `notify` pattern in `stm.hpp` correctly
establishes visibility under the C11 weak memory model. When the consumer wakes
from `atomic_wait` (seeing `curTx` advance), the slot value written by the
producer is guaranteed to be visible — no stale reads.

## Model Structure

### Shared State

| Variable | Type | Meaning |
|----------|------|---------|
| `slot_val` | `_Atomic uint64_t` | Transactional slot value (0 = empty, 42 = data) |
| `slot_seq` | `_Atomic uint64_t` | Slot sequence number (1 = init, 2 = committed) |
| `curTx` | `_Atomic uint64_t` | Global transaction serialization point |
| `consumer_got` | `_Atomic uint64_t` | Result read by consumer |

### Threads

**Producer**:
1. `slot_val.store(42, release)` — write the data.
2. `slot_seq.store(COMMIT_SEQ, release)` — mark slot committed.
3. `CAS(curTx, INIT_SEQ -> COMMIT_SEQ, acq_rel)` — commit the transaction.

**Consumer**:
1. `curTx.load(acquire)` — snapshot current transaction counter.
2. `slot_seq.load(acquire)` + `slot_val.load(acquire)` — read slot.
3. If slot empty: model `retry()` by re-loading `curTx` with acquire.
4. If `curTx` advanced: re-read slot and assert data is visible.

### Memory Orderings

- **Producer release on slot** -> **CAS acq_rel on curTx**: chains slot write before commit.
- **Consumer acquire on curTx** -> **acquire on slot**: if consumer sees the committed curTx, the slot write is visible via the happens-before chain.

## Assertions

If the consumer sees `slot_seq >= COMMIT_SEQ`, then `slot_val` must equal
`DATA_VAL` (42). A violation would mean the release/acquire chain through
`curTx` failed to publish the slot write.

## How to Run

```bash
genmc -- stm_retry_wakeup.c
```

**Expected**: PASS — all executions explored, no assertion violations.

## Related Source

`include/thetis/stm.hpp` (blocking_tx / notify / retry)
