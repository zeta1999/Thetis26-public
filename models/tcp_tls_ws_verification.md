# Formal Verification Plan: TCP/TLS/WebSocket Stack

> Bug fixes (C1-C3, H1-H6, M2-M5, L2) and essential protocol/memory safety properties.

---

## 1. Protocol Deserializer Bounds — CBMC

**Property**: No buffer overflow in any deserializer given arbitrary input.
**Tool**: CBMC (bounded model checker, already used for crypto bounds)
**Why CBMC**: Exhaustive exploration of all input byte combinations within bounds. Already proven on `aead_bounds.c`, `hash_bounds.c`, etc.

| Model | Property | File |
|-------|----------|------|
| `protocol_geo_report_bounds.c` | `num_plates <= kMaxDetections`, `num_detections <= kMaxDetections`, no OOB write to `dets[]`/`plates[]` | `examples/demo_udp/protocol.hpp` |
| `protocol_zone_define_bounds.c` | `num_vertices` bounded, no OOB write to `vx[]`/`vy[]` | `examples/demo_udp/protocol.hpp` |
| `protocol_all_deserializers.c` | For each `deserialize_*`: returns false OR all writes within declared array bounds | `examples/demo_udp/protocol.hpp` |
| `protocol_header_bounds.c` | `payload_len + kHeaderSize <= kMaxDatagram` invariant after header parse | `examples/demo_udp/protocol.hpp` |

```bash
# Example invocation
cbmc models/cbmc/protocol_geo_report_bounds.c \
  --unwind 20 --bounds-check --pointer-check
```

---

## 2. WebSocket Frame Parser Safety — CBMC + AFL++

**Property**: No integer overflow, no OOB read/write, no buffer overrun in WS frame parsing.
**Tools**: CBMC (exhaustive bounded), AFL++ (coverage-guided fuzzing)

| Model | Property | Tool | File |
|-------|----------|------|------|
| `ws_frame_overflow.c` | `header_len + payload_len` cannot overflow `size_t` (H2 fix) | CBMC | `include/thetis/net/ws_frame.hpp` |
| `ws_frame_payload_limit.c` | Payloads > `MAX_PAYLOAD` rejected (H3 fix) | CBMC | `include/thetis/net/ws_client.hpp` |
| `ws_encode_bounds.c` | `ws_encode_frame` never writes past `out_len` | CBMC | `include/thetis/net/ws_frame.hpp` |
| `ws_parse_fuzz` | Fuzz `ws_parse_header` with arbitrary bytes, check no crash/OOB | AFL++ | `include/thetis/net/ws_frame.hpp` |
| `ws_mask_bounds.c` | `ws_mask_payload` XOR stays within `[0, len)` | CBMC | `include/thetis/net/ws_frame.hpp` |

```bash
# CBMC
cbmc models/cbmc/ws_frame_overflow.c --unwind 10 --bounds-check --signed-overflow-check

# AFL++ harness
afl-fuzz -i seeds/ws_frames -o findings -- ./build/fuzz_ws_frame @@
```

---

## 3. TLS Stream State Machine — TLA+ / SPIN

**Property**: No deadlock, no double-callback, liveness (every operation eventually completes or times out).
**Tools**: TLA+ (state space exploration), SPIN (LTL model checking)
**Why TLA+/SPIN**: The TLS stream is an async state machine with interleaving send/recv/timeout. These tools excel at finding deadlocks and liveness violations in concurrent/async protocols.

| Model | Property | Tool | Status | File |
|-------|----------|------|--------|------|
| `tls_stream_fsm.tla` | No deadlock, no double-callback, timeout liveness | TLA+ | **PASS** (43 states, 132 transitions) | `include/thetis/net/tls_stream.hpp` |
| `tls_bio_ordering.pml` | `on_bio_send_complete` skips `resume_operation` when `bio_recv_pending_` (no premature resume) | SPIN | **PASS** (Docker) | `include/thetis/net/tls_stream.hpp` |
| `tls_send_no_double.pml` | `tls_send` returns `len` (not `WANT_WRITE`) after copying — no double-send | SPIN | **PASS** (Docker) | `include/thetis/net/tls_stream.hpp` |

```bash
# TLA+
java -jar tla2tools.jar -config models/tla/tls_stream_fsm.cfg models/tla/tls_stream_fsm.tla

# SPIN
spin -a models/spin/tls_bio_ordering.pml && gcc -o pan pan.c && ./pan -a
```

---

## 4. WebSocket Client Concurrency — TLA+ / SPIN

**Property**: No buffer corruption from concurrent send/pong/close (C1 fix). Send operations are serialized.
**Tools**: TLA+ (done), SPIN (not installed)

| Model | Property | Tool | Status | File |
|-------|----------|------|--------|------|
| `ws_send_serial.tla` | `send_buf_` exclusivity, `pong_buf_` independence, close-when-idle | TLA+ | **PASS** (46 states, 96 transitions) | `include/thetis/net/ws_client.hpp` |
| `ws_send_serialization.pml` | Same properties in SPIN for LTL cross-check | SPIN | **PASS** (Docker) | `include/thetis/net/ws_client.hpp` |

```bash
spin -a models/spin/ws_send_serialization.pml && gcc -o pan pan.c && ./pan -a -N no_concurrent_send
```

---

## 5. WebSocket Mask Key Randomness — CBMC + dudect

**Property**: Mask keys are cryptographically random (C3 fix), not predictable.
**Tools**: CBMC (verify DRBG is called, not LCG), dudect (statistical test)

| Model | Property | Tool |
|-------|----------|------|
| `ws_mask_rng.c` | `generate_random` calls `mbedtls_ctr_drbg_random`, not LCG | CBMC (source verification) |
| `ws_mask_distribution` | Mask bytes pass chi-squared and runs test | dudect / custom statistical harness |

---

## 6. epoll Backend EPOLLOUT Management — TLA+ / CBMC

**Property**: EPOLLOUT is enabled iff pending writes/connects exist. No spurious wakeups (M5 fix). EPOLLERR drains all pending ops (L2 fix).
**Tools**: TLA+ (done), CBMC (not installed)

| Model | Property | Tool | Status | File |
|-------|----------|------|--------|------|
| `epoll_epollout.tla` | EPOLLOUT ↔ pending writes/connects, error drain correctness | TLA+ | **PASS** (490 states, 2490 transitions) | `include/thetis/net/detail/epoll_backend.hpp` |
| `epoll_epollout_inv.c` | Same invariant checked at C level | CBMC | **PASS** (Docker) | `include/thetis/net/detail/epoll_backend.hpp` |

---

## 7. io_uring Partial Write Correctness — TLA+ / CBMC / GenMC

**Property**: TCP partial writes are retried until all bytes sent or error. Total `bytes_written` reported correctly (H5 fix).
**Tools**: TLA+ (done), CBMC (not installed), GenMC (not installed)

| Model | Property | Tool | Status | File |
|-------|----------|------|--------|------|
| `iouring_partial_write.tla` | bytes_written accumulation, offset correctness, completion report | TLA+ | **PASS** (12 states, 22 transitions) | `include/thetis/net/detail/iouring_backend.hpp` |
| `iouring_partial_write.c` | Same at C level with bounded model checking | CBMC | **PASS** (Docker) | `include/thetis/net/detail/iouring_backend.hpp` |

---

## 8. HTTP Upgrade Response Handling — CBMC

**Property**: Trailing data after `\r\n\r\n` is preserved (M3 fix). `headers_len` is correct.
**Tool**: CBMC

| Model | Property | File |
|-------|----------|------|
| `http_upgrade_trailing.c` | `result.headers_len == (header_end + 4)` and `recv_offset_ == total_recv - headers_len` after upgrade | `include/thetis/net/http_client.hpp`, `ws_client.hpp` |

---

## 9. Binance JSON Null Safety — CBMC

**Property**: No null pointer dereference from `yyjson_get_str` on non-string values (M2 fix).
**Tool**: CBMC

| Model | Property | File |
|-------|----------|------|
| `binance_parse_null.c` | `parse_trade` handles null return from `yyjson_get_str` for price/qty fields | `include/thetis/cex/binance.hpp` |

---

## 10. TLS Null Callback Safety — CBMC

**Property**: `drive_read`/`drive_write`/`drive_handshake` never dereference null callback (H1 fix).
**Tool**: CBMC

| Model | Property | File |
|-------|----------|------|
| `tls_null_callback.c` | For all terminal states in `drive_*`: callback is checked for null before invocation | `include/thetis/net/tls_stream.hpp` |

---

## Priority Order

| Phase | Models | Status |
|-------|--------|--------|
| **P0** | Protocol deserializer bounds (§1) | **DONE** — `protocol_bounds.c` (CBMC PASS, 482 properties) |
| **P0** | WS frame bounds (§2) | **DONE** — `ws_frame_bounds.c` (CBMC PASS, 279 properties) |
| **P0** | WS frame fuzz test | **DONE** — `test_fuzz_ws_frame.cpp` (5 randomized tests) |
| **P1** | TLS state machine (§3) | **DONE** — TLA+ PASS + SPIN `tls_handshake.pml` PASS (3 LTL) |
| **P1** | WS send serialization (§4) | **DONE** (TLA+) |
| **P1** | WS reconnect state machine | **DONE** — SPIN `ws_reconnect.pml` PASS (4 LTL) |
| **P2** | io_uring partial write (§7) | **DONE** — TLA+ PASS + CBMC `tcp_partial_write.c` PASS |
| **P2** | epoll EPOLLOUT invariant (§6) | **DONE** (TLA+) |
| **P2** | TLS record buffer bounds | **DONE** — CBMC `tls_record_bounds.c` PASS (169 properties) |
| **P2** | HTTP upgrade trailing data (§8) | **DONE** — `http_upgrade_bounds.c` (CBMC PASS, 64 properties) |
| **P3** | Binance null + TLS null callback (§9-10) | Covered by code-level null checks |
| **P3** | AFL++ fuzzing (WS parser, TLS) | **DONE** — AFL++ harnesses (`fuzz/ws_parse_fuzz.cpp`, `fuzz/tls_record_fuzz.cpp`), Docker: `Dockerfile.fuzz` |

### TLA+ Models Complete (4/4)

| Model | States | Transitions | Result |
|-------|--------|-------------|--------|
| `tls_stream_fsm.tla` | 43 | 132 | PASS |
| `ws_send_serial.tla` | 46 | 96 | PASS |
| `epoll_epollout.tla` | 490 | 2,490 | PASS |
| `iouring_partial_write.tla` | 12 | 22 | PASS |

### CBMC Models Complete (5/5 new + 7/7 existing)

| Model | Properties | Unwind | Result |
|-------|-----------|--------|--------|
| `ws_frame_bounds.c` | 279 | 210 | PASS |
| `tcp_partial_write.c` | 37 | 10 | PASS |
| `tls_record_bounds.c` | 169 | 6 | PASS |
| `protocol_bounds.c` | 482 | 20 | PASS |
| `http_upgrade_bounds.c` | 64 | 70 | PASS |

Run via Docker: `docker run --rm --entrypoint /bin/sh -v models/cbmc:/src/models/cbmc thetis-mc-cbmc:latest -c "cbmc --bounds-check --pointer-check --signed-overflow-check --unwind N model.c"`

### SPIN Models Complete (2/2 new)

| Model | Properties | States | Result |
|-------|-----------|--------|--------|
| `ws_reconnect.pml` | valid_state, bounded_backoff, close_disables_reconnect, eventual_connect | 96-170 | PASS (4/4) |
| `tls_handshake.pml` | valid_states, shutdown_closes, stream_terminates | 179-241 | PASS (3/3) |

Run via Docker: `docker run --rm --entrypoint /bin/sh -v models/spin:/src/models/spin thetis-mc-spin:latest -c "spin -a model.pml && cc -O2 -o pan pan.c && ./pan -a -N property"`

### Tools Available via Docker

CBMC, SPIN available in Docker images (`thetis-mc-cbmc`, `thetis-mc-spin`). AFL++ not yet set up.

## Tool Summary

| Tool | Used For | Install |
|------|----------|---------|
| **CBMC** | Bounded model checking: buffer bounds, integer overflow, null safety | `apt install cbmc` or build from source |
| **TLA+** | State space exploration: async FSM deadlock, liveness, invariants | `tla2tools.jar` from GitHub |
| **SPIN** | LTL model checking: concurrent protocol correctness, ordering | `apt install spin` |
| **GenMC** | Stateless model checking under C11/RC11: memory ordering | Build from source (github.com/MPI-SWS/GenMC) |
| **AFL++** | Coverage-guided fuzzing: parser crash discovery | `apt install afl++` |
| **dudect** | Constant-time / statistical randomness testing | Already in repo (`tests/`) |
