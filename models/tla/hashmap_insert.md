# Insert Probe Loop — TLA+ Model

**File**: `hashmap_insert.tla` / `hashmap_insert.cfg` / `hashmap_insert_buggy.cfg`
**Bug**: BUG-1
**Tool**: TLA+ / TLC model checker
**Status**: PASS (fixed version); Liveness FAIL (buggy version — livelock detected)

## What This Model Proves

This model proves that the CAS-retry fix for BUG-1 eliminates the insert probe
loop livelock. When two threads race to CAS the same empty slot, the loser
advances to the next slot instead of retrying the same slot indefinitely.

## Background: BUG-1

The original insert code used `--steps` in the CAS failure path, which canceled
the `++steps` in the for-loop increment. Net effect: steps unchanged, slot
unchanged — infinite retry on the same slot. With 2+ threads hashing to the
same slot, both spin forever.

**Fix**: On CAS failure, advance to the next slot (`idx = (idx + 1) % capacity`)
and consume one probe step.

## Model Structure

### Constants

| Constant | Config Value | Meaning |
|----------|-------------|---------|
| `NumThreads` | 2 | Number of concurrent inserters |
| `NumSlots` | 4 | Table capacity |
| `MaxProbe` | 4 | Maximum probe steps per insert |
| `UseBuggyRetry` | FALSE/TRUE | Switches between fix and bug |

All threads insert keys that hash to slot 0 (key = t * NumSlots), forcing
maximum contention on the same starting slot.

### Variables

| Variable | Type | Meaning |
|----------|------|---------|
| `table[s]` | Record{state, key} | Slot state ("empty"/"writing"/"ready") + key |
| `pc[t]` | String | Program counter: "probe", "cas", "done" |
| `tid_key[t]` | Int | Key thread t is inserting |
| `tid_slot[t]` | Int | Current probe index for thread t |
| `tid_steps[t]` | Int | Remaining probe steps |
| `tid_result[t]` | String | Outcome: "pending"/"ok"/"full" |

### Actions

**`ProbeStep(t)`**: Thread t examines its current slot.
- If empty: transition to "cas" state (attempt CAS).
- If ready with same key: done (duplicate insert).
- If occupied by different key: advance to next slot, decrement steps.

**`CASSuccess(t)`**: Slot is still empty. CAS succeeds — slot transitions to
"ready" with thread's key. Thread is done.

**`CASFailure(t)`**: Slot is no longer empty (another thread claimed it).
- **Buggy** (`UseBuggyRetry=TRUE`): Neither slot nor steps change. Thread
  retries same slot forever — livelock.
- **Fixed** (`UseBuggyRetry=FALSE`): Advance to next slot, decrement steps.

**`ProbeExhausted(t)`**: Steps reach 0. Thread gives up with result "full".

## Properties Verified

### `TypeInvariant`
All variables in valid domains.

### `SlotSafety`
No two different keys occupy the same slot at the same time. This is the CAS
correctness property — CAS serializes slot claims.

### `Liveness` (`<>AllDone`)
Every thread eventually reaches "done". This detects livelock: if two threads
spin on the same slot forever, `AllDone` is never satisfied.

## Configurations

- `hashmap_insert.cfg`: `UseBuggyRetry = FALSE` — PASS (all properties).
- `hashmap_insert_buggy.cfg`: `UseBuggyRetry = TRUE` — FAIL (Liveness violated,
  TLC produces a counterexample trace showing two threads stuck on slot 0).

## Assumptions & Limitations

- Models only the probe loop, not the full hashmap (no resize, no erase).
- Keys are chosen to force collision; real hashing distributes better.
- Does not model memory ordering (TLA+ is sequentially consistent).
- `MaxProbe = NumSlots` means every slot is reachable — real code may have
  smaller probe limits.

## How to Run

```bash
# Fixed version (should PASS)
docker run --rm --entrypoint tlc thetis-mc-tla -config hashmap_insert.cfg hashmap_insert.tla

# Buggy version (should FAIL Liveness)
docker run --rm --entrypoint tlc thetis-mc-tla -config hashmap_insert_buggy.cfg hashmap_insert.tla
```
