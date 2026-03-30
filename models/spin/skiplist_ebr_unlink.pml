/*
 * SPIN model: Skip list EBR ensure_fully_unlinked (BUG-11).
 *
 * Verifies that ensure_fully_unlinked() + EBR epoch pinning prevents
 * use-after-free in the skip list.
 *
 * The finder pins the current epoch before traversing. The deleter
 * can only free a node after 2 epoch advances where no thread is
 * pinned to the old epoch. Since the finder holds a pin during
 * traversal, the deleter cannot free until the finder unpins.
 *
 * Additionally, ensure_fully_unlinked guarantees that all levels
 * are unlinked before the node is retired to EBR.
 *
 * Run:
 *   spin -a skiplist_ebr_unlink.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a
 */

#define LINKED   1
#define UNLINKED 0

byte node_level0 = LINKED;
byte node_level1 = LINKED;

/* EBR state */
byte global_epoch = 0;
byte finder_pinned_epoch = 255;  /* 255 = not pinned */
bool node_retired = false;
byte node_retire_epoch = 0;
bool node_freed = false;

bool deleter_done = false;
bool finder_done = false;

/* Deleter: marks, unlinks, retires via EBR, waits for safe epoch, frees */
active proctype deleter() {
    /* Step 1: Logical delete — mark at level 0 */
    node_level0 = UNLINKED;

    /* Step 2: ensure_fully_unlinked — unlink level 1 */
    node_level1 = UNLINKED;

    /* Step 3: Retire — record current epoch */
    node_retire_epoch = global_epoch;
    node_retired = true;

    /* Step 4: Advance epoch */
    global_epoch = global_epoch + 1;

    /* Step 5: Wait until finder is not pinned to old epoch */
    /* This models the EBR "2 epoch advance" rule:
     * The node can only be freed when no thread is pinned
     * to an epoch <= node_retire_epoch. */
    do
    :: (finder_pinned_epoch <= node_retire_epoch && finder_pinned_epoch != 255) ->
        /* Finder still pinned to old epoch — cannot free yet */
        /* Advance epoch again */
        global_epoch = global_epoch + 1;
        /* But must wait for finder to unpin */
        (finder_pinned_epoch > node_retire_epoch || finder_pinned_epoch == 255);
    :: (finder_pinned_epoch > node_retire_epoch || finder_pinned_epoch == 255) ->
        break;
    od;

    /* Step 6: Safe to free */
    node_freed = true;
    deleter_done = true;
}

/* Finder: pins epoch, traverses skip list, unpins.
 * While pinned, the node cannot be freed by the deleter. */
active proctype finder() {
    byte rounds = 0;

    do
    :: (rounds < 3) ->
        /* Pin current epoch (enter critical section) */
        finder_pinned_epoch = global_epoch;

        /* Traverse: check level 1 */
        if
        :: (node_level1 == LINKED) ->
            /* Node reachable via level 1 — access it.
             * Since we're pinned and node_freed requires the deleter
             * to wait for our unpin, node MUST be alive. */
            assert(!node_freed);
        :: (node_level1 == UNLINKED) ->
            skip
        fi;

        /* Traverse: check level 0 */
        if
        :: (node_level0 == LINKED) ->
            assert(!node_freed);
        :: (node_level0 == UNLINKED) ->
            skip
        fi;

        /* Unpin (exit critical section) */
        finder_pinned_epoch = 255;

        rounds++;
    :: else -> break;
    od;

    finder_done = true;
}
