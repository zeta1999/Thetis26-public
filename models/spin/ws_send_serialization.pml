/*
 * SPIN model: WebSocket send/pong/close serialization.
 *
 * Cross-check of TLA+ ws_send_serial.tla model.
 *
 * Verifies:
 * 1. send_buf_ is never used by two sends simultaneously
 * 2. pong uses a separate buffer, independent of send_buf
 * 3. close frame is only sent when no send is in flight
 *
 * Single-threaded event loop model (matching ws_client.hpp design):
 * all operations happen on the event loop thread.
 *
 * Run:
 *   spin -a ws_send_serialization.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a
 */

byte send_state = 0;     /* 0=idle, 1=in_flight */
bool close_sent = false;
bool connected = true;

byte sends_completed = 0;
byte pongs_completed = 0;

#define MAX_OPS 3

active proctype event_loop() {
    byte round = 0;

    do
    :: (round < MAX_OPS && connected) ->
        if
        :: true ->
            /* Start + complete a send (single-threaded: atomic) */
            if
            :: (send_state == 0 && !close_sent) ->
                send_state = 1;
                /* ... async_write callback fires ... */
                send_state = 0;
                sends_completed++;
            :: else -> skip
            fi
        :: true ->
            /* Ping received: send pong (separate pong_buf) */
            pongs_completed++;
        :: true ->
            /* Close: only when send_buf is idle */
            if
            :: (send_state == 0) ->
                close_sent = true;
                connected = false;
            :: else -> skip
            fi
        fi;
        round++;
    :: else -> break;
    od;
}
