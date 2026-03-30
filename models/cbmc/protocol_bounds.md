# Protocol Deserializer Bounds — CBMC Model

**File**: `protocol_bounds.c`
**Category**: Security (buffer overflow, array bounds)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: PASS (0 of 482 failed)

## What This Model Proves

Verifies that all deserializers in `examples/demo_udp/protocol.hpp` never
read past input buffers or write past output arrays, for all possible
input lengths (0..kMaxPayload).

## Test Cases

| # | Deserializer | Properties Verified |
|---|-------------|-------------------|
| 1 | `deserialize_header` | Short input rejected, no read past len |
| 2 | `deserialize_scalar` | Short input rejected |
| 3 | `deserialize_trigger` | Short input rejected |
| 4 | `deserialize_zone_define` | `num_vertices ∈ [3,16]`, no OOB write to `vx[]/vy[]` |
| 5 | `deserialize_geo_report` | `num_detections ≤ 16`, no OOB write to `dets[]` |
| 6 | `deserialize_geo_report` (plates) | `num_detections ≤ 16`, `num_plates ≤ 16`, no OOB |
| 7 | `deserialize_nack/ack` | Short input rejected |

## How to Run

```bash
cbmc --bounds-check --pointer-check --signed-overflow-check \
     --unwind 20 protocol_bounds.c
```

**Expected**: PASS — 0 of 482 failed.
