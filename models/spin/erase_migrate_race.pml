/*
 * SPIN model: BUG-13 erase-during-migration race (Races 2 & 3).
 *
 * Models the interplay between erase() and concurrent migration at the
 * slot level.  Verifies that the erase retry logic (re-check next_table
 * after not_found) prevents ghost entries.
 *
 * The seq_cst fence (Fix 3) is modeled by requiring that after migration
 * sets `done = true`, all slot stores are globally visible (sequential
 * consistency — SPIN's default semantics).
 *
 * Run with fairness for liveness:
 *   spin -a erase_migrate_race.pml
 *   gcc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a -f  (with fairness)
 *
 * Three threads:
 *   T0: migrator  — migrates slot containing key K from old to new table
 *   T1: eraser    — erases key K
 *   T2: swinger   — swings current_table after migration completes
 *
 * Run:
 *   spin -a erase_migrate_race.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a
 */

/* --- Slot states -------------------------------------------------------- */
#define EMPTY     0
#define VALID     1
#define ERASED    2
#define MIGRATED  3

/* --- Table state -------------------------------------------------------- */
byte old_slot  = VALID;     /* old table has key K */
byte new_slot  = EMPTY;     /* new table starts empty */
bool next_table = false;    /* old_table->next_table set? */
bool migrate_done = false;  /* migration completed? */
bool table_swung = false;   /* current_table_ == new? */
byte current = 0;           /* 0 = old, 1 = new */

/* --- Result tracking ---------------------------------------------------- */
bool erase_ok = false;      /* erase succeeded? */
bool eraser_done = false;

/* --- Migrator: migrate key K from old to new table ---------------------- */
active proctype migrator() {
    /* Step 1: set next_table (resize trigger) */
    next_table = true;

    /* Step 2: CAS old_slot from VALID to MIGRATED */
    atomic {
        if
        :: old_slot == VALID ->
            old_slot = MIGRATED;
            /* Step 3: insert key into new table */
            new_slot = VALID
        :: else ->
            /* Eraser got here first — slot already erased */
            skip
        fi
    };

    /* Step 4: mark migration done (models migrate_done.fetch_add + fence) */
    migrate_done = true
}

/* --- Swinger: swing current_table after migration ----------------------- */
active proctype swinger() {
    /* Wait for migration to complete (models the spin-wait + seq_cst fence) */
    do
    :: migrate_done -> break
    :: else -> skip
    od;

    /* Swing table pointer */
    atomic {
        if
        :: current == 0 ->
            current = 1;
            table_swung = true
        :: else -> skip  /* already swung */
        fi
    }
}

/* --- Eraser: erase key K with retry logic ------------------------------- */
active proctype eraser() {
    byte tbl;
    byte retry = 0;
    bool result;

    do
    :: retry >= 8 ->
        eraser_done = true;
        break
    :: retry < 8 ->
        /* Load current_table */
        tbl = current;

        /* Check next_table on current table */
        if
        :: tbl == 0 && next_table ->
            /* Migration in progress on old table — help & retry */
            retry++;
            /* (In real code: help_migrate, then continue loop) */
            do :: migrate_done -> break :: else -> skip od
        :: tbl == 1 || !next_table ->
            /* No migration (or we're on new table) — try erase */
            if
            :: tbl == 0 ->
                /* Erase from old table */
                atomic {
                    if
                    :: old_slot == VALID ->
                        old_slot = ERASED;
                        result = true
                    :: old_slot == MIGRATED ->
                        result = false  /* will retry as "migrating" */
                    :: old_slot == ERASED ->
                        result = false  /* already erased */
                    :: old_slot == EMPTY ->
                        result = false  /* not found */
                    fi
                };
                if
                :: result ->
                    erase_ok = true;
                    eraser_done = true;
                    break
                :: !result && old_slot == MIGRATED ->
                    /* Detected migration — retry */
                    retry++
                :: !result && old_slot != MIGRATED ->
                    /* BUG-13 FIX (Race 2): re-check next_table */
                    if
                    :: next_table ->
                        /* Migration started during scan — retry */
                        do :: migrate_done -> break :: else -> skip od;
                        retry++
                    :: !next_table ->
                        /* Genuinely not found */
                        eraser_done = true;
                        break
                    fi
                fi
            :: tbl == 1 ->
                /* Erase from new table */
                atomic {
                    if
                    :: new_slot == VALID ->
                        new_slot = ERASED;
                        result = true
                    :: else ->
                        result = false
                    fi
                };
                if
                :: result ->
                    erase_ok = true;
                    eraser_done = true;
                    break
                :: else ->
                    retry++
                fi
            fi
        fi
    od
}

/*
 * Safety: NoGhostEntries
 *
 * After eraser is done, if it reported success (erase_ok) or the key was
 * erased by someone, the key must NOT be findable in whichever table is
 * current.  If the eraser couldn't erase (erase_ok=false), we allow the
 * key to exist (erase of a concurrently-migrated key may return false).
 *
 * The stronger property: after all threads quiesce, the key should NOT
 * be VALID in the current table.
 */
ltl no_ghost {
    [] ((eraser_done && erase_ok) ->
        ((current == 0 -> old_slot != VALID) &&
         (current == 1 -> new_slot != VALID)))
}

/* Liveness: eraser eventually finishes */
ltl eraser_terminates { <> eraser_done }
