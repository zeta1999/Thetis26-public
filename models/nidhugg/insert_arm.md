# Insert/Find Under ARM Memory Model — Nidhugg Model

**File**: `insert_arm.cpp`
**Bug**: Related to BUG-1 (insert visibility)
**Tool**: Nidhugg (SC + TSO memory model verification)
**Status**: SC PASS (3 traces), TSO PASS (3 traces)

## What This Model Proves

Mirrors `genmc/insert_ordering.c` but in C++ with `std::atomic`, compiled to
LLVM IR for Nidhugg. Verifies insert/find visibility under sequential
consistency and x86-TSO memory models.

## Model Structure

### Slot Structure

```cpp
struct Slot {
    std::atomic<uint32_t> state;    // 0=empty, 1=writing, 2=ready
    std::atomic<uint32_t> key;
    uint32_t value;                 // Non-atomic
};
```

Uses 32-bit atomics (Nidhugg handles these reliably).

### Threads

**Writer**: CAS `state: EMPTY -> WRITING` (acq_rel), write key (relaxed) +
value (non-atomic), store `state = READY` (release).

**Reader**: Load `state` (acquire). If READY and key matches, assert
`value == TEST_VAL`.

### Memory Orderings

CAS uses `acq_rel/acquire` — the minimum ARM-compatible ordering. ARM CAS via
`ldaxr/stlxr` is always at least acq_rel on hardware.

## Note on ARM Backend

Nidhugg v0.3.1's `--arm` mode has a known limitation: false positives on
textbook release/acquire patterns. Use GenMC for C11 memory model verification.

## How to Run

```bash
clang++ -std=c++17 -S -emit-llvm -o insert_arm.ll insert_arm.cpp
nidhugg --sc insert_arm.ll      # Sequential consistency
nidhugg --tso insert_arm.ll     # x86-TSO
```

**Expected**: SC PASS (3 traces), TSO PASS (3 traces).
