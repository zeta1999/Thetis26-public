# TLS Handshake + Stream Lifecycle — SPIN Model

**File**: `tls_handshake.pml`
**Category**: Protocol correctness (liveness + safety)
**Tool**: SPIN (Promela model checker with LTL)
**Status**: PASS (all 3 properties verified)

## What This Model Proves

Verifies the `tls_stream` state machine from `include/thetis/net/tls_stream.hpp`:

1. **valid_states**: State is always one of {idle, handshaking, established, reading, writing, shutting_down, closed, error}
2. **shutdown_closes**: Once `async_shutdown()` is called, the stream eventually reaches `closed`
3. **stream_terminates**: Every execution eventually reaches `closed` or `error`

## Model Structure

Single `tls_stream` process modeling the full lifecycle:
- **Phase 1**: Handshake (up to 3 I/O rounds, nondeterministic success/error)
- **Phase 2**: Read/write operations (up to 3 ops, nondeterministic error)
- **Phase 3**: Shutdown via `close_notify` (always reaches closed)

Nondeterministic choices model:
- Handshake WANT_READ/WANT_WRITE retries vs completion vs error
- Read/write success vs I/O error
- User-initiated shutdown timing

## Properties

| Property | Type | Result | States |
|----------|------|--------|--------|
| valid_states | Safety (□) | PASS | 211 |
| shutdown_closes | Liveness (□◇) | PASS | 241 |
| stream_terminates | Liveness (◇) | PASS | 179 |

## How to Run

```bash
spin -a tls_handshake.pml
cc -O2 -DMEMLIM=1024 -o pan pan.c
./pan -a -N valid_states
./pan -a -f -N shutdown_closes
./pan -a -f -N stream_terminates
```
