# Secure Buffer Bounds — CBMC Model

**File**: `secure_buffer_bounds.c`
**Category**: Security (buffer overflow)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: New (security formal methods phase)

## What This Model Proves

Verifies that `secure_buffer<N>::write()` in `include/thetis/crypto/secure_memory.hpp`
correctly rejects writes that would overflow the buffer, and that `equals()`
and `wipe()` operate within bounds.

## Model Structure

C model of the C++ `secure_buffer<64>` template. Models `write()`, `equals()`,
and `wipe()` with Monocypher stubs for `crypto_wipe()` and `crypto_verify64()`.

### Test Cases

**Test 1 — Write within bounds**: Symbolic `offset` and `len`, both ≤ 64.
CBMC checks the `memcpy` stays within `data[64]`.

**Test 2 — Write overflow rejected**: `offset + len > BUFFER_SIZE`.
The `if (offset + len <= N)` guard must prevent the `memcpy`. CBMC's
`--bounds-check` verifies no OOB write occurs.

**Test 3 — Equals with wrong length**: Symbolic `len != 64` must return
false (0) without reading the comparison buffer.

**Test 4 — Equals with matching data**: `memcpy` match data, assert
`equals()` returns true (1).

**Test 5 — Wipe zeroes all bytes**: Set first and last byte to 0xFF,
call `wipe()`, assert all 64 bytes are 0.

## How to Run

```bash
cbmc --bounds-check --pointer-check --signed-overflow-check \
     --unwind 66 secure_buffer_bounds.c
```

**Expected**: PASS — 0 of 62 failed. All properties verified.
