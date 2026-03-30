# Hash Buffer Bounds — CBMC Model

**File**: `hash_bounds.c`
**Category**: Security (buffer overflow)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: New (security formal methods phase)

## What This Model Proves

Verifies that Blake2b and SHA-3 hash wrappers in `include/thetis/crypto/hash.hpp`
never perform out-of-bounds memory accesses, for all valid hash lengths and
message lengths up to 128 bytes.

## Model Structure

### Stubs

Monocypher `crypto_blake2b`, `crypto_blake2b_keyed`, `crypto_verify16` and
PQClean `sha3_256`, `sha3_512` are stubbed to write to output buffers
(triggering bounds checks) without real crypto.

### Test Cases

**Test 1 — Blake2b symbolic hash length**: `hash_len` nondeterministic
(1..64). Output buffer is `uint8_t[64]`. CBMC verifies no write past
`hash_len` bytes.

**Test 2 — Blake2b keyed MAC**: Symbolic key length (0..32), symbolic
message length (0..128). Fixed 16-byte output.

**Test 3 — Packet MAC**: Fixed 16-byte output via `blake2b_mac(MAC_SIZE, ...)`.

**Test 4 — Verify MAC round-trip**: Compute then verify. Asserts match.

**Test 5/6 — SHA-3**: `sha3_256` into 32-byte buffer, `sha3_512` into
64-byte buffer. CBMC checks no overwrite.

**Test 7 — Zero-length message**: All hash functions with `msg_len = 0`.
Verifies no underflow or null-pointer issue.

## How to Run

```bash
cbmc --bounds-check --pointer-check --signed-overflow-check \
     --unwind 130 hash_bounds.c
```

**Expected**: PASS — 0 of 41 failed. All properties verified.
