------------------------- MODULE skiplist_ebr_unlink -------------------------
(*
 * BUG-11: Skip list multi-level unlinking safety.
 *
 * Models a 3-level skip list with 2 threads doing concurrent erase/find.
 * Verifies: after ensure_fully_unlinked() + retire(), the node is
 * unreachable from ALL levels.
 *
 * The fix: ensure_fully_unlinked() walks from head at each level > 0
 * and CAS-unlinks the target node before calling retire().
 *)

EXTENDS Integers, FiniteSets

CONSTANTS Threads, Nodes, MaxLevel
CONSTANTS HD, TL

VARIABLES
    next,          \* next[node][level] \in AllNodes
    marked,        \* marked[node][level] \in BOOLEAN
    nodeState,     \* nodeState[n] \in {...}
    pc,            \* per-thread program counter
    tgt,           \* per-thread target node
    pinSet,        \* set of pinned threads
    gEpoch,        \* global epoch (nat)
    tEpoch,        \* tEpoch[t] = epoch or -1
    retSet         \* set of <<node, epoch>> pairs

vars == <<next, marked, nodeState, pc, tgt, pinSet, gEpoch, tEpoch, retSet>>

AllNodes == {HD} \cup Nodes \cup {TL}
Levels == 0..(MaxLevel-1)

PickNode == CHOOSE n \in Nodes : TRUE

Init ==
    /\ next = [n \in AllNodes |->
        [l \in Levels |->
            IF n = HD THEN PickNode
            ELSE IF n \in Nodes THEN TL
            ELSE TL]]
    /\ marked = [n \in AllNodes |-> [l \in Levels |-> FALSE]]
    /\ nodeState = [n \in Nodes |-> "live"]
    /\ pc = [t \in Threads |-> "idle"]
    /\ tgt = [t \in Threads |-> HD]
    /\ pinSet = {}
    /\ gEpoch = 0
    /\ tEpoch = [t \in Threads |-> -1]
    /\ retSet = {}

(* ── Erase path ────────────────────────────────────────────────── *)

PickTarget(t) ==
    /\ pc[t] = "idle"
    /\ \E n \in Nodes :
        /\ nodeState[n] = "live"
        /\ tgt' = [tgt EXCEPT ![t] = n]
        /\ pc' = [pc EXCEPT ![t] = "mark_top"]
        /\ pinSet' = pinSet \cup {t}
        /\ tEpoch' = [tEpoch EXCEPT ![t] = gEpoch]
        /\ UNCHANGED <<next, marked, nodeState, gEpoch, retSet>>

MarkTop(t) ==
    /\ pc[t] = "mark_top"
    /\ marked' = [marked EXCEPT ![tgt[t]][MaxLevel-1] = TRUE]
    /\ nodeState' = [nodeState EXCEPT ![tgt[t]] = "marking"]
    /\ pc' = [pc EXCEPT ![t] = "mark_mid"]
    /\ UNCHANGED <<next, tgt, pinSet, gEpoch, tEpoch, retSet>>

MarkMid(t) ==
    /\ pc[t] = "mark_mid"
    /\ marked' = [marked EXCEPT ![tgt[t]][1] = TRUE]
    /\ pc' = [pc EXCEPT ![t] = "mark_bot"]
    /\ UNCHANGED <<next, nodeState, tgt, pinSet, gEpoch, tEpoch, retSet>>

MarkBot(t) ==
    /\ pc[t] = "mark_bot"
    /\ marked' = [marked EXCEPT ![tgt[t]][0] = TRUE]
    /\ pc' = [pc EXCEPT ![t] = "unlink_l0"]
    /\ UNCHANGED <<next, nodeState, tgt, pinSet, gEpoch, tEpoch, retSet>>

(* CAS-unlink at level 0 — succeeds only if a pred still points to n *)
UnlinkL0(t) ==
    /\ pc[t] = "unlink_l0"
    /\ LET n == tgt[t] IN
       LET succ == next[n][0] IN
       \E pred \in AllNodes \ {TL} :
            /\ next[pred][0] = n
            /\ next' = [next EXCEPT ![pred][0] = succ]
            /\ nodeState' = [nodeState EXCEPT ![n] = "unlinked_l0"]
            /\ pc' = [pc EXCEPT ![t] = "ensure"]
            /\ UNCHANGED <<marked, tgt, pinSet, gEpoch, tEpoch, retSet>>

(* CAS failed — another thread already unlinked n at level 0 *)
UnlinkL0Fail(t) ==
    /\ pc[t] = "unlink_l0"
    /\ LET n == tgt[t] IN
       ~(\E pred \in AllNodes \ {TL} : next[pred][0] = n)
    /\ pinSet' = pinSet \ {t}
    /\ tEpoch' = [tEpoch EXCEPT ![t] = -1]
    /\ pc' = [pc EXCEPT ![t] = "done"]
    /\ UNCHANGED <<next, marked, nodeState, tgt, gEpoch, retSet>>

(* BUG-11 FIX: ensure_fully_unlinked *)
EnsureUnlink(t) ==
    /\ pc[t] = "ensure"
    /\ LET n == tgt[t] IN
        /\ next' = [nd \in AllNodes |->
            [l \in Levels |->
                IF l > 0 /\ next[nd][l] = n
                THEN next[n][l]
                ELSE next[nd][l]]]
        /\ nodeState' = [nodeState EXCEPT ![n] = "ensuring"]
        /\ pc' = [pc EXCEPT ![t] = "retire"]
        /\ UNCHANGED <<marked, tgt, pinSet, gEpoch, tEpoch, retSet>>

Retire(t) ==
    /\ pc[t] = "retire"
    /\ LET n == tgt[t] IN
        /\ retSet' = retSet \cup {<<n, gEpoch>>}
        /\ nodeState' = [nodeState EXCEPT ![n] = "retired"]
        /\ pinSet' = pinSet \ {t}
        /\ tEpoch' = [tEpoch EXCEPT ![t] = -1]
        /\ pc' = [pc EXCEPT ![t] = "done"]
        /\ UNCHANGED <<next, marked, tgt, gEpoch>>

(* ── Find (reader) ─────────────────────────────────────────────── *)

DoFind(t) ==
    /\ pc[t] = "idle"
    /\ pinSet' = pinSet \cup {t}
    /\ tEpoch' = [tEpoch EXCEPT ![t] = gEpoch]
    /\ pc' = [pc EXCEPT ![t] = "finding"]
    /\ UNCHANGED <<next, marked, nodeState, tgt, gEpoch, retSet>>

FindDone(t) ==
    /\ pc[t] = "finding"
    /\ pinSet' = pinSet \ {t}
    /\ tEpoch' = [tEpoch EXCEPT ![t] = -1]
    /\ pc' = [pc EXCEPT ![t] = "done"]
    /\ UNCHANGED <<next, marked, nodeState, tgt, gEpoch, retSet>>

(* ── EBR ───────────────────────────────────────────────────────── *)

AdvanceEpoch ==
    /\ gEpoch < 4  \* bound epoch to keep state space finite
    /\ \A t \in Threads :
        tEpoch[t] = -1 \/ tEpoch[t] = gEpoch
    /\ gEpoch' = gEpoch + 1
    /\ UNCHANGED <<next, marked, nodeState, pc, tgt, pinSet, tEpoch, retSet>>

Reclaim ==
    \E n \in Nodes, e \in 0..gEpoch :
        /\ <<n, e>> \in retSet
        /\ gEpoch >= e + 2
        /\ nodeState' = [nodeState EXCEPT ![n] = "freed"]
        /\ retSet' = retSet \ {<<n, e>>}
        /\ UNCHANGED <<next, marked, pc, tgt, pinSet, gEpoch, tEpoch>>

(* All threads finished — stutter to prevent false deadlock report *)
Done ==
    /\ \A t \in Threads: pc[t] = "done"
    /\ UNCHANGED vars

(* ── Spec ──────────────────────────────────────────────────────── *)

Next ==
    \/ \E t \in Threads :
        \/ PickTarget(t)
        \/ MarkTop(t)
        \/ MarkMid(t)
        \/ MarkBot(t)
        \/ UnlinkL0(t)
        \/ UnlinkL0Fail(t)
        \/ EnsureUnlink(t)
        \/ Retire(t)
        \/ DoFind(t)
        \/ FindDone(t)
    \/ AdvanceEpoch
    \/ Reclaim
    \/ Done

Spec == Init /\ [][Next]_vars

(* ── Safety properties ─────────────────────────────────────────── *)

FreedUnreachable ==
    \A n \in Nodes :
        nodeState[n] = "freed" =>
            \A l \in Levels :
                \A nd \in AllNodes \ {TL} :
                    next[nd][l] # n

RetiredNotLinkedAbove ==
    \A n \in Nodes :
        nodeState[n] = "retired" =>
            \A l \in 1..(MaxLevel-1) :
                \A nd \in AllNodes \ {TL} :
                    next[nd][l] # n

=============================================================================
