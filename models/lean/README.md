# Lean 4 Formal Specs (Cedar Pattern)

## What This Is

Lean 4 specifications of key Thetis26 invariants, following the **Cedar pattern**
(Amazon/AWS): prove properties on an abstract model in Lean, then differential-test
the C++ implementation against the model to confirm they match.

This is NOT direct C++ verification — Lean has no C++ frontend. Instead:
1. **Specify** the invariant in Lean (abstract model)
2. **Prove** it holds using Lean's theorem prover
3. **Differential-test** the C++ code against random inputs to confirm
   the concrete implementation matches the abstract spec

See: [Cedar: Lean-Verified Authorization (AWS)](https://lean-lang.org/use-cases/cedar/)

## Models

### `StmOpacity.lean` — STM Sum Invariant

Proves that serialized write transactions preserve `A + B = constant`:
- `transfer_preserves_sum`: single transfer preserves the sum
- `transfers_preserve_sum`: any sequence of transfers preserves the sum
- `serial_equivalence`: concurrent transfers produce same result regardless of serialization order
- `abort_preserves_sum`: aborted transactions have no effect

Maps to: `include/thetis/stm.hpp`, `tests/test_stm.cpp`

### `SlotFsm.lean` — Hashmap Slot State Machine

Proves slot lifecycle properties:
- `insert_makes_visible`: insert transitions empty → ready (key becomes visible)
- `erase_hides_key`: erase transitions ready → erased (key becomes invisible)
- `no_erase_from_empty`: can't erase from empty state
- `migrated_is_terminal`: migrated is a terminal state (old table)
- `empty_cycle`: full lifecycle: empty → ready → erased → empty

Maps to: `include/thetis/dense_hashmap_v6.hpp` slot states

## Setup

```bash
# Install elan (Lean version manager)
curl -sSf https://raw.githubusercontent.com/leanprover/elan/master/elan-init.sh | bash -s -- -y

# Build and verify proofs
cd models/lean
lake build

# Or via Docker
docker build -f models/lean/Dockerfile -t thetis-lean .
docker run --rm thetis-lean
```

## Why Cedar Pattern (Not Direct Verification)

| Approach | Pros | Cons |
|----------|------|------|
| **Cedar (this)** | Lean proofs are machine-checked; differential tests catch implementation bugs | Two artifacts to maintain (spec + code) |
| **CBMC (existing)** | Directly verifies C++ | Bounded (can't prove for all N) |
| **Frama-C** | Full deductive verification | C only, no C++ |
| **F\*/KaRaMeL** | Verified C extraction | Only for self-contained kernels |

The Cedar pattern complements CBMC: Lean proves **unbounded** invariants
(for all N transfers, sum is preserved), while CBMC verifies **concrete
C++ code** for bounded inputs.
