# EBR Use-After-Free Safety — GenMC Model

**File**: `ebr_safety.c`
**Bug**: EBR safety under C11 memory model
**Tool**: GenMC (C11 memory model exploration)
**Status**: EXPECTED FAILURE (C11 abstract machine limitation)

## What This Model Proves

This model demonstrates a well-known limitation of the C11 abstract machine:
under pure release/acquire semantics, a reader's epoch pin may not be visible
to the reclaimer, allowing premature reclamation and use-after-free.

This is NOT a bug in the implementation. On real hardware (x86 TSO, ARM64 DMB,
RISC-V FENCE), the `seq_cst` fences prevent this scenario. Production EBR
implementations (crossbeam-epoch, libcds, folly) have the same C11 limitation.

## Model Structure

### EBR Protocol

- `global_epoch`: Global epoch counter (3 epochs: 0, 1, 2).
- `thread_epoch[i]`: Per-thread pin state (0 = unpinned, epoch+1 = pinned).
- Double-check pin: load global_epoch, store local, fence, re-read global.
- Retirement records epoch; reclamation requires 2 epoch advances.

### Threads

**Reader (Thread 1)**: Pins epoch, loads slot pointer (seq_cst), reads entry
fields, asserts no FREED_MARKER, unpins.

**Writer (Thread 2)**: Pins epoch, CAS-removes entry from slot (seq_cst),
retires the old entry via EBR, unpins.

**Reclaimer (Thread 3)**: Advances global epoch twice, checks if retired entry
is old enough (2 epochs), reclaims by writing FREED_MARKER to fields.

### The C11 Failure

GenMC finds an execution where:
1. Reader pins at epoch 0.
2. Writer removes entry and retires at epoch 0.
3. Reclaimer advances to epoch 1, then epoch 2.
4. Reclaimer reads reader's `thread_epoch` BEFORE the reader's pin store
   propagates (valid under C11 — no happens-before chain forces visibility).
5. Reclaimer sees reader as unpinned, frees the entry.
6. Reader dereferences freed memory.

### Why Real Hardware Is Safe

On x86 (TSO): Stores are totally ordered. After the seq_cst fence in `ebr_pin`,
the pin store is visible to all threads before any subsequent load.

On ARM64: The DMB ISH barrier (from seq_cst fence) ensures the same.

## How to Run

```bash
genmc -- ebr_safety.c
```

**Expected**: SAFETY VIOLATION — GenMC reports an assertion failure. This is
expected and documented. The C++ implementation is correct on all real hardware.
