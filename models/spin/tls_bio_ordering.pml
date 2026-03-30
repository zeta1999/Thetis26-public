/*
 * SPIN model: TLS BIO ordering — on_bio_send_complete skips resume_operation
 * when bio_recv_pending_ is true.
 *
 * Verifies: when a BIO send completes but a BIO recv is pending, we must NOT
 * call resume_operation (which would re-enter handshake/read prematurely).
 * Only when bio_recv_pending_ is false should resume_operation proceed.
 *
 * This is a cross-check of the TLA+ tls_stream_fsm.tla model, focusing
 * specifically on the BIO callback ordering property.
 *
 * Run:
 *   spin -a tls_bio_ordering.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a
 */

mtype = { idle, handshaking, established, reading, writing, closed, error };
mtype st = idle;

bool bio_recv_pending = false;
bool bio_send_pending = false;
bool resume_called = false;
bool premature_resume = false;

/* Event loop thread: drives TLS operations */
active proctype tls_event_loop() {
    st = handshaking;

    /* Handshake loop: BIO send + BIO recv interleave */
    byte round = 0;
    do
    :: (round < 3 && st == handshaking) ->
        if
        :: true ->
            /* mbedtls wants to send (WANT_WRITE) */
            bio_send_pending = true;
            bio_recv_pending = true; /* also need to read server response */
        :: true ->
            /* mbedtls wants to recv (WANT_READ) */
            bio_recv_pending = true;
        :: true ->
            /* Handshake done */
            st = established;
            break;
        fi;
        round++;

        /* Wait for BIO completions */
        do
        :: (bio_send_pending || bio_recv_pending) ->
            if
            :: bio_send_pending ->
                bio_send_pending = false;
                /* on_bio_send_complete: only resume if no recv pending */
                if
                :: bio_recv_pending ->
                    /* Correct: skip resume, wait for recv */
                    skip;
                :: !bio_recv_pending ->
                    resume_called = true;
                fi;
            :: bio_recv_pending ->
                bio_recv_pending = false;
                /* on_bio_recv_complete: always resume */
                resume_called = true;
            fi;
        :: (!bio_send_pending && !bio_recv_pending) -> break;
        od;

        resume_called = false;
    :: (round >= 3) -> st = established; break;
    od;

    /* Read/write phase */
    if
    :: (st == established) ->
        /* async_read: triggers BIO recv */
        st = reading;
        bio_recv_pending = true;
        bio_recv_pending = false;
        resume_called = true;
        st = established;
        resume_called = false;

        /* async_write: triggers BIO send */
        st = writing;
        bio_send_pending = true;
        bio_send_pending = false;
        resume_called = true;
        st = established;
        resume_called = false;

        st = closed;
    :: else -> st = error;
    fi;
}

/* Safety: resume_operation is never called while bio_recv_pending */
ltl no_premature_resume {
    [] !(resume_called && bio_recv_pending)
}

/* Liveness: stream terminates */
ltl terminates {
    <> (st == closed || st == error)
}
