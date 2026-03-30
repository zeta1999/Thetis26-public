# Epoll EPOLLOUT Invariant — CBMC Model

**File**: `epoll_epollout_inv.c`
**Category**: Networking (epoll event management)
**Tool**: CBMC (symbolic verification with `--bounds-check --pointer-check`)
**Status**: PASS

## What This Model Proves

Cross-check of the TLA+ `epoll_epollout.tla` model. Verifies that
`epollout_enabled` is true if and only if there are pending connects or writes,
using both deterministic test sequences and symbolic (nondeterministic) operation
sequences explored by CBMC.

## Model Structure

### Deterministic Tests (Tests 1-7)

Sequential tests verifying the core protocol:
1. Initially EPOLLOUT is disabled.
2. `submit_connect` enables EPOLLOUT.
3. Completing the last connect clears EPOLLOUT.
4. `submit_write` enables EPOLLOUT.
5. `submit_read` does not affect EPOLLOUT.
6. Multiple pending ops: EPOLLOUT stays until all output ops complete.
7. `error_drain` clears all pending ops and EPOLLOUT (L2 fix).

### Symbolic Exploration (Test 8)

CBMC explores all sequences of 1-4 operations (submit_connect, submit_write,
submit_read, complete_connect, complete_write) with nondeterministic slot
selection. After every operation, the invariant is asserted:

```c
assert(sym.epollout_enabled == has_pending_output(&sym));
```

## Assertions

- `epollout_enabled == has_pending_output(s)` after every operation
- `error_drain` clears all pending arrays and disables EPOLLOUT
- No array bounds or pointer errors (CBMC built-in checks)

## How to Run

```bash
cbmc epoll_epollout_inv.c --unwind 6 --bounds-check --pointer-check
```

**Expected**: PASS — all assertions verified.

## Related Source

`include/thetis/net/detail/epoll_backend.hpp`
