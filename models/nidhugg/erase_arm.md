# Erase/Find Under ARM Memory Model — Nidhugg Model

**File**: `erase_arm.cpp`
**Bug**: Erase correctness
**Tool**: Nidhugg (SC + TSO memory model verification)
**Status**: SC PASS (2 traces), TSO PASS (2 traces)

## What This Model Proves

Mirrors `genmc/erase_ordering.c` in C++. Slot starts as ready. Concurrent
erase (CAS ready->erased) and read must not produce a torn state.

## Threads

**Eraser**: CAS `state: READY -> ERASED` with `acq_rel/acquire`.

**Reader**: Load `state` (acquire). If READY, assert `value == TEST_VAL`.

## How to Run

```bash
clang++ -std=c++17 -S -emit-llvm -o erase_arm.ll erase_arm.cpp
nidhugg --sc erase_arm.ll
nidhugg --tso erase_arm.ll
```

**Expected**: SC PASS (2 traces), TSO PASS (2 traces).
