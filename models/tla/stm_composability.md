# stm_composability.tla — STM Multi-Dict Atomic Transfer

**Tool**: TLA+ / TLC
**Status**: PASS

## What it verifies

Atomic multi-dict transfer preserves key conservation. This is the core use case
for `ordered_dict_stm`. Two threads concurrently transfer a key between two dicts
(A→B and B→A), committing via CAS on curSeq. Only one wins per sequence advance;
losers abort and retry.

## Properties

| Property | Type | Description |
|----------|------|-------------|
| `ExactlyOneHasKey` | Safety | Key exists in exactly one dict at every state (never lost, never duplicated) |
| `ValuePreserved` | Safety | Value is always 100 (never corrupted during transfer) |
| `TypeOK` | Invariant | All variables in valid domains |

## How to run

```bash
cd models/tla
tlc stm_composability.tla -config stm_composability.cfg
```

**Config**: MaxSeq=8.

## Related source

- `include/thetis/ordered_dict_stm.hpp` — multi-dict atomic transfer
- `include/thetis/stm.hpp` — OneFile-WF STM commit protocol
