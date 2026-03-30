/*
 * SPIN model: WebSocket client auto-reconnect state machine.
 *
 * Verifies that the ws_client reconnection logic:
 * 1. Eventually reconnects after transient failures (liveness)
 * 2. Never enters an invalid state (safety)
 * 3. User close() permanently disables reconnection
 * 4. Exponential backoff is bounded (never exceeds max)
 *
 * Maps to ws_client.hpp: connect(), close(), on_error(),
 * schedule_reconnect(), on_reconnect_timer().
 *
 * Run:
 *   spin -a ws_reconnect.pml
 *   cc -O2 -DMEMLIM=1024 -o pan pan.c
 *   ./pan -a
 */

#define MAX_RETRIES   5
#define MAX_BACKOFF   4   /* Models 30s cap */

/* States matching ws_client::ws_state */
mtype = { disconnected, connecting, connected, closing };
mtype state = disconnected;

bool reconnect_enabled = true;
bool user_closed = false;
byte backoff = 1;
byte retry_count = 0;
byte connect_count = 0;

/* Network: nondeterministic success/failure */
bool net_ok;

active proctype ws_client() {
    do
    :: (state == disconnected && reconnect_enabled && !user_closed
        && retry_count < MAX_RETRIES) ->
        /* schedule_reconnect → timer fires → do_connect */
        state = connecting;
        connect_count++;

        /* Nondeterministic: connection succeeds or fails */
        if
        :: true -> net_ok = true;
        :: true -> net_ok = false;
        fi;

        if
        :: (net_ok) ->
            state = connected;
            backoff = 1;       /* Reset backoff on success */
            retry_count = 0;
        :: (!net_ok) ->
            state = disconnected;
            retry_count++;
            /* Exponential backoff (bounded) */
            if
            :: (backoff < MAX_BACKOFF) -> backoff = backoff * 2;
            :: (backoff >= MAX_BACKOFF) -> skip;  /* capped */
            fi;
        fi;

    :: (state == connected) ->
        /* Connection drops (server error, network failure) */
        if
        :: true ->
            /* Transient error → reconnect if enabled */
            state = disconnected;
        :: true ->
            /* User calls close() — atomic to match single-threaded event loop */
            atomic {
                state = closing;
                user_closed = true;
                reconnect_enabled = false;
            }
        :: true ->
            /* Stay connected (normal operation) */
            skip;
        fi;

    :: (state == closing) ->
        state = disconnected;
        /* Permanently disconnected after user close */
        break;

    :: (state == disconnected && user_closed) ->
        /* User closed — must not reconnect */
        break;

    :: (state == disconnected && retry_count >= MAX_RETRIES) ->
        /* Exhausted retries — give up */
        reconnect_enabled = false;
        break;
    od;
}

/* Safety: state is always valid */
ltl valid_state {
    [] (state == disconnected || state == connecting ||
        state == connected || state == closing)
}

/* Safety: backoff never exceeds maximum */
ltl bounded_backoff {
    [] (backoff <= MAX_BACKOFF)
}

/* Safety: user close permanently disables reconnect */
ltl close_disables_reconnect {
    [] (user_closed -> [] !reconnect_enabled)
}

/* Liveness: if reconnect is enabled and network eventually works,
   the client eventually connects (under fairness) */
ltl eventual_connect {
    [] (reconnect_enabled -> <> (state == connected ||
                                  retry_count >= MAX_RETRIES ||
                                  user_closed))
}
