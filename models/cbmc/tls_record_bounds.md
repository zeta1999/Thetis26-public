# TLS Record Buffer Bounds — CBMC Model

**File**: `tls_record_bounds.c`
**Category**: Safety (buffer overflow)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: PASS

## What This Model Proves

Verifies that the TLS record buffer management in `tls_stream.hpp` never
overflows or underflows the record buffers, and that the state machine
transitions are valid.

Uses a scaled-down 32-byte buffer (real implementation uses 16KB) to keep
the model tractable while preserving the same arithmetic properties.

## Model Structure

**Test 1 — Feed + drain round-trip**: Symbolic write length (1..24).
Feed data in, drain it out. Verifies byte counts match.

**Test 2 — Overfill protection**: Fill buffer completely, attempt to write
8 more bytes. Must return 0 (no overflow).

**Test 3 — Partial drain + re-fill**: Fill half, drain some, re-fill
remaining space. Verifies `data_end ≤ MODEL_BUF_SIZE`.

**Test 4 — State machine transitions**: Models the complete TLS lifecycle:
idle → handshaking → established → reading/writing → shutting_down → closed.
Also models error transitions. Verifies terminal state is always closed
or error.

**Test 5 — Compact on full drain**: After draining all data, cursors
must reset to 0. Verifies `data_start == 0`, `data_end == 0`.

## How to Run

```bash
cbmc --bounds-check --pointer-check --signed-overflow-check \
     --unwind 6 tls_record_bounds.c
```

**Expected**: PASS — 0 of 169 failed. All properties verified.
