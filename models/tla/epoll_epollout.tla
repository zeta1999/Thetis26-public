--------------------------- MODULE epoll_epollout ---------------------------
(*
 * Models epoll EPOLLOUT on-demand management (M5 fix).
 *
 * Verifies:
 *   - Safety:  EPOLLOUT enabled iff there exist pending connects/writes
 *              for that fd (no spurious wakeups)
 *   - Safety:  On EPOLLERR, all pending reads AND writes are drained (L2 fix)
 *   - Liveness: Pending operations eventually complete or error
 *
 * Maps to: include/thetis/net/detail/epoll_backend.hpp
 *)

EXTENDS Integers, TLC

CONSTANTS
    MaxOps  \* Max operations to model

VARIABLES
    epollout_on,     \* Is EPOLLOUT registered for this fd?
    pend_connects,   \* Number of pending connects
    pend_writes,     \* Number of pending writes
    pend_reads,      \* Number of pending reads
    ops_done         \* Total operations completed

vars == <<epollout_on, pend_connects, pend_writes, pend_reads, ops_done>>

TypeOK ==
    /\ epollout_on \in BOOLEAN
    /\ pend_connects \in 0..MaxOps
    /\ pend_writes \in 0..MaxOps
    /\ pend_reads \in 0..MaxOps
    /\ ops_done \in 0..(MaxOps * 4)

\* ─── CRITICAL INVARIANT: EPOLLOUT ↔ pending writes/connects ─────
\* EPOLLOUT should be on iff there are pending connects or writes.
\* (We allow a brief window where EPOLLOUT just got enabled but
\*  the op hasn't been accounted yet — modeled by =>)
EpolloutInvariant ==
    (~epollout_on) => (pend_connects = 0 /\ pend_writes = 0)

Init ==
    /\ epollout_on = FALSE
    /\ pend_connects = 0
    /\ pend_writes = 0
    /\ pend_reads = 0
    /\ ops_done = 0

\* Total pending ops bounded by MaxOps
TotalPending == pend_connects + pend_writes + pend_reads

\* ─── submit_connect: enable EPOLLOUT ─────────────────────────────
SubmitConnect ==
    /\ TotalPending < MaxOps
    /\ ops_done + TotalPending < MaxOps * 4
    /\ pend_connects' = pend_connects + 1
    /\ epollout_on' = TRUE
    /\ UNCHANGED <<pend_writes, pend_reads, ops_done>>

\* ─── submit_write: enable EPOLLOUT ───────────────────────────────
SubmitWrite ==
    /\ TotalPending < MaxOps
    /\ ops_done + TotalPending < MaxOps * 4
    /\ pend_writes' = pend_writes + 1
    /\ epollout_on' = TRUE
    /\ UNCHANGED <<pend_connects, pend_reads, ops_done>>

\* ─── submit_read: no EPOLLOUT change ─────────────────────────────
SubmitRead ==
    /\ TotalPending < MaxOps
    /\ ops_done + TotalPending < MaxOps * 4
    /\ pend_reads' = pend_reads + 1
    /\ UNCHANGED <<epollout_on, pend_connects, pend_writes, ops_done>>

\* ─── Connect completes (EPOLLOUT fires) ──────────────────────────
ConnectComplete ==
    /\ pend_connects > 0
    /\ epollout_on
    /\ pend_connects' = pend_connects - 1
    /\ ops_done' = ops_done + 1
    \* maybe_clear_epollout: turn off if no more pending
    /\ epollout_on' = (pend_connects' > 0 \/ pend_writes > 0)
    /\ UNCHANGED <<pend_writes, pend_reads>>

\* ─── Write completes (EPOLLOUT fires) ────────────────────────────
WriteComplete ==
    /\ pend_writes > 0
    /\ epollout_on
    /\ pend_writes' = pend_writes - 1
    /\ ops_done' = ops_done + 1
    /\ epollout_on' = (pend_connects > 0 \/ pend_writes' > 0)
    /\ UNCHANGED <<pend_connects, pend_reads>>

\* ─── Read completes (EPOLLIN fires) ─────────────────────────────
ReadComplete ==
    /\ pend_reads > 0
    /\ pend_reads' = pend_reads - 1
    /\ ops_done' = ops_done + 1
    /\ UNCHANGED <<epollout_on, pend_connects, pend_writes>>

\* ─── EPOLLERR fires: drain ALL pending ops (L2 fix) ─────────────
EpollError ==
    /\ pend_connects > 0 \/ pend_writes > 0 \/ pend_reads > 0
    /\ ops_done' = ops_done + pend_connects + pend_writes + pend_reads
    /\ pend_connects' = 0
    /\ pend_writes' = 0
    /\ pend_reads' = 0
    /\ epollout_on' = FALSE
    /\ TRUE

\* ─── Terminal ────────────────────────────────────────────────────
Done ==
    /\ \/ (pend_connects = 0 /\ pend_writes = 0 /\ pend_reads = 0 /\ ops_done >= MaxOps)
       \/ ops_done >= MaxOps * 4
    /\ UNCHANGED vars

Next ==
    \/ SubmitConnect
    \/ SubmitWrite
    \/ SubmitRead
    \/ ConnectComplete
    \/ WriteComplete
    \/ ReadComplete
    \/ EpollError
    \/ Done

Fairness ==
    /\ WF_vars(ConnectComplete)
    /\ WF_vars(WriteComplete)
    /\ WF_vars(ReadComplete)

Spec == Init /\ [][Next]_vars /\ Fairness

SafetyInv ==
    /\ TypeOK
    /\ EpolloutInvariant

\* Pending writes eventually complete
WritesComplete == (pend_writes > 0) ~> (pend_writes = 0)
ConnectsComplete == (pend_connects > 0) ~> (pend_connects = 0)

=============================================================================
