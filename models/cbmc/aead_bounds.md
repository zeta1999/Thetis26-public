# AEAD Buffer Bounds — CBMC Model

**File**: `aead_bounds.c`
**Category**: Security (buffer overflow)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: New (security formal methods phase)

## What This Model Proves

Verifies that the `aead_encrypt` and `aead_decrypt` wrappers in
`include/thetis/crypto/aead.hpp` never perform out-of-bounds memory
accesses, for all plaintext lengths up to 256 bytes.

## Model Structure

### Monocypher Stubs

`crypto_aead_lock` and `crypto_aead_unlock` are stubbed — they write to
output buffers (triggering CBMC's bounds checker) but don't implement real
crypto. This isolates the test to our wrapper's buffer arithmetic.

### Test Cases

**Test 1 — Encrypt with symbolic length**: `pt_len` is nondeterministic
(0..256). CBMC verifies that the `memcpy` for the nonce, the ciphertext
write, and the MAC write all stay within `out[256 + 40]`.

**Test 2 — Decrypt with symbolic length**: `in_len` is nondeterministic
(0..296). CBMC verifies:
- Inputs shorter than 40 bytes (kAeadOverhead) are rejected (returns -1)
- `ct_len = in_len - 40` doesn't underflow (guarded by the length check)
- Pointer arithmetic for `nonce`, `ct`, `mac` stays in bounds

**Test 3 — Round-trip**: Encrypt then decrypt with symbolic length (1..64).
Asserts decrypt succeeds (rc == 0).

## Assertions

- `out_len == pt_len + AEAD_OVERHEAD` — output length is correct
- `rc == -1` when `in_len < AEAD_OVERHEAD` — short inputs rejected
- `rt_rc == 0` — round-trip succeeds
- CBMC built-in: no array bounds violation, no pointer dereference error

## How to Run

```bash
cbmc --bounds-check --pointer-check --signed-overflow-check \
     --unwind 258 aead_bounds.c
```

**Expected**: PASS — 0 of 65 failed. All properties verified.
