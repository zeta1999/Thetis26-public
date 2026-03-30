------------------------ MODULE hashmap_migrate_done ------------------------
(*
 * TLA+ model: Hashmap migration completion tracking (BUG-13 fix).
 *
 * Models the race between help_migrate() table swing and concurrent
 * insert/erase during migration of dense_hashmap_v6.
 *
 * BUG-13: help_migrate() swung current_table_ when migrate_idx >= capacity
 * (all batches CLAIMED), not when all work was COMPLETED. On ARM64, a thread
 * could claim the last batch but not yet finish migrating its slots. Another
 * thread sees migrate_idx >= capacity, swings the table, and operations on
 * the new table miss not-yet-migrated entries.
 *
 * Fix: Track migrate_done (completed slots) separately from migrate_idx
 * (claimed slots). Only swing when migrate_done >= capacity.
 *
 * Safety:
 *   NoGhostEntries  -- after table swing, every key in old table is in new table
 *   SwingOnlyWhenComplete -- table swings only after all batches complete
 *
 * Liveness:
 *   MigrationTerminates -- migration eventually completes
 *)

EXTENDS Integers, FiniteSets, Sequences

CONSTANTS
    NumThreads,     \* Number of concurrent threads
    NumBatches,     \* Number of migration batches (capacity / batch_size)
    NumKeys         \* Number of keys to track (subset of total)

VARIABLES
    migrate_idx,    \* Next batch index to claim (atomic counter)
    migrate_done,   \* Number of slots fully migrated (atomic counter)
    current_table,  \* Which table is "current": "old" or "new"
    old_table,      \* Set of keys in old table
    new_table,      \* Set of keys in new table
    batch_owner,    \* batch_owner[b] = thread that claimed batch b, or 0
    batch_complete, \* batch_complete[b] = TRUE if batch b is fully migrated
    thread_pc,      \* thread_pc[t]: program counter for thread t
    thread_batch,   \* thread_batch[t]: current batch being processed
    swung           \* Has the table been swung?

vars == <<migrate_idx, migrate_done, current_table, old_table, new_table,
          batch_owner, batch_complete, thread_pc, thread_batch, swung>>

Threads == 1..NumThreads
Batches == 1..NumBatches

(* Each batch "contains" some keys. For simplicity, batch b has key b. *)
BatchKeys(b) == {b}

Init ==
    /\ migrate_idx = 0
    /\ migrate_done = 0
    /\ current_table = "old"
    /\ old_table = 1..NumKeys      \* All keys start in old table
    /\ new_table = {}               \* New table is empty
    /\ batch_owner = [b \in Batches |-> 0]
    /\ batch_complete = [b \in Batches |-> FALSE]
    /\ thread_pc = [t \in Threads |-> "claim"]
    /\ thread_batch = [t \in Threads |-> 0]
    /\ swung = FALSE

(* ── Thread actions ─────────────────────────────────────────────────── *)

(* Step 1: Claim a batch via fetch_add on migrate_idx *)
ClaimBatch(t) ==
    /\ thread_pc[t] = "claim"
    /\ migrate_idx < NumBatches
    /\ LET b == migrate_idx + 1
       IN /\ migrate_idx' = migrate_idx + 1
          /\ batch_owner' = [batch_owner EXCEPT ![b] = t]
          /\ thread_batch' = [thread_batch EXCEPT ![t] = b]
          /\ thread_pc' = [thread_pc EXCEPT ![t] = "migrate"]
    /\ UNCHANGED <<migrate_done, current_table, old_table, new_table,
                   batch_complete, swung>>

(* All batches claimed — thread moves to check phase *)
AllClaimed(t) ==
    /\ thread_pc[t] = "claim"
    /\ migrate_idx >= NumBatches
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "wait_done"]
    /\ UNCHANGED <<migrate_idx, migrate_done, current_table, old_table,
                   new_table, batch_owner, batch_complete, thread_batch, swung>>

(* Step 2: Migrate batch — move keys from old to new table *)
MigrateBatch(t) ==
    /\ thread_pc[t] = "migrate"
    /\ LET b == thread_batch[t]
           keys == BatchKeys(b)
       IN /\ new_table' = new_table \union keys
          /\ batch_complete' = [batch_complete EXCEPT ![b] = TRUE]
          /\ thread_pc' = [thread_pc EXCEPT ![t] = "inc_done"]
    /\ UNCHANGED <<migrate_idx, migrate_done, current_table, old_table,
                   batch_owner, thread_batch, swung>>

(* Step 3: Increment migrate_done after batch work completes *)
IncrementDone(t) ==
    /\ thread_pc[t] = "inc_done"
    /\ migrate_done' = migrate_done + 1
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "claim"]  \* Go claim next batch
    /\ UNCHANGED <<migrate_idx, current_table, old_table, new_table,
                   batch_owner, batch_complete, thread_batch, swung>>

(* Step 4: Wait for migrate_done >= NumBatches, then try to swing *)
WaitAndSwing(t) ==
    /\ thread_pc[t] = "wait_done"
    /\ migrate_done >= NumBatches
    /\ ~swung
    /\ current_table' = "new"
    /\ swung' = TRUE
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "done"]
    /\ UNCHANGED <<migrate_idx, migrate_done, old_table, new_table,
                   batch_owner, batch_complete, thread_batch>>

(* Thread that sees table already swung *)
AlreadySwung(t) ==
    /\ thread_pc[t] = "wait_done"
    /\ migrate_done >= NumBatches
    /\ swung
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "done"]
    /\ UNCHANGED <<migrate_idx, migrate_done, current_table, old_table,
                   new_table, batch_owner, batch_complete, thread_batch, swung>>

(* Still waiting — migrate_done < NumBatches *)
StillWaiting(t) ==
    /\ thread_pc[t] = "wait_done"
    /\ migrate_done < NumBatches
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "wait_done"]  \* spin
    /\ UNCHANGED <<migrate_idx, migrate_done, current_table, old_table,
                   new_table, batch_owner, batch_complete, thread_batch, swung>>

(* ── BUGGY version: swing based on migrate_idx (claimed) ───────────── *)
(* Uncomment to reproduce the bug:
BuggySwing(t) ==
    /\ thread_pc[t] = "wait_done"
    /\ migrate_idx >= NumBatches     \* <-- BUGGY: checks claimed, not completed
    /\ ~swung
    /\ current_table' = "new"
    /\ swung' = TRUE
    /\ thread_pc' = [thread_pc EXCEPT ![t] = "done"]
    /\ UNCHANGED <<migrate_idx, migrate_done, old_table, new_table,
                   batch_owner, batch_complete, thread_batch>>
*)

(* All threads finished — stutter to prevent false deadlock report *)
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
        \/ WaitAndSwing(t)
        \/ AlreadySwung(t)
        \/ StillWaiting(t)
    \/ Done

Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

(* ── Safety properties ──────────────────────────────────────────────── *)

(* After the table is swung, all keys must be in the new table *)
NoGhostEntries ==
    swung => (old_table \subseteq new_table)

(* Table only swings after ALL batches are complete *)
SwingOnlyWhenComplete ==
    swung => \A b \in Batches: batch_complete[b] = TRUE

(* migrate_done never exceeds actual completed work *)
DoneNeverExceedsWork ==
    migrate_done <= Cardinality({b \in Batches: batch_complete[b]})

(* ── Liveness ───────────────────────────────────────────────────────── *)

(* Migration eventually completes and table is swung *)
MigrationTerminates == <>swung

(* ── Model checking configuration ──────────────────────────────────── *)
(* Suggested parameters:
 *   NumThreads = 3, NumBatches = 4, NumKeys = 4
 *   Check: NoGhostEntries, SwingOnlyWhenComplete, MigrationTerminates
 *
 * Expected: PASS with the fix (migrate_done check).
 *           FAIL NoGhostEntries with BuggySwing (migrate_idx check).
 *)

=============================================================================
