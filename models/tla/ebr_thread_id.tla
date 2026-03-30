--------------------------- MODULE ebr_thread_id ---------------------------
(*
 * TLA+ model: EBR bitmap-based thread ID allocator (BUG-10 fix).
 *
 * Models the CAS-based bitmap allocator from ebr.hpp that replaced
 * the buggy `counter++ % kMaxThreads` scheme which caused two live
 * threads to share the same EBR slot after wrap-around.
 *
 * Protocol (from ebr.hpp id_allocator):
 *   acquire(): load bitmap -> find lowest clear bit -> CAS to set bit
 *   release(): fetch_and(~bit) to clear the bit on thread exit
 *
 * Model: NumThreads threads compete for NumSlots slots.
 * With NumThreads > NumSlots, threads must wait for others to
 * release before acquiring -- this exercises thread ID reuse.
 *
 * Safety properties:
 *   SlotExclusive  -- no two active threads hold the same slot
 *   ActiveInBitmap -- every active thread's slot is set in bitmap
 *   BitmapComplete -- every set bit in bitmap has an active owner
 *)

EXTENDS Integers, FiniteSets

CONSTANTS NumSlots, NumThreads

VARIABLES
    bitmap,     \* Set of occupied slot indices (models atomic<uint64_t> used)
    state,      \* state[t]: thread lifecycle state
    slot,       \* slot[t]: assigned slot index, or -1 if none
    snap        \* snap[t]: thread's local snapshot of bitmap at load time

vars == <<bitmap, state, slot, snap>>

Threads == 1..NumThreads
Slots == 0..(NumSlots - 1)

\* Minimum element of a non-empty set of naturals.
\* Models __builtin_ctzll(~old) -- find lowest clear bit.
Min(S) == CHOOSE x \in S : \A y \in S : x <= y

Init ==
    /\ bitmap = {}
    /\ state = [t \in Threads |-> "idle"]
    /\ slot = [t \in Threads |-> -1]
    /\ snap = [t \in Threads |-> {}]

\* ── Acquire protocol ────────────────────────────────────────────

\* Thread begins acquisition (thread creation -> thread_id() -> acquire())
DoStart(t) ==
    /\ state[t] = "idle"
    /\ state' = [state EXCEPT ![t] = "trying"]
    /\ UNCHANGED <<bitmap, slot, snap>>

\* Thread reads bitmap and picks the lowest free slot.
\* Models: old = used.load(relaxed); slot = __builtin_ctzll(~old);
\* Precondition: at least one slot free (otherwise thread spins).
DoRead(t) ==
    /\ state[t] = "trying"
    /\ LET free == Slots \ bitmap IN
       /\ free # {}
       /\ snap' = [snap EXCEPT ![t] = bitmap]
       /\ slot' = [slot EXCEPT ![t] = Min(free)]
       /\ state' = [state EXCEPT ![t] = "cas_pending"]
       /\ UNCHANGED <<bitmap>>

\* CAS succeeds: bitmap unchanged since read.
\* Models: used.compare_exchange_weak(old, old | bit, acq_rel, relaxed) -> true
DoCAS_Win(t) ==
    /\ state[t] = "cas_pending"
    /\ snap[t] = bitmap
    /\ bitmap' = bitmap \union {slot[t]}
    /\ state' = [state EXCEPT ![t] = "active"]
    /\ UNCHANGED <<slot, snap>>

\* CAS fails: bitmap changed since snapshot.
\* Models: compare_exchange_weak returns false, old updated.
DoCAS_Fail(t) ==
    /\ state[t] = "cas_pending"
    /\ snap[t] # bitmap
    /\ state' = [state EXCEPT ![t] = "trying"]
    /\ slot' = [slot EXCEPT ![t] = -1]
    /\ UNCHANGED <<bitmap, snap>>

\* ── Release protocol ────────────────────────────────────────────

\* Thread releases slot (models ~thread_id_handle() -> release(slot))
DoRelease(t) ==
    /\ state[t] = "active"
    /\ bitmap' = bitmap \ {slot[t]}
    /\ slot' = [slot EXCEPT ![t] = -1]
    /\ state' = [state EXCEPT ![t] = "done"]
    /\ UNCHANGED <<snap>>

\* ── Termination ─────────────────────────────────────────────────

\* All threads completed: stuttering step to prevent deadlock report.
Done ==
    /\ \A t \in Threads : state[t] = "done"
    /\ UNCHANGED vars

\* ── Spec ─────────────────────────────────────────────────────────

Next ==
    \/ \E t \in Threads :
        \/ DoStart(t)
        \/ DoRead(t)
        \/ DoCAS_Win(t)
        \/ DoCAS_Fail(t)
        \/ DoRelease(t)
    \/ Done

Spec == Init /\ [][Next]_vars

\* ── Properties ───────────────────────────────────────────────────

TypeInvariant ==
    /\ bitmap \subseteq Slots
    /\ \A t \in Threads : state[t] \in {"idle", "trying", "cas_pending", "active", "done"}
    /\ \A t \in Threads : slot[t] \in Slots \union {-1}
    /\ \A t \in Threads : snap[t] \subseteq Slots

\* SAFETY: No two active threads hold the same slot.
\* This is the core property that BUG-10's bitmap fix guarantees.
\* The old `counter++ % kMaxThreads` violated this after wrap-around.
SlotExclusive ==
    \A t1, t2 \in Threads :
        (t1 # t2 /\ state[t1] = "active" /\ state[t2] = "active")
        => slot[t1] # slot[t2]

\* Every active thread's slot is recorded in the bitmap.
ActiveInBitmap ==
    \A t \in Threads :
        state[t] = "active" => slot[t] \in bitmap

\* Every set bit in bitmap belongs to exactly one active thread.
\* (No phantom bits from released-but-not-cleared slots.)
BitmapComplete ==
    \A s \in bitmap :
        \E t \in Threads : state[t] = "active" /\ slot[t] = s

=============================================================================
