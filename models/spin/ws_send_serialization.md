# WebSocket Send Serialization — SPIN Model

**File**: `ws_send_serialization.pml`
**Category**: Networking (WebSocket buffer management)
**Tool**: SPIN (LTL model checking)
**Status**: PASS

## What This Model Proves

Cross-check of the TLA+ `ws_send_serial.tla` model. Verifies that `send_buf_`
is never used by two sends simultaneously, pong uses a separate buffer, and the
close frame is only sent when no send is in-flight.

## Model Structure

### Process

**`event_loop`**: Single-threaded event loop processing up to `MAX_OPS` (3)
rounds. Each round nondeterministically chooses:

1. **Send**: Start + complete a send (guarded by `send_state == 0 && !close_sent`).
2. **Pong**: Process received ping — uses separate `pong_buf` (independent counter).
3. **Close**: Send close frame (guarded by `send_state == 0`), transitions to disconnected.

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `send_state` | 0/1 | 0=idle, 1=in_flight |
| `close_sent` | Boolean | Has close frame been sent? |
| `connected` | Boolean | Is the connection alive? |
| `sends_completed` | byte | Counter of completed sends |
| `pongs_completed` | byte | Counter of completed pongs |

## Key Properties

- `send_state` transitions 0->1->0 atomically within the event loop — no
  concurrent access to `send_buf_`.
- Close is only initiated when `send_state == 0` — no buffer conflict.
- Pong uses a separate buffer, so it is always independent.

SPIN verifies these by exhaustive state exploration (no assertion failures,
no deadlocks).

## How to Run

```bash
spin -a ws_send_serialization.pml
cc -O2 -DMEMLIM=1024 -o pan pan.c
./pan -a
```

**Expected**: PASS — no errors, all states explored.

## Related Source

`include/thetis/net/ws_client.hpp`
