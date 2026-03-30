# ML-DSA-65 Buffer Bounds — CBMC Model

**File**: `sign_bounds.c`
**Category**: Security (buffer overflow)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: New (security formal methods phase)

## What This Model Proves

Verifies that the ML-DSA-65 wrappers (`sign_keypair`, `sign`,
`sign_verify`) correctly size all buffers and do not read/write
beyond declared sizes, even with symbolic (variable) message lengths.

## Model Structure

C model of the C++ sign.hpp wrappers. PQClean stubs write/read every
byte of each buffer. Message length is symbolic (`__CPROVER_assume`
bounded to 1..64 bytes).

### Test Cases

**Test 1 — Keypair**: Generate pk (1952 bytes) and sk (4032 bytes).

**Test 2 — Sign**: Sign a symbolic-length message. Verifies signature
output (up to 3309 bytes) and siglen pointer stay in bounds.

**Test 3 — Verify**: Verify a signature against a symbolic-length
message. Verifies all reads stay in bounds.

## How to Run

```bash
cbmc --bounds-check --pointer-check --signed-overflow-check \
     --unwind 66 sign_bounds.c
```

**Expected**: PASS — 0 failed. All buffer accesses verified in-bounds.
