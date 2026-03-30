# TLA+ Model: OneFile-WF STM Algorithm

## What it verifies

The core OneFile-WF commit protocol: transform → CAS(curTx) → apply.

## Properties

| Property | Type | Description |
|----------|------|-------------|
| `TypeOK` | Invariant | State variables within expected ranges |
| `SumInvariant` | Invariant | **Opacity** — A + B = 300 at every reachable state. Bank transfers (A -= 10, B += 10) preserve the sum. A torn read would show an intermediate state where the sum differs. |
| `SeqMonotonic` | Invariant | Variable sequence numbers never decrease |
| `UniqueSeq` | Invariant | **Serialization** — at most one thread in "apply" phase (CAS ensures single winner per sequence) |

## Model

- 3 threads, 2 tmtype variables (A=100, B=200), max 5 sequence advances
- Each transaction: read A, read B, write A-10, write B+10
- Commit: CAS on curSeq (serialization point)
- Apply: update varA.val/varB.val with new seq
- Helping: idle threads can help apply the owner's WriteSet

## Key insight

The SumInvariant proves **opacity** (consistent snapshots): because all write
transactions are totally ordered by curTx.seq, and each DCAS atomically updates
val+seq, a reader that validates seq against its snapshot is guaranteed to see
either the fully applied transaction or the fully unapplied state — never a
partial update.

## Run

```bash
tlc stm_onefile.tla -config stm_onefile.cfg -workers auto
```
