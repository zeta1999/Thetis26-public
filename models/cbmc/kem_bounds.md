# ML-KEM-768 Buffer Bounds — CBMC Model

**File**: `kem_bounds.c`
**Category**: Security (buffer overflow)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: New (security formal methods phase)

## What This Model Proves

Verifies that the ML-KEM-768 wrappers (`kem_keypair`, `kem_encapsulate`,
`kem_decapsulate`) correctly size all buffers and do not read/write
beyond declared sizes.

## Model Structure

C model of the C++ kem.hpp wrappers. PQClean stubs write/read every byte
of each buffer to trigger CBMC's bounds checker.

### Test Cases

**Test 1 — Keypair**: Generate pk (1184 bytes) and sk (2400 bytes).
CBMC verifies all writes stay within bounds.

**Test 2 — Encapsulate**: Read pk, write ct (1088 bytes) and ss (32 bytes).
CBMC verifies no OOB access.

**Test 3 — Decapsulate**: Read ct and sk, write ss. Full round-trip
buffer verification.

## How to Run

```bash
cbmc --bounds-check --pointer-check --signed-overflow-check \
     --unwind 2 kem_bounds.c
```

**Expected**: PASS — 0 failed. All buffer accesses verified in-bounds.
