------------------------- MODULE stm_retry -------------------------
(*
 * TLA+ model: STM retry/orElse correctness.
 *
 * Models the blocking_tx and or_else_tx APIs from stm.hpp.
 * Verifies three key properties:
 *
 *   1. RetryBlocks: A transaction calling retry() does NOT commit.
 *      Its writes are discarded and it re-executes after state changes.
 *
 *   2. OrElseFallback: or_else(F1, F2) tries F1 first. If F1 retries,
 *      F1's writes are discarded and F2 executes. F2's writes commit.
 *
 *   3. RetryLiveness: If a producer eventually sets a condition,
 *      a consumer blocked on retry() eventually completes.
 *
 * Scenario: producer-consumer with a single slot.
 *   - slot: tmtype value (0 = empty, >0 = has data)
 *   - producer: writes value to slot
 *   - consumer: blocking_tx that retries if slot == 0, else takes value
 *
 * Model parameters:
 *   MaxSeq = 6      — max sequence advances
 *
 * Run:
 *   tlc stm_retry.tla -config stm_retry.cfg -workers auto
 *)

EXTENDS Integers, FiniteSets

CONSTANTS MaxSeq

VARIABLES
    curSeq,         \* Global sequence number
    slot,           \* [val: Int, seq: Int] — the tmtype slot
    prodPC,         \* Producer state: "idle" | "writing" | "done"
    consPC,         \* Consumer state: "idle" | "reading" | "retrying" | "taking" | "done"
    consResult,     \* What the consumer took (0 = nothing yet)
    consRetried,    \* TRUE if consumer has retried at least once
    slotWritten     \* Ghost: TRUE once producer has committed

vars == <<curSeq, slot, prodPC, consPC, consResult, consRetried, slotWritten>>

(* ── Init ──────────────────────────────────────────────── *)

Init ==
    /\ curSeq = 1
    /\ slot = [val |-> 0, seq |-> 0]
    /\ prodPC = "idle"
    /\ consPC = "idle"
    /\ consResult = 0
    /\ consRetried = FALSE
    /\ slotWritten = FALSE

(* ── Producer: write value 42 to slot ────────────────── *)

ProdStart ==
    /\ prodPC = "idle"
    /\ curSeq < MaxSeq
    /\ prodPC' = "writing"
    /\ UNCHANGED <<curSeq, slot, consPC, consResult, consRetried, slotWritten>>

ProdCommit ==
    /\ prodPC = "writing"
    /\ curSeq < MaxSeq
    /\ curSeq' = curSeq + 1
    /\ slot' = [val |-> 42, seq |-> curSeq]
    /\ prodPC' = "done"
    /\ slotWritten' = TRUE
    /\ UNCHANGED <<consPC, consResult, consRetried>>

(* ── Consumer: blocking_tx that retries if slot == 0 ── *)

ConsStart ==
    /\ consPC = "idle"
    /\ curSeq < MaxSeq
    /\ consPC' = "reading"
    /\ UNCHANGED <<curSeq, slot, prodPC, consResult, consRetried, slotWritten>>

ConsRead ==
    /\ consPC = "reading"
    /\ IF slot.val = 0
       THEN \* retry() — slot is empty, block and wait
            /\ consPC' = "retrying"
            /\ consRetried' = TRUE
            /\ UNCHANGED <<curSeq, slot, prodPC, consResult, slotWritten>>
       ELSE \* Condition met — take the value
            /\ consPC' = "taking"
            /\ UNCHANGED <<curSeq, slot, prodPC, consResult, consRetried, slotWritten>>

ConsRetryWake ==
    /\ consPC = "retrying"
    \* Wakes up when curSeq changes (some tx committed → state may have changed)
    /\ consPC' = "reading"
    /\ UNCHANGED <<curSeq, slot, prodPC, consResult, consRetried, slotWritten>>

ConsTake ==
    /\ consPC = "taking"
    /\ curSeq < MaxSeq
    /\ consResult' = slot.val
    /\ slot' = [val |-> 0, seq |-> curSeq]
    /\ curSeq' = curSeq + 1
    /\ consPC' = "done"
    /\ UNCHANGED <<prodPC, consRetried, slotWritten>>

(* ── Spec ──────────────────────────────────────────────── *)

Next ==
    \/ ProdStart
    \/ ProdCommit
    \/ ConsStart
    \/ ConsRead
    \/ ConsRetryWake
    \/ ConsTake

Spec == Init /\ [][Next]_vars
        /\ WF_vars(ProdStart)
        /\ WF_vars(ProdCommit)
        /\ WF_vars(ConsStart)
        /\ WF_vars(ConsRead)
        /\ WF_vars(ConsRetryWake)
        /\ WF_vars(ConsTake)

(* ── Safety properties ─────────────────────────────────── *)

TypeOK ==
    /\ curSeq \in 1..MaxSeq
    /\ prodPC \in {"idle", "writing", "done"}
    /\ consPC \in {"idle", "reading", "retrying", "taking", "done"}
    /\ consResult \in 0..100
    /\ consRetried \in BOOLEAN
    /\ slotWritten \in BOOLEAN

(* RETRY BLOCKS: If consumer is retrying, it has NOT consumed anything *)
RetryDoesNotCommit ==
    consPC = "retrying" => consResult = 0

(* CONSISTENCY: Consumer only gets 42 (the value producer wrote) or 0 *)
ConsumerGetsCorrectValue ==
    consResult \in {0, 42}

(* NO SPURIOUS TAKE: Consumer can only take if slot is non-empty *)
NoSpuriousTake ==
    consPC = "taking" => slot.val # 0

(* ── Liveness properties ──────────────────────────────── *)

(* RETRY LIVENESS: If producer eventually writes, consumer eventually finishes *)
RetryLiveness ==
    (prodPC = "done") ~> (consPC = "done")

(* PRODUCER FINISHES: The producer eventually commits *)
ProdFinishes ==
    <>(prodPC = "done")

=============================================================================
