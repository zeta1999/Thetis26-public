# WebSocket Frame Bounds — CBMC Model

**File**: `ws_frame_bounds.c`
**Category**: Security (buffer overflow)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: PASS

## What This Model Proves

Verifies that `ws_encode_frame`, `ws_parse_header`, and `ws_mask_payload`
from `include/thetis/net/ws_frame.hpp` never perform out-of-bounds memory
accesses, for all payload lengths up to 200 bytes.

## Model Structure

### C Translation

The WebSocket framing functions are translated from C++ to C for CBMC
consumption. The logic is identical to `ws_frame.hpp`.

### Test Cases

**Test 1 — Encode with symbolic length**: `payload_len` is nondeterministic
(0..200). CBMC verifies all buffer writes stay within `buf[256]` and that
the returned frame size matches `ws_frame_size()`.

**Test 2 — Encode + parse unmasked**: Small payload (0..125). Verifies
header parse returns 2 bytes, payload length matches, FIN=true, unmasked.

**Test 3 — Encode + parse masked**: Small payload with mask key. Verifies
header parse returns 6 bytes (2 + 4 mask), mask key preserved correctly.

**Test 4 — Buffer too small**: Payload > 0 into a 1-byte buffer. Must
return 0 without any write.

**Test 5 — Mask round-trip**: XOR mask is self-inverse. Apply twice,
verify original data restored.

**Test 6 — Incomplete parse**: 1-byte buffer returns 0 (need at least 2).

**Test 7 — Extended length**: Payload 126..200 uses 2-byte extended length
encoding. Verifies parse returns 4-byte header.

## Assertions

- `n == expected` — frame size matches prediction
- `n <= sizeof(buf)` — no write past buffer end
- `h == 2/4/6` — header size correct for payload class
- `hdr.payload_len == payload_len` — length round-trips
- `memcmp(data, original, len) == 0` — mask is self-inverse
- CBMC built-in: no array bounds violation, no pointer dereference error

## How to Run

```bash
cbmc --bounds-check --pointer-check --signed-overflow-check \
     --unwind 210 ws_frame_bounds.c
```

**Expected**: PASS — 0 of N failed. All properties verified.
