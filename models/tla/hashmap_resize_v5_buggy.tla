--------------------------- MODULE hashmap_resize --------------------------
(*
 * Models the v5 interaction between insert, erase, and resize.
 * Verifies that no deadlock state exists where erase spins on help_migrate
 * when no migration is active.
 *
 * Phase 4 (BUG-3): The stall scenario:
 *   1. Table fills with ready + erased slots
 *   2. A resize starts → marks some slots as "migrated"
 *   3. Resize completes → sets next_table back to "none"
 *   4. Erase encounters a migrated slot → calls help_migrate
 *   5. help_migrate sees next_table == "none" → infinite spin
 *
 * Key modeling: BeginResize marks slots migrated, FinishResize clears
 * next_table but does NOT clear migrated markers. This leaves "orphan"
 * migrated slots that cause the erase stall.
 *)

EXTENDS Integers, FiniteSets, TLC

CONSTANTS
    NumSlots,           \* Table capacity (small: 8)
    MaxProbe,           \* Probe limit
    MaxLoadPct          \* Resize threshold (70)

VARIABLES
    table,              \* table[slot] ∈ {"empty", "ready", "erased", "migrated"}
    count,              \* Number of ready slots
    next_table,         \* "none" | "allocated" — represents migration state
    migrate_idx,        \* Next slot to migrate (0..NumSlots)
    pc                  \* Single thread's PC (sequential model)

vars == <<table, count, next_table, migrate_idx, pc>>

Slots == 0..(NumSlots - 1)

\* ── Init ────────────────────────────────────────────────────────────────

Init ==
    /\ table = [s \in Slots |-> "empty"]
    /\ count = 0
    /\ next_table = "none"
    /\ migrate_idx = 0
    /\ pc = "choose"

\* ── Helpers ─────────────────────────────────────────────────────────────

LoadExceedsThreshold == count * 100 >= NumSlots * MaxLoadPct

\* ── Insert ──────────────────────────────────────────────────────────────

\* Try to find an empty slot
CanInsert == \E s \in Slots: table[s] = "empty"

DoInsert ==
    /\ pc = "choose"
    /\ CanInsert
    /\ ~LoadExceedsThreshold
    /\ \E s \in Slots:
        /\ table[s] = "empty"
        /\ table' = [table EXCEPT ![s] = "ready"]
        /\ count' = count + 1
    /\ pc' = "choose"
    /\ UNCHANGED <<next_table, migrate_idx>>

\* Insert fails → maybe_resize
InsertFails ==
    /\ pc = "choose"
    /\ \/ ~CanInsert                     \* No empty slot in probe range
       \/ LoadExceedsThreshold           \* Load factor too high
    /\ pc' = "try_resize"
    /\ UNCHANGED <<table, count, next_table, migrate_idx>>

\* ── Erase ───────────────────────────────────────────────────────────────

DoErase ==
    /\ pc = "choose"
    /\ \E s \in Slots:
        /\ table[s] = "ready"
        /\ table' = [table EXCEPT ![s] = "erased"]
        /\ count' = count - 1
    /\ pc' = "choose"
    /\ UNCHANGED <<next_table, migrate_idx>>

\* Erase encounters migrated slot → calls help_migrate
EraseHitsMigrated ==
    /\ pc = "choose"
    /\ \E s \in Slots: table[s] = "migrated"
    /\ pc' = "help_migrate"
    /\ UNCHANGED <<table, count, next_table, migrate_idx>>

\* ── Resize ──────────────────────────────────────────────────────────────

TryResize ==
    /\ pc = "try_resize"
    /\ IF LoadExceedsThreshold
       THEN /\ next_table' = "allocated"
            /\ pc' = "migrating"
       ELSE /\ pc' = "choose"            \* Resize rejected — load under threshold
            /\ UNCHANGED next_table
    /\ UNCHANGED <<table, count, migrate_idx>>

\* ── Migration: mark ready/erased slots as migrated ──────────────────────

DoMigrate ==
    /\ pc = "migrating"
    /\ next_table = "allocated"
    /\ migrate_idx < NumSlots
    /\ LET s == migrate_idx IN
       IF table[s] \in {"ready", "erased"}
       THEN /\ table' = [table EXCEPT ![s] = "migrated"]
            /\ IF table[s] = "ready"
               THEN count' = count - 1    \* Moved to new table
               ELSE UNCHANGED count
       ELSE UNCHANGED <<table, count>>
    /\ migrate_idx' = migrate_idx + 1
    /\ UNCHANGED <<next_table, pc>>

\* Finish migration: clear next_table but migrated markers stay!
FinishMigrate ==
    /\ pc = "migrating"
    /\ next_table = "allocated"
    /\ migrate_idx >= NumSlots
    /\ next_table' = "none"              \* BUG-3: migrated slots remain!
    /\ migrate_idx' = 0
    /\ pc' = "choose"
    /\ UNCHANGED <<table, count>>

\* ── Help migrate ────────────────────────────────────────────────────────

HelpMigrate ==
    /\ pc = "help_migrate"
    /\ IF next_table = "allocated"
       THEN /\ pc' = "choose"            \* Migration active — help succeeds
            /\ UNCHANGED <<table, count, next_table, migrate_idx>>
       ELSE /\ pc' = "help_migrate"      \* BUG-3: no migration active → spin!
            /\ UNCHANGED <<table, count, next_table, migrate_idx>>

\* ── Next ────────────────────────────────────────────────────────────────

Next ==
    \/ DoInsert
    \/ InsertFails
    \/ DoErase
    \/ EraseHitsMigrated
    \/ TryResize
    \/ DoMigrate
    \/ FinishMigrate
    \/ HelpMigrate

Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

\* ── Properties ──────────────────────────────────────────────────────────

\* No deadlock: it's always possible to do something
NoDeadlock == ENABLED(Next)

\* Liveness: the system always returns to "choose" (no infinite spin)
AlwaysProgress == [](pc /= "choose" => <>(pc = "choose"))

TypeInvariant ==
    /\ \A s \in Slots: table[s] \in {"empty", "ready", "erased", "migrated"}
    /\ count \in 0..NumSlots
    /\ next_table \in {"none", "allocated"}
    /\ pc \in {"choose", "try_resize", "help_migrate", "migrating"}

=============================================================================
