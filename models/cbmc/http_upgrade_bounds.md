# HTTP Upgrade Response Bounds — CBMC Model

**File**: `http_upgrade_bounds.c`
**Category**: Safety (buffer overflow, trailing data)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: PASS (0 of 64 failed)

## What This Model Proves

Verifies that `has_complete_headers` and `headers_len` calculation in
`include/thetis/net/http_client.hpp` never access out-of-bounds memory,
and that trailing data after the `\r\n\r\n` delimiter is correctly
addressable (M3 fix — trailing data preservation).

## Test Cases

1. **has_complete_headers bounds**: Symbolic buffer length (0..64), arbitrary content
2. **headers_len within buffer**: `header_end + 4 ≤ total_len`
3. **Trailing data preserved**: `headers_len + trailing == total_len`, first trailing byte accessible
4. **Short buffers**: Lengths 0-3 return false, length 4 with `\r\n\r\n` returns true

## How to Run

```bash
cbmc --bounds-check --pointer-check --signed-overflow-check \
     --unwind 70 http_upgrade_bounds.c
```

**Expected**: PASS — 0 of 64 failed.
