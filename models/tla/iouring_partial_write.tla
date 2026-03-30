---------------------- MODULE iouring_partial_write ----------------------
(*
 * Models io_uring TCP partial write handling (H5 fix).
 *
 * Verifies:
 *   - Safety:  Total bytes_written == sum of all partial send results
 *   - Safety:  Resubmitted SQE uses correct offset (buf + bytes_written)
 *   - Safety:  Final callback reports total bytes, not last partial
 *   - Liveness: Write eventually completes (all bytes sent or error)
 *
 * Maps to: include/thetis/net/detail/iouring_backend.hpp submit_write/handle_singleshot_cqe
 *)

EXTENDS Integers, TLC

CONSTANTS
    TotalBytes,  \* Total bytes to write (e.g., 4)
    MaxPartial   \* Max bytes per partial send (e.g., 2)

VARIABLES
    bytes_written,   \* Accumulated bytes sent so far
    last_send_len,   \* Length of current in-flight send
    send_pending,    \* Is a send SQE in-flight?
    completed,       \* Has the write completed (callback fired)?
    reported_bytes,  \* Bytes reported in completion callback
    error            \* Error occurred?

vars == <<bytes_written, last_send_len, send_pending, completed, reported_bytes, error>>

TypeOK ==
    /\ bytes_written \in 0..TotalBytes
    /\ last_send_len \in 0..TotalBytes
    /\ send_pending \in BOOLEAN
    /\ completed \in BOOLEAN
    /\ reported_bytes \in -1..TotalBytes
    /\ error \in BOOLEAN

\* ─── CRITICAL: reported bytes == total bytes on success ──────────
CorrectReport ==
    (completed /\ ~error) => reported_bytes = TotalBytes

\* ─── CRITICAL: bytes_written never exceeds total ─────────────────
NoBytesOverflow ==
    bytes_written <= TotalBytes

\* ─── Offset correctness: remaining = total - written ─────────────
CorrectRemaining ==
    send_pending => last_send_len = TotalBytes - bytes_written

Init ==
    /\ bytes_written = 0
    /\ last_send_len = TotalBytes  \* First send is for all bytes
    /\ send_pending = TRUE         \* Initial SQE submitted
    /\ completed = FALSE
    /\ reported_bytes = 0
    /\ error = FALSE

\* ─── Kernel returns partial result (0 < n < remaining) ──────────
PartialSend ==
    /\ send_pending
    /\ ~completed
    /\ \E n \in 1..(last_send_len - 1) :
        /\ n <= MaxPartial
        /\ bytes_written' = bytes_written + n
        /\ last_send_len' = TotalBytes - (bytes_written + n)
        \* Resubmit: still pending, new SQE with remaining bytes
        /\ send_pending' = TRUE
        /\ UNCHANGED <<completed, reported_bytes, error>>

\* ─── Kernel returns full result (n == remaining) ─────────────────
FullSend ==
    /\ send_pending
    /\ ~completed
    /\ \E n \in {last_send_len} :
        /\ n > 0
        /\ bytes_written' = bytes_written + n
        /\ send_pending' = FALSE
        /\ completed' = TRUE
        /\ reported_bytes' = bytes_written + n
        /\ UNCHANGED <<last_send_len, error>>

\* ─── Kernel returns error ────────────────────────────────────────
SendError ==
    /\ send_pending
    /\ ~completed
    /\ send_pending' = FALSE
    /\ completed' = TRUE
    /\ reported_bytes' = -1
    /\ error' = TRUE
    /\ UNCHANGED <<bytes_written, last_send_len>>

\* ─── Terminal ────────────────────────────────────────────────────
Done ==
    /\ completed
    /\ UNCHANGED vars

Next ==
    \/ PartialSend
    \/ FullSend
    \/ SendError
    \/ Done

Fairness == WF_vars(FullSend) /\ WF_vars(SendError)

Spec == Init /\ [][Next]_vars /\ Fairness

SafetyInv ==
    /\ TypeOK
    /\ NoBytesOverflow
    /\ CorrectReport
    /\ (send_pending /\ ~completed) => CorrectRemaining

\* ─── Liveness: write eventually completes ────────────────────────
WriteCompletes == <>completed

=============================================================================
