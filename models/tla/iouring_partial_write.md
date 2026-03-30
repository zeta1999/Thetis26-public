# io_uring Partial Write Handling — TLA+ Model

**File**: `iouring_partial_write.tla` / `iouring_partial_write.cfg`
**Category**: Networking (io_uring TCP writes)
**Tool**: TLA+ / TLC model checker
**Status**: PASS

## What This Model Proves

Verifies that the io_uring partial write retry logic (H5 fix) correctly
accumulates bytes across partial sends, resubmits SQEs with the right offset,
and reports the total bytes written in the completion callback.

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `TotalBytes` | 4 | Total bytes to write |
| `MaxPartial` | 2 | Max bytes per partial send |

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `bytes_written` | 0..TotalBytes | Accumulated bytes sent |
| `last_send_len` | 0..TotalBytes | Length of current in-flight send |
| `send_pending` | Boolean | Is a send SQE in-flight? |
| `completed` | Boolean | Has the write completed? |
| `reported_bytes` | -1..TotalBytes | Bytes reported in completion callback |
| `error` | Boolean | Error occurred? |

### Actions

**`PartialSend`**: Kernel returns partial result (0 < n < remaining). Resubmit with offset.
**`FullSend`**: Kernel returns full result (n == remaining). Write complete.
**`SendError`**: Kernel returns error. Report failure.

## Properties Verified

### `TypeOK`
All variables in valid domains.

### `NoBytesOverflow`
`bytes_written` never exceeds `TotalBytes`.

### `CorrectReport`
On success, `reported_bytes == TotalBytes`.

### `CorrectRemaining`
While send is pending, `last_send_len == TotalBytes - bytes_written`.

### `WriteCompletes` (liveness)
Write eventually completes (success or error).

## How to Run

```bash
docker run --rm --entrypoint tlc thetis-mc-tla -config iouring_partial_write.cfg iouring_partial_write.tla
```

**Expected**: PASS — all safety invariants and liveness properties hold.

## Related Source

`include/thetis/net/detail/iouring_backend.hpp` (submit_write / handle_singleshot_cqe)
