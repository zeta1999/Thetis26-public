# TCP Partial Write Bounds — CBMC Model

**File**: `tcp_partial_write.c`
**Category**: Safety (buffer overflow, offset tracking)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: PASS

## What This Model Proves

Verifies that the TCP partial write tracking logic in the epoll and io_uring
backends never overflows buffers, never underflows offsets, and always
converges (all bytes eventually written).

This models the `bytes_written` offset field in `pending_op` from
`include/thetis/net/detail/epoll_backend.hpp` and `iouring_backend.hpp`.

## Model Structure

**Test 1 — Partial write loop**: Symbolic total length (1..8), kernel
returns nondeterministic chunk sizes (1..remaining). Verifies:
- `bytes_written + written_now <= total_len` (no overshoot)
- Loop terminates with `bytes_written == total_len`
- Bounded iterations (≤ MAX_TOTAL)

**Test 2 — EAGAIN after partial write**: First write is partial, then
EAGAIN causes re-arm. Resume writes remaining bytes. Verifies offset
arithmetic is correct.

**Test 3 — Completion callback offset**: Models the memcpy in the
completion callback that copies data from `src + offset`. Verifies
`offset + chunk ≤ total_len` and no buffer overrun.

**Test 4 — Zero-length write**: Trivially succeeds without entering loop.

## How to Run

```bash
cbmc --bounds-check --pointer-check --signed-overflow-check \
     --unwind 10 tcp_partial_write.c
```

**Expected**: PASS — 0 of 37 failed. All properties verified.
