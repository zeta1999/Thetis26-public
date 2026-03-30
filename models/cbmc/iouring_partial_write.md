# io_uring Partial Write — CBMC Model

**File**: `iouring_partial_write.c`
**Category**: Networking (TCP partial write handling)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: PASS

## What This Model Proves

Cross-check of the TLA+ `iouring_partial_write.tla` model. Verifies that the
partial write retry loop correctly accumulates bytes, never overflows the buffer,
reports correct totals on completion, and makes monotonic progress.

## Model Structure

### Kernel Stub

`do_send(ptr, remaining)` returns a nondeterministic value: -1 (error with
EAGAIN or EIO), 0 (no progress), or 1..remaining (partial/full write). This
models all possible kernel behaviors.

### Test Cases

**Test 2 — Symbolic buf_len**: `buf_len` is nondeterministic (1..6). CBMC
explores all partial write sequences through the `flush_write` loop.

**Test 3 — Monotonic progress**: Verifies `bytes_written` never decreases across
rounds of the write loop.

## Assertions

- `bytes_written <= buf_len` — no overwrite past buffer end
- `completed => bytes_written == buf_len` — completion means all bytes sent
- `error => !completed && error_code > 0` — error and completion are mutually exclusive
- `completed || error || bytes_written < buf_len` — three-way outcome
- `bytes_written >= prev_written` — monotonic progress
- CBMC built-in: no array bounds violation, no pointer dereference error

## How to Run

```bash
cbmc iouring_partial_write.c --unwind 10 --bounds-check --pointer-check
```

**Expected**: PASS — all assertions verified.

## Related Source

`include/thetis/net/detail/iouring_backend.hpp` (submit_write / handle_singleshot_cqe)
