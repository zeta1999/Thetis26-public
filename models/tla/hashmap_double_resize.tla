--------------------------- MODULE hashmap_double_resize ---------------------------
(*
 * TLA+ model: Concurrent double-resize for dense_hashmap_v5/v6.
 *
 * Scenario: Two threads trigger force_resize() concurrently.
 * Only one should win the CAS to allocate next_table. The loser
 * must detect this and help migrate instead.
 *
 * Actors:
 *   - Inserter: inserts one key, may trigger resize on probe_limit
 *   - Resizer1: tries to allocate next_table + migrate
 *   - Resizer2: tries to allocate next_table + migrate (concurrent)
 *
 * The model verifies:
 *   1. Only one new table is allocated per resize (no double-allocation)
 *   2. All keys survive the migration (KeySafety)
 *   3. The loser helps migrate instead of allocating a second table
 *
 * Constants: NumSlots (table capacity, 4 for tractable state space)
 *)

EXTENDS Integers, FiniteSets

CONSTANTS NumSlots

VARIABLES
    table,              \* Current table: slot states
    new_table,          \* Next table (resize target)
    phase,              \* "normal", "migrating", "swapped"
    next_table_set,     \* Whether next_table has been CAS-allocated
    migrate_idx,        \* Migration progress (0..NumSlots)
    \* Resizer1 state
    r1_state,           \* "idle", "try_alloc", "migrating", "done"
    \* Resizer2 state
    r2_state,           \* "idle", "try_alloc", "migrating", "done"
    \* Inserter state
    inserter_state,     \* "idle", "probing", "done"
    inserter_slot,      \* Which slot the inserter chose
    inserted_key,       \* Whether a key was inserted
    key_in_new,         \* Whether the key is in the new table
    \* Safety tracking
    alloc_count         \* How many times next_table was allocated

vars == <<table, new_table, phase, next_table_set, migrate_idx,
          r1_state, r2_state, inserter_state, inserter_slot,
          inserted_key, key_in_new, alloc_count>>

Slots == 0..(NumSlots - 1)

Init ==
    /\ table = [s \in Slots |-> "empty"]
    /\ new_table = [s \in Slots |-> "empty"]
    /\ phase = "normal"
    /\ next_table_set = FALSE
    /\ migrate_idx = 0
    /\ r1_state = "idle"
    /\ r2_state = "idle"
    /\ inserter_state = "idle"
    /\ inserter_slot = 0
    /\ inserted_key = FALSE
    /\ key_in_new = FALSE
    /\ alloc_count = 0

\* ── Inserter ─────────────────────────────────────────────────────

DoProbe ==
    /\ inserter_state = "idle"
    /\ \E s \in Slots:
        /\ table[s] = "empty"
        /\ inserter_state' = "probing"
        /\ inserter_slot' = s
        /\ UNCHANGED <<table, new_table, phase, next_table_set, migrate_idx,
                       r1_state, r2_state, inserted_key, key_in_new, alloc_count>>

\* Insert with self-migration check (v6 approach)
DoCASInsert_Normal ==
    /\ inserter_state = "probing"
    /\ table[inserter_slot] = "empty"
    /\ phase = "normal"
    /\ table' = [table EXCEPT ![inserter_slot] = "ready"]
    /\ inserted_key' = TRUE
    /\ inserter_state' = "done"
    /\ UNCHANGED <<new_table, phase, next_table_set, migrate_idx,
                   r1_state, r2_state, inserter_slot, key_in_new, alloc_count>>

DoCASInsert_WithSelfMigration ==
    /\ inserter_state = "probing"
    /\ table[inserter_slot] = "empty"
    /\ phase = "migrating"
    \* Atomically: insert + self-migrate
    /\ table' = [table EXCEPT ![inserter_slot] = "migrated"]
    /\ \E ns \in Slots:
        /\ new_table[ns] = "empty"
        /\ new_table' = [new_table EXCEPT ![ns] = "ready"]
    /\ inserted_key' = TRUE
    /\ key_in_new' = TRUE
    /\ inserter_state' = "done"
    /\ UNCHANGED <<phase, next_table_set, migrate_idx,
                   r1_state, r2_state, inserter_slot, alloc_count>>

DoCASFail ==
    /\ inserter_state = "probing"
    /\ table[inserter_slot] # "empty"
    /\ inserter_state' = "done"
    /\ UNCHANGED <<table, new_table, phase, next_table_set, migrate_idx,
                   r1_state, r2_state, inserter_slot, inserted_key,
                   key_in_new, alloc_count>>

\* ── Resizer (parameterized, used for both R1 and R2) ────────────

\* Try to CAS-allocate next_table (force_resize)
\* Only one wins — the other sees next_table_set = TRUE
DoTryAlloc(r_state, r_state_var) ==
    /\ r_state = "try_alloc"
    /\ IF next_table_set = FALSE
       THEN \* CAS succeeds: we allocated next_table
            /\ next_table_set' = TRUE
            /\ phase' = "migrating"
            /\ migrate_idx' = 0
            /\ alloc_count' = alloc_count + 1
            /\ r_state_var' = "migrating"
            /\ UNCHANGED <<table, new_table>>
       ELSE \* CAS fails: someone else allocated. Help migrate.
            /\ r_state_var' = "migrating"
            /\ UNCHANGED <<table, new_table, phase, next_table_set,
                           migrate_idx, alloc_count>>

\* Workaround: TLA+ doesn't have parameterized primed variables easily,
\* so we define separate actions for R1 and R2.

R1TryAlloc ==
    /\ DoTryAlloc(r1_state, r1_state)
    /\ UNCHANGED <<r2_state, inserter_state, inserter_slot,
                   inserted_key, key_in_new>>

R2TryAlloc ==
    /\ DoTryAlloc(r2_state, r2_state)
    /\ UNCHANGED <<r1_state, inserter_state, inserter_slot,
                   inserted_key, key_in_new>>

\* Actually, TLA+ can't take variable references. Let me rewrite properly.

R1TryAlloc_Wins ==
    /\ r1_state = "try_alloc"
    /\ next_table_set = FALSE
    /\ next_table_set' = TRUE
    /\ phase' = "migrating"
    /\ migrate_idx' = 0
    /\ alloc_count' = alloc_count + 1
    /\ r1_state' = "migrating"
    /\ UNCHANGED <<table, new_table, r2_state, inserter_state,
                   inserter_slot, inserted_key, key_in_new>>

R1TryAlloc_Loses ==
    /\ r1_state = "try_alloc"
    /\ next_table_set = TRUE
    /\ r1_state' = "migrating"
    /\ UNCHANGED <<table, new_table, phase, next_table_set, migrate_idx,
                   r2_state, inserter_state, inserter_slot,
                   inserted_key, key_in_new, alloc_count>>

R2TryAlloc_Wins ==
    /\ r2_state = "try_alloc"
    /\ next_table_set = FALSE
    /\ next_table_set' = TRUE
    /\ phase' = "migrating"
    /\ migrate_idx' = 0
    /\ alloc_count' = alloc_count + 1
    /\ r2_state' = "migrating"
    /\ UNCHANGED <<table, new_table, r1_state, inserter_state,
                   inserter_slot, inserted_key, key_in_new>>

R2TryAlloc_Loses ==
    /\ r2_state = "try_alloc"
    /\ next_table_set = TRUE
    /\ r2_state' = "migrating"
    /\ UNCHANGED <<table, new_table, phase, next_table_set, migrate_idx,
                   r1_state, inserter_state, inserter_slot,
                   inserted_key, key_in_new, alloc_count>>

\* Migrate one slot (shared action: any migrating resizer can do this)
DoMigrateSlot ==
    /\ phase = "migrating"
    /\ migrate_idx < NumSlots
    /\ \/ r1_state = "migrating"
       \/ r2_state = "migrating"
    /\ LET s == migrate_idx IN
       IF table[s] = "ready"
       THEN \* Ready slot: migrate to new table
            /\ table' = [table EXCEPT ![s] = "migrated"]
            /\ \E ns \in Slots:
                /\ new_table[ns] = "empty"
                /\ new_table' = [new_table EXCEPT ![ns] = "ready"]
                /\ key_in_new' = TRUE
            /\ migrate_idx' = migrate_idx + 1
            /\ UNCHANGED <<phase, next_table_set, r1_state, r2_state,
                           inserter_state, inserter_slot, inserted_key,
                           alloc_count>>
       ELSE \* Empty, erased, or already migrated: skip
            /\ migrate_idx' = migrate_idx + 1
            /\ UNCHANGED <<table, new_table, phase, next_table_set,
                           r1_state, r2_state, inserter_state,
                           inserter_slot, inserted_key, key_in_new,
                           alloc_count>>

\* Swap table (when all slots migrated)
DoSwapTable ==
    /\ phase = "migrating"
    /\ migrate_idx >= NumSlots
    /\ phase' = "swapped"
    \* Both resizers are done
    /\ r1_state' = IF r1_state = "migrating" THEN "done" ELSE r1_state
    /\ r2_state' = IF r2_state = "migrating" THEN "done" ELSE r2_state
    /\ UNCHANGED <<table, new_table, next_table_set, migrate_idx,
                   inserter_state, inserter_slot, inserted_key,
                   key_in_new, alloc_count>>

\* Start resize (transition from idle to try_alloc)
R1StartResize ==
    /\ r1_state = "idle"
    /\ r1_state' = "try_alloc"
    /\ UNCHANGED <<table, new_table, phase, next_table_set, migrate_idx,
                   r2_state, inserter_state, inserter_slot,
                   inserted_key, key_in_new, alloc_count>>

R2StartResize ==
    /\ r2_state = "idle"
    /\ r2_state' = "try_alloc"
    /\ UNCHANGED <<table, new_table, phase, next_table_set, migrate_idx,
                   r1_state, inserter_state, inserter_slot,
                   inserted_key, key_in_new, alloc_count>>

\* ── Termination ──────────────────────────────────────────────────

Done ==
    /\ phase = "swapped"
    /\ UNCHANGED vars

\* ── Spec ─────────────────────────────────────────────────────────

Next ==
    \/ DoProbe
    \/ DoCASInsert_Normal
    \/ DoCASInsert_WithSelfMigration
    \/ DoCASFail
    \/ R1StartResize
    \/ R2StartResize
    \/ R1TryAlloc_Wins
    \/ R1TryAlloc_Loses
    \/ R2TryAlloc_Wins
    \/ R2TryAlloc_Loses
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
    /\ r1_state \in {"idle", "try_alloc", "migrating", "done"}
    /\ r2_state \in {"idle", "try_alloc", "migrating", "done"}
    /\ inserter_state \in {"idle", "probing", "done"}
    /\ inserter_slot \in Slots
    /\ alloc_count \in 0..2

\* Only one table allocation per resize.
\* Two concurrent force_resize() calls must NOT both succeed.
SingleAllocation ==
    alloc_count <= 1

\* After swap + insert done: if key was inserted, it's in new table.
KeySafety ==
    (phase = "swapped" /\ inserter_state = "done" /\ inserted_key = TRUE)
        => key_in_new = TRUE

=============================================================================
