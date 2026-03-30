--------------------------- MODULE hashmap_cascade ---------------------------
(*
 * TLA+ model: Cascading resize key loss bug (v5) and self-migration fix (v6).
 *
 * Bug (v5): When a thread inserts into a slot that migration already
 * processed as "empty," the entry is never migrated to the new table.
 * When current_table swaps, the key is lost.
 *
 * Fix (v6): The insert operation atomically checks next_table after CAS.
 * If migration is active, it self-migrates: marks slot as migrated and
 * re-inserts into the new table. This is part of insert(), not a separate
 * step — the thread can't be preempted between CAS and self-migration check.
 *
 * Model: 2 threads (inserter + resizer), 4-slot table with next_table.
 *   - UseSelfMigration: TRUE = v6 fix, FALSE = v5 bug.
 *
 * Property: KeySafety — after table swap + insert done, key is in new table.
 *)

EXTENDS Integers, FiniteSets

CONSTANTS NumSlots, UseSelfMigration

VARIABLES
    table,          \* Old table: slot states
    new_table,      \* New table (after resize): slot states
    phase,          \* "normal", "migrating", "swapped"
    migrate_idx,    \* Next slot to migrate (0..NumSlots)
    inserter_state, \* "idle", "probing", "done"
    inserter_slot,  \* Which slot the inserter chose
    inserted_key,   \* Whether a key was successfully inserted
    key_in_new      \* Whether the key ended up in the new table

vars == <<table, new_table, phase, migrate_idx,
          inserter_state, inserter_slot, inserted_key, key_in_new>>

Slots == 0..(NumSlots - 1)

Init ==
    /\ table = [s \in Slots |-> "empty"]
    /\ new_table = [s \in Slots |-> "empty"]
    /\ phase = "normal"
    /\ migrate_idx = 0
    /\ inserter_state = "idle"
    /\ inserter_slot = 0
    /\ inserted_key = FALSE
    /\ key_in_new = FALSE

\* ── Inserter ─────────────────────────────────────────────────────

\* Probe: find an empty slot
DoProbe ==
    /\ inserter_state = "idle"
    /\ \E s \in Slots:
        /\ table[s] = "empty"
        /\ inserter_state' = "probing"
        /\ inserter_slot' = s
        /\ UNCHANGED <<table, new_table, phase, migrate_idx, inserted_key, key_in_new>>

\* V5 insert: CAS empty→ready, NO self-migration check.
\* If migration already passed this slot, the entry is orphaned.
DoCASInsert_V5 ==
    /\ UseSelfMigration = FALSE
    /\ inserter_state = "probing"
    /\ table[inserter_slot] = "empty"
    /\ table' = [table EXCEPT ![inserter_slot] = "ready"]
    /\ inserted_key' = TRUE
    /\ inserter_state' = "done"
    /\ UNCHANGED <<new_table, phase, migrate_idx, inserter_slot, key_in_new>>

\* V6 insert: CAS empty→ready, THEN atomically check next_table.
\* If migration is active, self-migrate: mark migrated + insert into new table.
DoCASInsert_V6_NoMigration ==
    /\ UseSelfMigration = TRUE
    /\ inserter_state = "probing"
    /\ table[inserter_slot] = "empty"
    /\ phase = "normal"                  \* No migration active
    /\ table' = [table EXCEPT ![inserter_slot] = "ready"]
    /\ inserted_key' = TRUE
    /\ inserter_state' = "done"
    /\ UNCHANGED <<new_table, phase, migrate_idx, inserter_slot, key_in_new>>

DoCASInsert_V6_WithSelfMigration ==
    /\ UseSelfMigration = TRUE
    /\ inserter_state = "probing"
    /\ table[inserter_slot] = "empty"
    /\ phase = "migrating"               \* Migration active!
    \* Atomically: insert + self-migrate
    /\ table' = [table EXCEPT ![inserter_slot] = "migrated"]
    /\ \E ns \in Slots:
        /\ new_table[ns] = "empty"
        /\ new_table' = [new_table EXCEPT ![ns] = "ready"]
    /\ inserted_key' = TRUE
    /\ key_in_new' = TRUE
    /\ inserter_state' = "done"
    /\ UNCHANGED <<phase, migrate_idx, inserter_slot>>

\* CAS fails (slot no longer empty — taken or migrated by someone else)
DoCASFail ==
    /\ inserter_state = "probing"
    /\ table[inserter_slot] # "empty"
    /\ inserter_state' = "done"
    /\ UNCHANGED <<table, new_table, phase, migrate_idx, inserter_slot,
                   inserted_key, key_in_new>>

\* ── Resizer ──────────────────────────────────────────────────────

DoStartResize ==
    /\ phase = "normal"
    /\ phase' = "migrating"
    /\ migrate_idx' = 0
    /\ UNCHANGED <<table, new_table, inserter_state, inserter_slot,
                   inserted_key, key_in_new>>

DoMigrateSlot ==
    /\ phase = "migrating"
    /\ migrate_idx < NumSlots
    /\ LET s == migrate_idx IN
       IF table[s] = "ready"
       THEN \* Ready slot: migrate to new table
            /\ table' = [table EXCEPT ![s] = "migrated"]
            /\ \E ns \in Slots:
                /\ new_table[ns] = "empty"
                /\ new_table' = [new_table EXCEPT ![ns] = "ready"]
                /\ key_in_new' = TRUE
            /\ migrate_idx' = migrate_idx + 1
            /\ UNCHANGED <<phase, inserter_state, inserter_slot, inserted_key>>
       ELSE \* Empty, erased, or already migrated: skip
            /\ migrate_idx' = migrate_idx + 1
            /\ UNCHANGED <<table, new_table, phase, inserter_state,
                           inserter_slot, inserted_key, key_in_new>>

DoSwapTable ==
    /\ phase = "migrating"
    /\ migrate_idx >= NumSlots
    /\ phase' = "swapped"
    /\ UNCHANGED <<table, new_table, migrate_idx, inserter_state,
                   inserter_slot, inserted_key, key_in_new>>

\* ── Termination ──────────────────────────────────────────────────

\* Stuttering step: table has been swapped, nothing left to do.
\* Covers: inserter "done" + swapped, OR inserter "probing" an empty
\* slot in the old table after swap (V6 has no action for this — in real
\* code the insert would restart on the new table, but we only model
\* one attempt). Without this, TLC flags terminal states as deadlocks.
Done ==
    /\ phase = "swapped"
    /\ UNCHANGED vars

\* ── Spec ─────────────────────────────────────────────────────────

Next ==
    \/ DoProbe
    \/ DoCASInsert_V5
    \/ DoCASInsert_V6_NoMigration
    \/ DoCASInsert_V6_WithSelfMigration
    \/ DoCASFail
    \/ DoStartResize
    \/ DoMigrateSlot
    \/ DoSwapTable
    \/ Done

Spec == Init /\ [][Next]_vars

\* ── Properties ───────────────────────────────────────────────────

TypeInvariant ==
    /\ \A s \in Slots: table[s] \in {"empty", "ready", "migrated"}
    /\ \A s \in Slots: new_table[s] \in {"empty", "ready"}
    /\ phase \in {"normal", "migrating", "swapped"}
    /\ migrate_idx \in 0..NumSlots
    /\ inserter_state \in {"idle", "probing", "done"}
    /\ inserter_slot \in Slots

\* After the table has swapped AND the inserter is done:
\* if a key was inserted, it MUST be in the new table.
\* V5 violates this (key orphaned in old table).
\* V6 satisfies this (self-migration ensures key reaches new table).
KeySafety ==
    (phase = "swapped" /\ inserter_state = "done" /\ inserted_key = TRUE)
        => key_in_new = TRUE

=============================================================================
