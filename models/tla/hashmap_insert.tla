--------------------------- MODULE hashmap_insert ---------------------------
(*
 * Models the dense hashmap insert probe loop for 2-4 threads.
 * Verifies:
 *   - Safety:  No two threads claim the same slot for different keys
 *   - Liveness: Every insert eventually completes (no livelock)
 *
 * Models both the BUGGY version (--steps on CAS failure → livelock)
 * and the FIXED version (advance to next slot on CAS failure).
 *)

EXTENDS Integers, Sequences, FiniteSets, TLC

CONSTANTS
    NumThreads,     \* Number of concurrent inserters (2..4)
    NumSlots,       \* Table capacity (4..8 for tractable state space)
    MaxProbe,       \* Max probe steps per insert
    UseBuggyRetry   \* TRUE = --steps (bug), FALSE = advance (fix)

VARIABLES
    table,          \* table[slot] ∈ {"empty", "writing", "ready"} × key
    pc,             \* program counter per thread
    tid_key,        \* key each thread is inserting
    tid_slot,       \* current probe index per thread
    tid_steps,      \* remaining probe steps per thread
    tid_result      \* outcome: "pending" | "ok" | "full"

vars == <<table, pc, tid_key, tid_slot, tid_steps, tid_result>>

Threads == 1..NumThreads
Slots   == 0..(NumSlots - 1)

Hash(key) == key % NumSlots

\* ── Init ────────────────────────────────────────────────────────────────

Init ==
    /\ table = [s \in Slots |-> [state |-> "empty", key |-> 0]]
    /\ pc = [t \in Threads |-> "probe"]
    \* Keys chosen so all threads hash to slot 0 (forces contention).
    \* Thread t inserts key = t * NumSlots (e.g., 4, 8 with NumSlots=4).
    /\ tid_key = [t \in Threads |-> t * NumSlots]
    /\ tid_slot = [t \in Threads |-> Hash(t * NumSlots)]
    /\ tid_steps = [t \in Threads |-> MaxProbe]
    /\ tid_result = [t \in Threads |-> "pending"]

\* ── Probe step ──────────────────────────────────────────────────────────

ProbeStep(t) ==
    /\ pc[t] = "probe"
    /\ tid_steps[t] > 0
    /\ LET s == tid_slot[t]
           k == tid_key[t]
       IN
       \/ \* Slot is empty → attempt CAS (writing)
          /\ table[s].state = "empty"
          /\ pc' = [pc EXCEPT ![t] = "cas"]
          /\ UNCHANGED <<table, tid_key, tid_slot, tid_steps, tid_result>>
       \/ \* Slot has our key already → done (duplicate)
          /\ table[s].state = "ready"
          /\ table[s].key = k
          /\ pc' = [pc EXCEPT ![t] = "done"]
          /\ tid_result' = [tid_result EXCEPT ![t] = "ok"]
          /\ UNCHANGED <<table, tid_key, tid_slot, tid_steps>>
       \/ \* Slot occupied by different key → advance
          /\ table[s].state \in {"ready", "writing"}
          /\ table[s].key /= k
          /\ tid_slot' = [tid_slot EXCEPT ![t] = (s + 1) % NumSlots]
          /\ tid_steps' = [tid_steps EXCEPT ![t] = tid_steps[t] - 1]
          /\ UNCHANGED <<table, pc, tid_key, tid_result>>

\* ── CAS attempt ─────────────────────────────────────────────────────────

CASSuccess(t) ==
    /\ pc[t] = "cas"
    /\ LET s == tid_slot[t]
           k == tid_key[t]
       IN
       /\ table[s].state = "empty"   \* CAS succeeds: still empty
       /\ table' = [table EXCEPT ![s] = [state |-> "ready", key |-> k]]
       /\ pc' = [pc EXCEPT ![t] = "done"]
       /\ tid_result' = [tid_result EXCEPT ![t] = "ok"]
       /\ UNCHANGED <<tid_key, tid_slot, tid_steps>>

CASFailure(t) ==
    /\ pc[t] = "cas"
    /\ LET s == tid_slot[t]
       IN
       /\ table[s].state /= "empty"  \* CAS fails: slot taken
       /\ IF UseBuggyRetry
          THEN \* BUG: --steps in for-loop body cancels ++steps in loop increment.
               \* Net effect: steps unchanged, slot unchanged → infinite retry on same slot.
               /\ UNCHANGED tid_steps
               /\ UNCHANGED tid_slot
          ELSE \* FIX: advance to next slot, consume one step
               /\ tid_slot' = [tid_slot EXCEPT ![t] = (s + 1) % NumSlots]
               /\ tid_steps' = [tid_steps EXCEPT ![t] = tid_steps[t] - 1]
       /\ pc' = [pc EXCEPT ![t] = "probe"]
       /\ UNCHANGED <<table, tid_key, tid_result>>

\* ── Exhausted probes ────────────────────────────────────────────────────

ProbeExhausted(t) ==
    /\ pc[t] = "probe"
    /\ tid_steps[t] = 0
    /\ pc' = [pc EXCEPT ![t] = "done"]
    /\ tid_result' = [tid_result EXCEPT ![t] = "full"]
    /\ UNCHANGED <<table, tid_key, tid_slot, tid_steps>>

\* ── Next ────────────────────────────────────────────────────────────────

Next ==
    \E t \in Threads:
        \/ ProbeStep(t)
        \/ CASSuccess(t)
        \/ CASFailure(t)
        \/ ProbeExhausted(t)

Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

\* ── Safety: No two different keys in the same slot ──────────────────────

SlotSafety ==
    \A s \in Slots:
        table[s].state = "ready" =>
            \A s2 \in Slots:
                (s /= s2 /\ table[s2].state = "ready") =>
                    table[s].key /= table[s2].key \/ s = s2

\* ── Liveness: Every thread eventually finishes ──────────────────────────

AllDone == \A t \in Threads: pc[t] = "done"

Liveness == <>AllDone

\* ── Invariants ──────────────────────────────────────────────────────────

TypeInvariant ==
    /\ \A s \in Slots: table[s].state \in {"empty", "writing", "ready"}
    /\ \A t \in Threads: pc[t] \in {"probe", "cas", "done"}
    /\ \A t \in Threads: tid_result[t] \in {"pending", "ok", "full"}

=============================================================================
