# WebSocket Reconnect State Machine — SPIN Model

**File**: `ws_reconnect.pml`
**Category**: Protocol correctness (liveness + safety)
**Tool**: SPIN (Promela model checker with LTL)
**Status**: PASS (all 4 properties)

## What This Model Proves

Verifies the auto-reconnect state machine in `ws_client.hpp`:

1. **valid_state**: State is always one of {disconnected, connecting, connected, closing}
2. **bounded_backoff**: Exponential backoff never exceeds maximum (4 = model for 30s)
3. **close_disables_reconnect**: Once user calls `close()`, reconnect is permanently disabled
4. **eventual_connect**: If reconnect is enabled, client eventually connects or exhausts retries

## Model Structure

Single `ws_client` process with nondeterministic:
- Network success/failure on each connection attempt
- Server-initiated disconnect vs user close vs stable connection
- Up to 5 retry attempts with exponential backoff (1→2→4, capped at 4)

The `close()` operation is modeled as `atomic` to match the single-threaded
event loop semantics (user_closed + reconnect_enabled set together).

## Properties

| Property | Type | Result | States |
|----------|------|--------|--------|
| valid_state | Safety (□) | PASS | 96 |
| bounded_backoff | Safety (□) | PASS | 96 |
| close_disables_reconnect | Safety (□) | PASS | 96 |
| eventual_connect | Liveness (□◇) | PASS | 170 |

## How to Run

```bash
spin -a ws_reconnect.pml
cc -O2 -DMEMLIM=1024 -o pan pan.c
./pan -a -N valid_state
./pan -a -N bounded_backoff
./pan -a -N close_disables_reconnect
./pan -a -f -N eventual_connect
```
