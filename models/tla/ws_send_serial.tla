--------------------------- MODULE ws_send_serial ---------------------------
(*
 * Models ws_client send/pong/close buffer serialization (C1 fix).
 *
 * Verifies:
 *   - Safety:  send_buf_ never used by two operations simultaneously
 *   - Safety:  pong_buf_ never used by two operations simultaneously
 *   - Safety:  Close only initiates when !send_pending_
 *   - Liveness: Pending sends eventually complete
 *
 * Maps to: include/thetis/net/ws_client.hpp
 *
 * Three concurrent "event sources":
 *   1. User calls send() — uses send_buf_, guarded by send_pending_
 *   2. Ping received → send_pong() — uses pong_buf_, guarded by pong_pending_
 *   3. User calls close() — uses send_buf_, guarded by send_pending_
 *)

EXTENDS Integers, TLC

CONSTANTS
    MaxEvents  \* Max number of events to process

VARIABLES
    send_pending,   \* Is send_buf_ in use?
    pong_pending,   \* Is pong_buf_ in use?
    ws_state,       \* "connected" | "closing" | "disconnected"
    send_buf_owner, \* Who owns send_buf_: "none" | "send" | "close"
    pong_buf_owner, \* Who owns pong_buf_: "none" | "pong"
    events          \* Event counter

vars == <<send_pending, pong_pending, ws_state, send_buf_owner, pong_buf_owner, events>>

\* ─── Type invariant ──────────────────────────────────────────────
TypeOK ==
    /\ send_pending \in BOOLEAN
    /\ pong_pending \in BOOLEAN
    /\ ws_state \in {"connected", "closing", "disconnected"}
    /\ send_buf_owner \in {"none", "send", "close"}
    /\ pong_buf_owner \in {"none", "pong"}
    /\ events \in 0..MaxEvents

\* ─── CRITICAL SAFETY: no concurrent use of send_buf_ ─────────────
\* At most one writer to send_buf_ at any time.
SendBufExclusive ==
    send_pending => send_buf_owner \in {"send", "close"}

\* send_buf_owner is "none" iff send_pending is FALSE
SendBufConsistent ==
    (send_buf_owner = "none") <=> (~send_pending)

PongBufConsistent ==
    (pong_buf_owner = "none") <=> (~pong_pending)

\* ─── Initial state ───────────────────────────────────────────────
Init ==
    /\ send_pending = FALSE
    /\ pong_pending = FALSE
    /\ ws_state = "connected"
    /\ send_buf_owner = "none"
    /\ pong_buf_owner = "none"
    /\ events = 0

\* ─── User sends a message ────────────────────────────────────────
\* Guarded by: state == connected AND !send_pending
UserSend ==
    /\ ws_state = "connected"
    /\ ~send_pending
    /\ events < MaxEvents
    /\ send_pending' = TRUE
    /\ send_buf_owner' = "send"
    /\ events' = events + 1
    /\ UNCHANGED <<pong_pending, ws_state, pong_buf_owner>>

\* ─── Send completes (on_send_complete callback) ──────────────────
SendComplete ==
    /\ send_pending
    /\ send_buf_owner = "send"
    /\ send_pending' = FALSE
    /\ send_buf_owner' = "none"
    /\ UNCHANGED <<pong_pending, ws_state, pong_buf_owner, events>>

\* ─── Ping received → send pong ───────────────────────────────────
\* Guarded by: !pong_pending (separate buffer from send_buf_)
PingReceived ==
    /\ ws_state = "connected"
    /\ ~pong_pending
    /\ events < MaxEvents
    /\ pong_pending' = TRUE
    /\ pong_buf_owner' = "pong"
    /\ events' = events + 1
    /\ UNCHANGED <<send_pending, ws_state, send_buf_owner>>

\* ─── Pong completes (on_pong_complete callback) ──────────────────
PongComplete ==
    /\ pong_pending
    /\ pong_buf_owner = "pong"
    /\ pong_pending' = FALSE
    /\ pong_buf_owner' = "none"
    /\ UNCHANGED <<send_pending, ws_state, send_buf_owner, events>>

\* ─── User calls close ────────────────────────────────────────────
\* Guarded by: state == connected AND !send_pending
UserClose ==
    /\ ws_state = "connected"
    /\ ~send_pending
    /\ events < MaxEvents
    /\ ws_state' = "closing"
    /\ send_pending' = TRUE
    /\ send_buf_owner' = "close"
    /\ events' = events + 1
    /\ UNCHANGED <<pong_pending, pong_buf_owner>>

\* ─── Close frame sent (on_close_sent callback) ───────────────────
CloseSent ==
    /\ send_pending
    /\ send_buf_owner = "close"
    /\ send_pending' = FALSE
    /\ send_buf_owner' = "none"
    /\ ws_state' = "disconnected"
    /\ UNCHANGED <<pong_pending, pong_buf_owner, events>>

\* ─── Terminal ────────────────────────────────────────────────────
Done ==
    /\ \/ ws_state = "disconnected"
       \/ events >= MaxEvents
    /\ UNCHANGED vars

\* ─── Next ────────────────────────────────────────────────────────
Next ==
    \/ UserSend
    \/ SendComplete
    \/ PingReceived
    \/ PongComplete
    \/ UserClose
    \/ CloseSent
    \/ Done

Fairness ==
    /\ WF_vars(SendComplete)
    /\ WF_vars(PongComplete)
    /\ WF_vars(CloseSent)

Spec == Init /\ [][Next]_vars /\ Fairness

\* ─── Safety invariants ───────────────────────────────────────────
SafetyInv ==
    /\ TypeOK
    /\ SendBufConsistent
    /\ PongBufConsistent

\* ─── Liveness: pending operations complete ───────────────────────
SendEventuallyCompletes == send_pending ~> ~send_pending
PongEventuallyCompletes == pong_pending ~> ~pong_pending

=============================================================================
