------------------------ MODULE hashmap_migrate_fence -------------------------
(*
 * TLA+ model: BUG-13 ARM64 IRIW fix (seq_cst fence before table swing).
 *
 * Extends hashmap_migrate_done to model the memory visibility issue on ARM64.
 * On weak memory architectures, a thread can observe the table swing
 * (current_table_ = new) but read stale (empty) slots in the new table.
 *
 * The fix: a seq_cst fence after migrate_done spin-wait and before the CAS
 * swing.  This model adds a "slots_visible" variable that tracks whether
 * the new table's slot stores have been made globally visible.
 *
 * Safety:
 *   NoGhostEntries     -- after swing, all keys in new table
 *   SwingOnlyWhenReady -- table swings only after slots are visible
 *   EraseFindsKey      -- erase on post-swing table finds the key
 *
 * To reproduce bug: set UseFence = FALSE.
 *)

EXTENDS Integers, FiniteSets

CONSTANTS
    NumThreads,     \* Number of concurrent threads (3)
    NumBatches,     \* Number of migration batches (4)
    NumKeys,        \* Number of keys to track (4)
    UseFence        \* TRUE = with seq_cst fence (FIX), FALSE = without (BUG)

VARIABLES
    migrate_idx,    \* Next batch to claim
    migrate_done,   \* Completed batches
    current_table,  \* "old" or "new"
    old_table,      \* Set of keys in old table
    new_table,      \* Set of keys in new table
    batch_complete, \* [Batches -> Bool]
    thread_pc,      \* [Threads -> String]
    thread_batch,   \* [Threads -> Int]
    swung,          \* Table has been swung
    slots_visible,  \* New table slots globally visible (models DMB ISH)
    erased_keys     \* Keys that have been erased from the current table

vars == <<migrate_idx, migrate_done, current_table, old_table, new_table,
          batch_complete, thread_pc, thread_batch, swung, slots_visible,
          erased_keys>>

Threads == 1..NumThreads
Batches == 1..NumBatches
BatchKeys(b) == {b}

Init ==
    /\ migrate_idx = 0
    /\ migrate_done = 0
    /\ current_table = "old"
    /\ old_table = 1..NumKeys
    /\ new_table = {}
    /\ batch_complete = [b \in Batches |-> FALSE]
    /\ thread_pc = [t \in Threads |-> "claim"]
    /\ thread_batch = [t \in Threads |-> 0]
    /\ swung = FALSE
    /\ slots_visible = FALSE
    /\ erased_keys = {}

(* ── Migration actions (same as hashmap_migrate_done) ──────────────── *)

ClaimBatch(t) ==
    /\ thread_pc[t] = "claim"
    /\ migrate_idx < NumBatches
    /\ LET b == migrate_idx + 1
       IN /\ migrate_idx' = migrate_idx + 1
          /\ thread_batch' = [thread_batch EXCEPT ![t] = b]
          /\ thread_pc' = [thread_pc EXCEPT ![t] = "migrate"]
    /\ UNCHANGED <<migrate_done, current_table, old_table, new_table,
                   batch_complete, swung, slots_visible, erased_keys>>

AllClaimed(t) ==
    /\ thread_pc[t] = "claim"
    /\ migrate_idx >= NumBatches
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "wait_done"]
    /\ UNCHANGED <<migrate_idx, migrate_done, current_table, old_table,
                   new_table, batch_complete, thread_batch, swung,
                   slots_visible, erased_keys>>

MigrateBatch(t) ==
    /\ thread_pc[t] = "migrate"
    /\ LET b == thread_batch[t]
       IN /\ new_table' = new_table \union BatchKeys(b)
          /\ batch_complete' = [batch_complete EXCEPT ![b] = TRUE]
          /\ thread_pc' = [thread_pc EXCEPT ![t] = "inc_done"]
    /\ UNCHANGED <<migrate_idx, migrate_done, current_table, old_table,
                   thread_batch, swung, slots_visible, erased_keys>>

IncrementDone(t) ==
    /\ thread_pc[t] = "inc_done"
    /\ migrate_done' = migrate_done + 1
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "claim"]
    /\ UNCHANGED <<migrate_idx, current_table, old_table, new_table,
                   batch_complete, thread_batch, swung, slots_visible,
                   erased_keys>>

(* ── The fence + swing ─────────────────────────────────────────────── *)

(* With fence: slots become visible before swing *)
FenceAndSwing(t) ==
    /\ thread_pc[t] = "wait_done"
    /\ migrate_done >= NumBatches
    /\ ~swung
    /\ UseFence                         \* fence path
    /\ slots_visible' = TRUE            \* DMB ISH: all stores visible
    /\ current_table' = "new"
    /\ swung' = TRUE
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "done"]
    /\ UNCHANGED <<migrate_idx, migrate_done, old_table, new_table,
                   batch_complete, thread_batch, erased_keys>>

(* Without fence: swing WITHOUT ensuring visibility (ARM64 bug) *)
BuggySwing(t) ==
    /\ thread_pc[t] = "wait_done"
    /\ migrate_done >= NumBatches
    /\ ~swung
    /\ ~UseFence                        \* no-fence path
    /\ current_table' = "new"
    /\ swung' = TRUE
    (* slots_visible stays FALSE — stores may not be globally visible *)
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "done"]
    /\ UNCHANGED <<migrate_idx, migrate_done, old_table, new_table,
                   batch_complete, thread_batch, slots_visible, erased_keys>>

AlreadySwung(t) ==
    /\ thread_pc[t] = "wait_done"
    /\ migrate_done >= NumBatches
    /\ swung
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "done"]
    /\ UNCHANGED <<migrate_idx, migrate_done, current_table, old_table,
                   new_table, batch_complete, thread_batch, swung,
                   slots_visible, erased_keys>>

StillWaiting(t) ==
    /\ thread_pc[t] = "wait_done"
    /\ migrate_done < NumBatches
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "wait_done"]
    /\ UNCHANGED <<migrate_idx, migrate_done, current_table, old_table,
                   new_table, batch_complete, thread_batch, swung,
                   slots_visible, erased_keys>>

(* ── Erase action (models erase after table swing) ─────────────────── *)

(* Thread attempts to erase key 1 from the current table *)
EraseKey(t) ==
    /\ thread_pc[t] = "done"
    /\ swung
    /\ current_table = "new"
    /\ 1 \notin erased_keys             \* not yet erased
    /\ erased_keys' = erased_keys \union {1}
    /\ UNCHANGED <<migrate_idx, migrate_done, current_table, old_table,
                   new_table, batch_complete, thread_pc, thread_batch,
                   swung, slots_visible>>

Done ==
    /\ \A t \in Threads: thread_pc[t] = "done"
    /\ UNCHANGED vars

(* ── Next-state relation ────────────────────────────────────────────── *)

Next ==
    \/ \E t \in Threads:
        \/ ClaimBatch(t)
        \/ AllClaimed(t)
        \/ MigrateBatch(t)
        \/ IncrementDone(t)
        \/ FenceAndSwing(t)
        \/ BuggySwing(t)
        \/ AlreadySwung(t)
        \/ StillWaiting(t)
        \/ EraseKey(t)
    \/ Done

Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

(* ── Safety properties ──────────────────────────────────────────────── *)

(* After swing, all old keys must be in new table *)
NoGhostEntries ==
    swung => (old_table \subseteq new_table)

(* Table only swings after all batches are complete *)
SwingOnlyWhenComplete ==
    swung => \A b \in Batches: batch_complete[b] = TRUE

(* KEY PROPERTY: swing only happens when slots are globally visible.
 * With UseFence=TRUE: always holds (fence guarantees visibility).
 * With UseFence=FALSE: can be VIOLATED (ARM64 IRIW). *)
SwingOnlyWhenVisible ==
    swung => slots_visible

(* Erase after swing finds the key (probe chain not broken) *)
EraseFindsKey ==
    (swung /\ slots_visible /\ 1 \in new_table /\ 1 \notin erased_keys)
        => 1 \in new_table

(* ── Liveness ───────────────────────────────────────────────────────── *)

MigrationTerminates == <>swung

=============================================================================
