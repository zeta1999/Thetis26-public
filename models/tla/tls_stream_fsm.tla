--------------------------- MODULE tls_stream_fsm ---------------------------
(*
 * Models the tls_stream async state machine.
 *
 * Verifies:
 *   - Safety:  No deadlock — every non-terminal state has a successor
 *   - Safety:  Callback invoked exactly once per operation (no double-fire)
 *   - Safety:  No operation in terminal state (error/closed)
 *   - Liveness: Every started operation eventually reaches a terminal
 *               state (completed or error) — guaranteed by timeout (H4 fix)
 *
 * Maps to: include/thetis/net/tls_stream.hpp
 *
 * States from the C++ enum:
 *   idle, handshaking, established, reading, writing, shutting_down, closed, error
 *
 * BIO model: send/recv can complete successfully or fail.
 * Timeout model: timer can fire while in handshaking/reading/writing.
 *)

EXTENDS Integers, FiniteSets, TLC

CONSTANTS
    MaxOps,         \* Max number of operations to model (2..4)
    TimeoutEnabled  \* TRUE = timeout timer active (H4 fix)

VARIABLES
    state,          \* Current tls_stream state
    bio_send_pend,  \* Is a TCP send in-flight?
    bio_recv_pend,  \* Is a TCP recv in-flight?
    cb_fired,       \* Number of callbacks fired for current operation
    op_count,       \* Number of operations completed so far
    op_started,     \* Is an operation currently in progress?
    timer_armed     \* Is the stall timeout timer armed?

vars == <<state, bio_send_pend, bio_recv_pend, cb_fired, op_count,
          op_started, timer_armed>>

\* ─── State constants ─────────────────────────────────────────────
Idle         == "idle"
Handshaking  == "handshaking"
Established  == "established"
Reading      == "reading"
Writing      == "writing"
ShuttingDown == "shutting_down"
Closed       == "closed"
Error        == "error"

Terminal == {Closed, Error}
Active   == {Handshaking, Reading, Writing, ShuttingDown}

\* ─── Type invariant ──────────────────────────────────────────────
TypeOK ==
    /\ state \in {Idle, Handshaking, Established, Reading, Writing, ShuttingDown, Closed, Error}
    /\ bio_send_pend \in BOOLEAN
    /\ bio_recv_pend \in BOOLEAN
    /\ cb_fired \in 0..2
    /\ op_count \in 0..MaxOps
    /\ op_started \in BOOLEAN
    /\ timer_armed \in BOOLEAN

\* ─── Safety: callback fires at most once per operation ───────────
NoDuplicateCallback == cb_fired <= 1

\* ─── Safety: no operation while in terminal state ────────────────
NoOpInTerminal ==
    state \in Terminal => ~op_started

\* ─── Initial state ───────────────────────────────────────────────
Init ==
    /\ state = Idle
    /\ bio_send_pend = FALSE
    /\ bio_recv_pend = FALSE
    /\ cb_fired = 0
    /\ op_count = 0
    /\ op_started = FALSE
    /\ timer_armed = FALSE

\* ─── Start handshake (user calls async_handshake) ────────────────
StartHandshake ==
    /\ state = Idle
    /\ op_count < MaxOps
    /\ ~op_started
    /\ state' = Handshaking
    /\ op_started' = TRUE
    /\ cb_fired' = 0
    /\ timer_armed' = TimeoutEnabled
    /\ UNCHANGED <<bio_send_pend, bio_recv_pend, op_count>>

\* ─── Start read (user calls async_read after established) ────────
StartRead ==
    /\ state = Established
    /\ op_count < MaxOps
    /\ ~op_started
    /\ state' = Reading
    /\ op_started' = TRUE
    /\ cb_fired' = 0
    /\ timer_armed' = TimeoutEnabled
    /\ UNCHANGED <<bio_send_pend, bio_recv_pend, op_count>>

\* ─── Start write (user calls async_write after established) ──────
StartWrite ==
    /\ state = Established
    /\ op_count < MaxOps
    /\ ~op_started
    /\ state' = Writing
    /\ op_started' = TRUE
    /\ cb_fired' = 0
    /\ timer_armed' = TimeoutEnabled
    /\ UNCHANGED <<bio_send_pend, bio_recv_pend, op_count>>

\* ─── Start shutdown (user calls async_shutdown after established) ─
StartShutdown ==
    /\ state = Established
    /\ op_count < MaxOps
    /\ ~op_started
    /\ state' = ShuttingDown
    /\ op_started' = TRUE
    /\ cb_fired' = 0
    /\ timer_armed' = TimeoutEnabled
    /\ UNCHANGED <<bio_send_pend, bio_recv_pend, op_count>>

\* ─── mbedTLS calls tls_send (BIO callback) ──────────────────────
\* The TLS engine wants to send data. We start async TCP write.
BioSendStart ==
    /\ state \in Active
    /\ op_started
    /\ ~bio_send_pend
    /\ bio_send_pend' = TRUE
    /\ UNCHANGED <<state, bio_recv_pend, cb_fired, op_count, op_started, timer_armed>>

\* ─── mbedTLS calls tls_recv (BIO callback) ──────────────────────
\* The TLS engine wants to read data. We start async TCP read.
BioRecvStart ==
    /\ state \in Active
    /\ op_started
    /\ ~bio_recv_pend
    /\ bio_recv_pend' = TRUE
    /\ UNCHANGED <<state, bio_send_pend, cb_fired, op_count, op_started, timer_armed>>

\* ─── TCP send completes successfully ─────────────────────────────
\* on_bio_send_complete: clear pending, resume only if recv NOT pending
BioSendOk ==
    /\ bio_send_pend
    /\ state \in Active
    /\ bio_send_pend' = FALSE
    \* Key fix: only resume if recv not pending (prevents premature resume)
    /\ IF ~bio_recv_pend
       THEN \* Resume operation — may complete or need more I/O
            \/ \* Operation completes successfully
               /\ state' = IF state = ShuttingDown THEN Closed
                            ELSE Established
               /\ cb_fired' = cb_fired + 1
               /\ op_started' = FALSE
               /\ op_count' = op_count + 1
               /\ timer_armed' = FALSE
            \/ \* Still needs more I/O (WANT_READ/WANT_WRITE)
               UNCHANGED <<state, cb_fired, op_started, op_count, timer_armed>>
       ELSE \* recv pending — wait for it (no resume)
            UNCHANGED <<state, cb_fired, op_started, op_count, timer_armed>>
    /\ UNCHANGED <<bio_recv_pend>>

\* ─── TCP send fails ──────────────────────────────────────────────
\* Shutdown failure is non-fatal in C++ code, but we model it as
\* going to Closed anyway (matches drive_shutdown behavior).
BioSendFail ==
    /\ bio_send_pend
    /\ state \in Active
    /\ bio_send_pend' = FALSE
    /\ state' = IF state = ShuttingDown THEN Closed ELSE Error
    /\ cb_fired' = cb_fired + 1
    /\ op_started' = FALSE
    /\ timer_armed' = FALSE
    /\ UNCHANGED <<bio_recv_pend, op_count>>

\* ─── TCP recv completes successfully ─────────────────────────────
\* on_bio_recv_complete: buffer data, resume operation
BioRecvOk ==
    /\ bio_recv_pend
    /\ state \in Active
    /\ bio_recv_pend' = FALSE
    \* Resume operation with received data
    /\ \/ \* Operation completes
          /\ state' = IF state = ShuttingDown THEN Closed
                       ELSE Established
          /\ cb_fired' = cb_fired + 1
          /\ op_started' = FALSE
          /\ op_count' = op_count + 1
          /\ timer_armed' = FALSE
       \/ \* Needs more I/O
          UNCHANGED <<state, cb_fired, op_started, op_count, timer_armed>>
    /\ UNCHANGED <<bio_send_pend>>

\* ─── TCP recv fails ──────────────────────────────────────────────
BioRecvFail ==
    /\ bio_recv_pend
    /\ state \in Active
    /\ bio_recv_pend' = FALSE
    /\ state' = Error
    /\ cb_fired' = cb_fired + 1
    /\ op_started' = FALSE
    /\ timer_armed' = FALSE
    /\ UNCHANGED <<bio_send_pend, op_count>>

\* ─── TCP recv EOF ────────────────────────────────────────────────
BioRecvEof ==
    /\ bio_recv_pend
    /\ state = Reading
    /\ bio_recv_pend' = FALSE
    /\ state' = Closed
    /\ cb_fired' = cb_fired + 1
    /\ op_started' = FALSE
    /\ timer_armed' = FALSE
    /\ UNCHANGED <<bio_send_pend, op_count>>

\* ─── Timeout fires (H4 fix) ─────────────────────────────────────
\* If timer fires while operation is in progress, report ETIMEDOUT
TimeoutFire ==
    /\ timer_armed
    /\ state \in Active
    /\ op_started
    /\ state' = Error
    /\ cb_fired' = cb_fired + 1
    /\ op_started' = FALSE
    /\ timer_armed' = FALSE
    /\ UNCHANGED <<bio_send_pend, bio_recv_pend, op_count>>

\* ─── mbedTLS handshake/read/write error (protocol error) ────────
TlsProtocolError ==
    /\ state \in Active
    /\ op_started
    /\ ~bio_send_pend
    /\ ~bio_recv_pend
    /\ state' = Error
    /\ cb_fired' = cb_fired + 1
    /\ op_started' = FALSE
    /\ timer_armed' = FALSE
    /\ UNCHANGED <<bio_send_pend, bio_recv_pend, op_count>>

\* ─── Terminal condition (no more progress possible) ──────────────
\* Error/Closed are terminal. Established with max ops is done.
Done ==
    /\ \/ state \in Terminal
       \/ (state = Established /\ op_count >= MaxOps)
    /\ ~op_started
    /\ UNCHANGED vars

\* ─── Next state relation ─────────────────────────────────────────
Next ==
    \/ StartHandshake
    \/ StartRead
    \/ StartWrite
    \/ StartShutdown
    \/ BioSendStart
    \/ BioRecvStart
    \/ BioSendOk
    \/ BioSendFail
    \/ BioRecvOk
    \/ BioRecvFail
    \/ BioRecvEof
    \/ TimeoutFire
    \/ TlsProtocolError
    \/ Done

\* ─── Fairness ────────────────────────────────────────────────────
\* Weak fairness: every enabled action eventually executes.
\* This models that the network eventually delivers or times out.
Fairness ==
    /\ WF_vars(BioSendOk)
    /\ WF_vars(BioSendFail)
    /\ WF_vars(BioRecvOk)
    /\ WF_vars(BioRecvFail)
    /\ WF_vars(BioRecvEof)
    /\ WF_vars(TimeoutFire)
    /\ WF_vars(TlsProtocolError)

Spec == Init /\ [][Next]_vars /\ Fairness

\* ─── Invariants (safety) ─────────────────────────────────────────
SafetyInv ==
    /\ TypeOK
    /\ NoDuplicateCallback
    /\ NoOpInTerminal

\* ─── Liveness: every started operation eventually completes ──────
\* (requires fairness + timeout)
OpEventuallyCompletes ==
    op_started ~> (~op_started)

=============================================================================
