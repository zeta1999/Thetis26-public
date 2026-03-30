# Concurrent Insert Collision Under ARM — Nidhugg Model

**File**: `find_arm.cpp`
**Bug**: BUG-1 (CAS failure + advance fix)
**Tool**: Nidhugg (SC + TSO memory model verification)
**Status**: SC PASS (4 traces), TSO PASS (8 traces)

## What This Model Proves

Mirrors `genmc/find_ordering.c` in C++. Two threads insert different keys
hashing to the same slot. The CAS loser advances to the next slot (BUG-1 fix).
Both keys must end up in the table.

## Threads

**Thread 1**: `insert(1, 0xAAAA)` — hashes to slot 1.
**Thread 2**: `insert(1 + NUM_SLOTS, 0xBBBB)` — also hashes to slot 1.

`insert()` probes linearly: CAS(empty->writing, acq_rel), write, store(ready,
release). On CAS failure, advance to next slot.

## Assertion

`insert_count == 2` — both inserts succeeded.

## How to Run

```bash
clang++ -std=c++17 -S -emit-llvm -o find_arm.ll find_arm.cpp
nidhugg --sc find_arm.ll
nidhugg --tso find_arm.ll
```

**Expected**: SC PASS (4 traces), TSO PASS (8 traces). More TSO traces because
x86-TSO allows additional store buffer orderings.
