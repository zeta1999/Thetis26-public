# Bounded-Patience + LF Fallback — SPIN Model

**File**: `bounded_patience.pml`
**Bug**: BUG-4 context (ordered_dict_wf_v3 design after removing Kogan-Petrank)
**Tool**: SPIN (LTL model checking)
**Status**: PASS (all_done + counter_correct)

## What This Model Proves

After BUG-4 (Kogan-Petrank helping + skip-list marking = livelock),
`ordered_dict_wf_v3` uses a simpler strategy. This model verifies that
bounded-patience + lock-free fallback guarantees termination.

## Model Structure

### Process: `worker(tid)`

**Fast path**: Try CAS up to `PATIENCE=2` times.
- CAS succeeds (nondeterministic): increment counter, done.
- CAS fails: increment tries.

**Slow path** (if fast path exhausted): Unbounded lock-free retry with
bounded interference.
- Each CAS failure implies another thread made progress.
- After `N_THREADS - 1` failures, all other threads are done, so the
  remaining thread must succeed deterministically.
- Model enforces this: after `lf_tries >= N_THREADS - 1`, CAS always succeeds.

## LTL Properties

### `all_done`
```
<> (t_done[0] == 1 && t_done[1] == 1 && t_done[2] == 1)
```
All threads eventually finish.

### `counter_correct`
```
[] (t_done[0] + t_done[1] + t_done[2] <= counter)
```
Counter never under-counts completed threads (no lost increments).

## How to Run

```bash
spin -a bounded_patience.pml
cc -O2 -DMEMLIM=1024 -o pan pan.c
./pan -a -f
```

**Expected**: PASS — 0 errors.
