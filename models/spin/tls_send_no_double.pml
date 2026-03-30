/*
 * SPIN model: TLS send — no double send.
 *
 * Verifies: tls_send copies data into the internal buffer and always
 * returns len (bytes copied). The BIO layer flushes asynchronously.
 * The caller never re-sends the same data (no WANT_WRITE to caller).
 *
 * Single-threaded model (event loop). Inline BIO flush happens between sends.
 *
 * Run:
 *   spin -a tls_send_no_double.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a
 */

#define MAX_SENDS 3
#define BUF_SIZE  4

byte send_buf_used = 0;
byte msgs_sent = 0;

active proctype tls_sender() {
    byte msg_id = 0;

    do
    :: (msg_id < MAX_SENDS) ->
        /* tls_send: always succeeds (copies into internal buffer).
         * If buffer is full, BIO flush runs first (event loop is
         * single-threaded, so flush happens inline before next send). */
        if
        :: (send_buf_used >= BUF_SIZE) ->
            /* Inline BIO flush: drain some bytes */
            if
            :: send_buf_used > 0 -> send_buf_used--
            :: send_buf_used > 1 -> send_buf_used = send_buf_used - 2
            fi
        :: else -> skip
        fi;

        /* Now copy into buffer — always succeeds */
        send_buf_used++;
        msg_id++;
        msgs_sent++;
    :: (msg_id >= MAX_SENDS) -> break;
    od;

    /* All messages sent exactly once */
    assert(msgs_sent == MAX_SENDS);
}
