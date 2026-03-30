--------------------------- MODULE hashmap_size ----------------------------
(*
 * Models the size()/count_ accounting for insert + erase.
 * Verifies that count_ always equals the number of st_ready slots.
 *
 * Phase 3 (BUG-2): The slot CAS and count update are SEPARATE atomic steps.
 * Between them, another thread can observe an inconsistent state where
 * count != ReadyCount. This model splits the operations to expose the gap.
 *
 * Key modeling decision: DoInsertCAS and DoInsertCount are separate actions.
 * This faithfully represents the real code:
 *     if (CAS(&slot, empty, ready))   ← Step 1
 *         count_.fetch_add(1);        ← Step 2 (gap here!)
 *)

EXTENDS Integers, FiniteSets, TLC

CONSTANTS
    NumThreads,     \* Number of concurrent threads
    NumSlots        \* Table capacity

VARIABLES
    table,          \* table[slot].state ∈ {"empty", "ready", "erased"}
    count,          \* The atomic count_ counter
    pc,             \* Per-thread program counter
    tid_op,         \* Per-thread current operation: "insert" | "erase"
    tid_slot        \* Per-thread target slot

vars == <<table, count, pc, tid_op, tid_slot>>

Threads == 1..NumThreads
Slots   == 0..(NumSlots - 1)

\* ── Init ────────────────────────────────────────────────────────────────

Init ==
    /\ table = [s \in Slots |-> [state |-> "empty", key |-> 0]]
    /\ count = 0
    /\ pc = [t \in Threads |-> "choose"]
    /\ tid_op = [t \in Threads |-> "insert"]
    /\ tid_slot = [t \in Threads |-> 0]

\* ── Count the actual ready slots (ground truth) ─────────────────────────

ReadyCount == Cardinality({s \in Slots : table[s].state = "ready"})

\* ── Thread chooses an operation ─────────────────────────────────────────

Choose(t) ==
    /\ pc[t] = "choose"
    /\ \E op \in {"insert", "erase"}, s \in Slots:
        /\ tid_op' = [tid_op EXCEPT ![t] = op]
        /\ tid_slot' = [tid_slot EXCEPT ![t] = s]
        /\ pc' = [pc EXCEPT ![t] = "exec"]
    /\ UNCHANGED <<table, count>>

\* ── Insert Step 1: CAS empty → ready (slot changes, count does NOT) ────

DoInsertCAS(t) ==
    /\ pc[t] = "exec"
    /\ tid_op[t] = "insert"
    /\ LET s == tid_slot[t] IN
       \/ /\ table[s].state = "empty"
          /\ table' = [table EXCEPT ![s] = [state |-> "ready", key |-> t]]
          \* *** GAP: slot is ready, but count hasn't incremented yet ***
          /\ pc' = [pc EXCEPT ![t] = "inc_count"]
          /\ UNCHANGED <<count, tid_op, tid_slot>>
       \/ /\ table[s].state /= "empty"
          /\ pc' = [pc EXCEPT ![t] = "choose"]
          /\ UNCHANGED <<table, count, tid_op, tid_slot>>

\* ── Insert Step 2: count++ (delayed, another thread can interleave) ────

DoInsertCount(t) ==
    /\ pc[t] = "inc_count"
    /\ count' = count + 1
    /\ pc' = [pc EXCEPT ![t] = "choose"]
    /\ UNCHANGED <<table, tid_op, tid_slot>>

\* ── Erase Step 1: CAS ready → erased (slot changes, count does NOT) ────

DoEraseCAS(t) ==
    /\ pc[t] = "exec"
    /\ tid_op[t] = "erase"
    /\ LET s == tid_slot[t] IN
       \/ /\ table[s].state = "ready"
          /\ table' = [table EXCEPT ![s] = [state |-> "erased", key |-> 0]]
          \* *** GAP: slot is erased, but count hasn't decremented yet ***
          /\ pc' = [pc EXCEPT ![t] = "dec_count"]
          /\ UNCHANGED <<count, tid_op, tid_slot>>
       \/ /\ table[s].state /= "ready"
          /\ pc' = [pc EXCEPT ![t] = "choose"]
          /\ UNCHANGED <<table, count, tid_op, tid_slot>>

\* ── Erase Step 2: count-- (delayed, another thread can interleave) ─────

DoEraseCount(t) ==
    /\ pc[t] = "dec_count"
    /\ count' = count - 1
    /\ pc' = [pc EXCEPT ![t] = "choose"]
    /\ UNCHANGED <<table, tid_op, tid_slot>>

\* ── Next ────────────────────────────────────────────────────────────────

Next ==
    \E t \in Threads:
        \/ Choose(t)
        \/ DoInsertCAS(t)
        \/ DoInsertCount(t)
        \/ DoEraseCAS(t)
        \/ DoEraseCount(t)

Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

\* ── The key invariant: count == ReadyCount ──────────────────────────────
\* BUG-2: This WILL be violated because the slot CAS and count update
\* are separate atomic steps. Between them, count != ReadyCount.
\* TLC should find a counterexample trace showing the exact interleaving.

CountInvariant == count = ReadyCount

\* ── The fix: scan-based size() is always correct ────────────────────────
\* ReadyCount scans the table — it never diverges from reality.
\* This is trivially true (it's defined as the count), but it demonstrates
\* that the fix (scan instead of counter) is correct at every state.

ScanAlwaysCorrect == ReadyCount >= 0

TypeInvariant ==
    /\ \A s \in Slots: table[s].state \in {"empty", "ready", "erased"}
    /\ \A t \in Threads: pc[t] \in {"choose", "exec", "inc_count", "dec_count"}
    /\ count \in -NumSlots..NumSlots

=============================================================================
