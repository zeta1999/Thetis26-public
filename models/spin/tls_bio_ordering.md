# TLS BIO Ordering — SPIN Model

**File**: `tls_bio_ordering.pml`
**Category**: Networking (TLS BIO callback ordering)
**Tool**: SPIN (LTL model checking)
**Status**: PASS

## What This Model Proves

Verifies that `on_bio_send_complete` does not call `resume_operation` while a
BIO recv is still pending. This is a cross-check of the TLA+ `tls_stream_fsm.tla`
model, focusing specifically on the BIO callback ordering property — resuming
the TLS handshake/read prematurely while a recv is in-flight would cause
re-entrant access to mbedTLS state.

## Model Structure

### Process

**`tls_event_loop`**: Single event loop thread driving the TLS state machine
through handshake, read, write, and close phases.

During the handshake loop (up to 3 rounds):
- mbedTLS may request send-only, recv-only, or both send+recv.
- BIO completions are processed; on send completion, resume is skipped if recv
  is still pending.

After handshake (established state):
- `async_read` triggers BIO recv.
- `async_write` triggers BIO send.
- Each completes before the next operation.

## LTL Properties

### `no_premature_resume`
```
[] !(resume_called && bio_recv_pending)
```
`resume_operation` is never called while `bio_recv_pending` is true.

### `terminates`
```
<> (st == closed || st == error)
```
The stream always reaches a terminal state.

## How to Run

```bash
spin -a tls_bio_ordering.pml
cc -O2 -DMEMLIM=1024 -o pan pan.c
./pan -a
```

**Expected**: PASS — no errors, all states explored.

## Related Source

`include/thetis/net/tls_stream.hpp`
