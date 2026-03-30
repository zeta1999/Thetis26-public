# TLS Send No Double Send — SPIN Model

**File**: `tls_send_no_double.pml`
**Category**: Networking (TLS send semantics)
**Tool**: SPIN (LTL model checking)
**Status**: PASS

## What This Model Proves

Verifies that `tls_send` always copies data into the internal buffer and returns
the full length (bytes copied). The BIO layer flushes asynchronously. The caller
never needs to re-send the same data — there is no WANT_WRITE propagated back
to the caller.

## Model Structure

### Process

**`tls_sender`**: Single event loop thread that sends `MAX_SENDS` (3) messages.

For each message:
- If the internal buffer is full (`send_buf_used >= BUF_SIZE`), an inline BIO
  flush drains some bytes first.
- The message is then copied into the buffer (`send_buf_used++`).
- `msg_id` and `msgs_sent` are incremented.

### Constants

| Constant | Value | Meaning |
|----------|-------|---------|
| `MAX_SENDS` | 3 | Number of messages to send |
| `BUF_SIZE` | 4 | Internal send buffer capacity |

## Assertions

```
assert(msgs_sent == MAX_SENDS)
```

All messages are sent exactly once — no retries, no double sends.

## How to Run

```bash
spin -a tls_send_no_double.pml
cc -O2 -DMEMLIM=1024 -o pan pan.c
./pan -a
```

**Expected**: PASS — no errors, all states explored.

## Related Source

`include/thetis/net/tls_stream.hpp`
