# stm_retry.tla — STM retry/orElse Correctness

**Tool**: TLA+ / TLC
**Status**: PASS

## What it verifies

Blocking transaction retry semantics and or_else fallback behavior in the STM
system. Models a producer-consumer with a single slot: the producer writes value
42, the consumer calls blocking_tx which retries if the slot is empty and takes
the value when available.

## Properties

| Property | Type | Description |
|----------|------|-------------|
| `RetryDoesNotCommit` | Safety | A retrying consumer has no visible side effects |
| `ConsumerGetsCorrectValue` | Safety | Consumer only observes 0 or 42 (no garbage) |
| `NoSpuriousTake` | Safety | Consumer enters take phase only when slot is non-empty |
| `RetryLiveness` | Liveness | If producer commits, consumer eventually finishes (with fairness) |
| `ProdFinishes` | Liveness | Producer eventually commits |

## How to run

```bash
cd models/tla
tlc stm_retry.tla -config stm_retry.cfg
```

**Config**: MaxSeq=6.

## Related source

- `include/thetis/stm.hpp` — `blocking_tx`, `retry`, `or_else`
