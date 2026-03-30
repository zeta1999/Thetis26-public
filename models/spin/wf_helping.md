# Wait-Free Helping Protocol — SPIN Model

**File**: `wf_helping.pml`
**Bug**: Models Kogan-Petrank helping pattern (ring_buffer_wf_v3, priority_queue_wf)
**Tool**: SPIN (LTL model checking)
**Status**: PASS (all_done: 1M+ states; help_guarantee: PASS)

## What This Model Proves

Verifies the Kogan-Petrank wait-free helping protocol. The critical insight:
threads in the slow-path spin loop continuously call `help_one()`, not just
passively wait. This creates a bounded progress guarantee.

## Model Structure

### Shared State

- `announce[N]`: 0 = no op, 1 = pending operation announced.
- `completed[N]`: Whether the announced op has been completed (by any thread).
- `counter`: Shared logical state being modified.

### Process: `worker(tid)`

1. **Help first**: Call `help_one()` — scan announce array, find a pending op,
   atomically complete it (CAS `completed[v]: 0 -> 1`, increment counter).

2. **Fast path**: Try CAS up to PATIENCE=2 times (nondeterministic success/fail).

3. **Slow path**: Announce own operation. Spin WITH ACTIVE HELPING:
   ```
   do :: completed[tid] == 1 -> break
      :: completed[tid] == 0 -> help_one(tid)
   od
   ```
   The active helping ensures bounded progress: each round, at least one
   announced op is completed by some thread.

### `help_one()` Implementation

Round-robin scan of announce array. If `announce[v] != 0 && completed[v] == 0`:
atomically set `completed[v] = 1` and increment counter. Only one thread wins
the atomic check (models CAS).

## LTL Properties

### `all_done`
```
<> (t_done[0] == 1 && t_done[1] == 1 && t_done[2] == 1)
```
All threads eventually complete. Requires fairness (`-f` flag).

### `help_guarantee`
```
[] ((announce[i] == 1) -> <> (completed[i] == 1))
```
Every announced operation is eventually completed by some thread.

## How to Run

```bash
spin -a wf_helping.pml
cc -O2 -DMEMLIM=1024 -o pan pan.c
./pan -a -f    # -f enables fairness
```

**Expected**: PASS — 0 errors, 1M+ states explored.
