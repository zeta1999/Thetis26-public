# WebSocket Send/Pong/Close Serialization — TLA+ Model

**File**: `ws_send_serial.tla` / `ws_send_serial.cfg`
**Category**: Networking (WebSocket buffer management)
**Tool**: TLA+ / TLC model checker
**Status**: PASS

## What This Model Proves

Verifies that ws_client's send_buf_ and pong_buf_ are never used by two
operations simultaneously (C1 fix). Models three concurrent event sources:
user send, ping/pong, and close — all sharing the send buffer under
single-threaded event-loop dispatch.

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `MaxEvents` | 6 | Max number of events to process |

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `send_pending` | Boolean | Is send_buf_ in use? |
| `pong_pending` | Boolean | Is pong_buf_ in use? |
| `ws_state` | String | "connected", "closing", or "disconnected" |
| `send_buf_owner` | String | Who owns send_buf_: "none", "send", or "close" |
| `pong_buf_owner` | String | Who owns pong_buf_: "none" or "pong" |
| `events` | 0..MaxEvents | Event counter |

### Actions

**`UserSend`**: User sends a message — acquires send_buf_ (guarded by !send_pending).
**`SendComplete`**: Async write callback fires — releases send_buf_.
**`PingReceived`**: Ping arrives, send pong via separate pong_buf_ (guarded by !pong_pending).
**`PongComplete`**: Pong send callback fires — releases pong_buf_.
**`UserClose`**: User calls close — acquires send_buf_ (guarded by !send_pending).
**`CloseSent`**: Close frame sent callback fires — releases send_buf_, transitions to disconnected.

## Properties Verified

### `TypeOK`
All variables in valid domains.

### `SendBufConsistent`
`send_buf_owner == "none"` if and only if `send_pending == FALSE`.

### `PongBufConsistent`
`pong_buf_owner == "none"` if and only if `pong_pending == FALSE`.

### `SendEventuallyCompletes` (liveness)
Pending sends eventually complete.

### `PongEventuallyCompletes` (liveness)
Pending pongs eventually complete.

## How to Run

```bash
docker run --rm --entrypoint tlc thetis-mc-tla -config ws_send_serial.cfg ws_send_serial.tla
```

**Expected**: PASS — all safety invariants and liveness properties hold.

## Related Source

`include/thetis/net/ws_client.hpp`
