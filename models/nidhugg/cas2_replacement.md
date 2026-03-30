# Pointer-to-Pair Replacement Under SC/TSO — Nidhugg Model

**File**: `cas2_replacement.cpp`
**Bug**: v6 design verification
**Tool**: Nidhugg (SC + TSO memory model verification)
**Status**: SC PASS (5 traces), TSO PASS (5 traces)

## What This Model Proves

Mirrors `genmc/cas2_replacement.c` in C++. Verifies that pointer-to-immutable-
entry CAS correctly publishes entry fields under SC and TSO memory models.

## Threads

**Inserter**: `malloc` entry, write fields, CAS `slot: nullptr -> entry*` (release).

**Finder**: Load `slot` (acquire). If valid, assert all fields match.

**Eraser**: Load `slot` (acquire). If valid, CAS `slot: entry* -> ERASED` (acq_rel).

## How to Run

```bash
clang++ -std=c++17 -O1 -S -emit-llvm -o cas2_replacement.ll cas2_replacement.cpp
nidhugg --sc cas2_replacement.ll
nidhugg --tso cas2_replacement.ll
```

**Expected**: SC PASS (5 traces), TSO PASS (5 traces).
