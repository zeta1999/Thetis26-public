# TLS Stream FSM — TLA+ Model

**File**: `tls_stream_fsm.tla` / `tls_stream_fsm.cfg`
**Category**: Networking (TLS state machine)
**Tool**: TLA+ / TLC model checker
**Status**: PASS

## What This Model Proves

Models the full tls_stream async state machine and verifies that callbacks fire
exactly once per operation, no operations occur in terminal states, and every
started operation eventually completes (guaranteed by the H4 timeout fix).

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `MaxOps` | 3 | Max number of operations to model |
| `TimeoutEnabled` | TRUE | Whether the H4 stall timeout is active |

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `state` | String | Current tls_stream state (idle, handshaking, established, reading, writing, shutting_down, closed, error) |
| `bio_send_pend` | Boolean | Is a TCP send in-flight? |
| `bio_recv_pend` | Boolean | Is a TCP recv in-flight? |
| `cb_fired` | 0..2 | Callbacks fired for current operation |
| `op_count` | 0..MaxOps | Operations completed so far |
| `op_started` | Boolean | Is an operation in progress? |
| `timer_armed` | Boolean | Is the stall timeout timer armed? |

### Actions

**`StartHandshake`**: User calls async_handshake from idle state.
**`StartRead/StartWrite/StartShutdown`**: User operations from established state.
**`BioSendStart/BioRecvStart`**: mbedTLS requests TCP I/O via BIO callbacks.
**`BioSendOk/BioRecvOk`**: TCP I/O completes successfully; resume only when safe.
**`BioSendFail/BioRecvFail/BioRecvEof`**: TCP I/O fails or EOF.
**`TimeoutFire`**: Stall timeout fires (H4 fix) — report ETIMEDOUT.
**`TlsProtocolError`**: mbedTLS protocol-level error.

## Properties Verified

### `TypeOK`
All variables in valid domains.

### `NoDuplicateCallback`
Callback fires at most once per operation (`cb_fired <= 1`).

### `NoOpInTerminal`
No operation is in progress while in a terminal state (closed/error).

### `OpEventuallyCompletes` (liveness)
Every started operation eventually completes (requires fairness + timeout).

## How to Run

```bash
docker run --rm --entrypoint tlc thetis-mc-tla -config tls_stream_fsm.cfg tls_stream_fsm.tla
```

**Expected**: PASS — all safety invariants and liveness properties hold.

## Related Source

`include/thetis/net/tls_stream.hpp`
