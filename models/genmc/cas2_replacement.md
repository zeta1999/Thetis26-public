# Pointer-to-Pair CAS Replacement — GenMC Model

**File**: `cas2_replacement.c`
**Bug**: v6 design verification (replaces CAS2/128-bit with pointer-width CAS)
**Tool**: GenMC (C11 memory model exploration)
**Status**: PASS (5 executions)

## What This Model Proves

Verifies that the v6 design — CAS on a pointer to an immutable entry instead
of CAS2 on a 128-bit {tag, key_bits} pair — correctly publishes all entry
fields to concurrent readers. This is critical for RISC-V support (no 128-bit
CAS) and simplifies the entry lifecycle.

## Model Structure

### Shared State

- `slot`: `_Atomic(struct entry *)` — the slot, holding a pointer to an entry.
- Sentinel values: `SLOT_EMPTY = (entry*)0`, `SLOT_ERASED = (entry*)1`.

### Entry Structure

```c
struct entry {
    uint32_t version;
    uint32_t key;
    uint32_t value;
};
```

Entries are allocated, fully initialized, then published via a single
pointer-width CAS. Once published, entries are immutable (key, value, version
never change). This eliminates the WRITING->READY two-phase protocol.

### Threads

**Inserter (Thread 1)**:
1. `malloc` entry, write all fields (non-atomic, before publication).
2. CAS `slot`: `SLOT_EMPTY -> entry*` with `release`.
   The release ensures all field writes are visible to acquire readers.

**Finder (Thread 2)**:
1. Load `slot` with `acquire`.
2. If non-null and not ERASED, read all fields — must be fully initialized.
3. Assert `version == TEST_VER`, `key == TEST_KEY`, `value == TEST_VAL`.

**Eraser (Thread 3)**:
1. Load `slot` with `acquire`.
2. If valid pointer, CAS `slot`: `entry* -> SLOT_ERASED` with `acq_rel`.
3. In real code, the old entry would be retired via EBR.

### Memory Orderings

- **CAS release (inserter)**: Publishes the entry. All field writes happen-before
  any acquire load of the pointer.
- **Load acquire (finder)**: Synchronizes with inserter's release. Fields visible.
- **CAS acq_rel (eraser)**: Acquires the current pointer (for validation) and
  releases the ERASED sentinel.

## Assertion

If the finder loads a valid entry pointer (not EMPTY, not ERASED), all fields
must contain the values written by the inserter. A violation would mean the
pointer CAS does not properly publish the entry fields.

## How to Run

```bash
genmc -- cas2_replacement.c
```

**Expected**: PASS — 5 executions (various orderings of insert/find/erase).
