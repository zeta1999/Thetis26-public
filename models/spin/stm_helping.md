# SPIN Model: OneFile-WF Helping Protocol

## What it verifies

The wait-free helping mechanism in OneFile-WF: when a thread wins the CAS on
curTx, it runs `transformAll()` which executes ALL announced operations from
ALL threads. This guarantees bounded progress — every announced operation
completes within a finite number of commit rounds.

## Properties

| Property | Type | Description |
|----------|------|-------------|
| `all_done` | LTL liveness | Every thread eventually completes its transaction |
| `help_guaranteed` | LTL liveness | Every announced operation eventually executes |

## Model

- 3 threads, each announces one operation (counter increment)
- CAS on curSeq is nondeterministic (success/failure)
- On CAS success: winner runs `transform_all()`, executing ALL pending ops
- Each thread loops up to 4 times (matching `inner_update_tx` iterations)
- After loop: assert own operation was completed (by self or helper)

## Key insight

The transformAll mechanism is what makes OneFile **wait-free** rather than
merely lock-free. A thread that repeatedly loses the CAS will have its
operation picked up by whichever thread wins. The model proves that under
fair scheduling, every thread's operation completes in bounded time.

## Run

```bash
spin -a stm_helping.pml
cc -O2 -DMEMLIM=1024 -o pan pan.c
./pan -a -f
```
