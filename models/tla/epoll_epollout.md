# Epoll EPOLLOUT Management — TLA+ Model

**File**: `epoll_epollout.tla` / `epoll_epollout.cfg`
**Category**: Networking (epoll event management)
**Tool**: TLA+ / TLC model checker
**Status**: PASS

## What This Model Proves

Verifies that EPOLLOUT is enabled if and only if there are pending connects or
writes for the fd (M5 fix — no spurious wakeups), and that EPOLLERR drains all
pending reads and writes (L2 fix).

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `MaxOps` | 4 | Max operations to model |

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `epollout_on` | Boolean | Is EPOLLOUT registered for this fd? |
| `pend_connects` | 0..MaxOps | Number of pending connects |
| `pend_writes` | 0..MaxOps | Number of pending writes |
| `pend_reads` | 0..MaxOps | Number of pending reads |
| `ops_done` | Int | Total operations completed |

### Actions

**`SubmitConnect`**: Queue a connect, enable EPOLLOUT.
**`SubmitWrite`**: Queue a write, enable EPOLLOUT.
**`SubmitRead`**: Queue a read (no EPOLLOUT change).
**`ConnectComplete`**: Connect completes via EPOLLOUT; clear EPOLLOUT if no more pending.
**`WriteComplete`**: Write completes via EPOLLOUT; clear EPOLLOUT if no more pending.
**`ReadComplete`**: Read completes via EPOLLIN.
**`EpollError`**: EPOLLERR fires — drain all pending ops (L2 fix).

## Properties Verified

### `TypeOK`
All variables in valid domains.

### `EpolloutInvariant`
EPOLLOUT disabled implies no pending connects or writes.

### `WritesComplete` (liveness)
Pending writes eventually complete.

### `ConnectsComplete` (liveness)
Pending connects eventually complete.

## How to Run

```bash
docker run --rm --entrypoint tlc thetis-mc-tla -config epoll_epollout.cfg epoll_epollout.tla
```

**Expected**: PASS — all safety invariants and liveness properties hold.

## Related Source

`include/thetis/net/detail/epoll_backend.hpp`
