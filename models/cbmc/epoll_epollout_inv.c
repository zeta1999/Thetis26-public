/*
 * CBMC model: epoll EPOLLOUT management invariant.
 *
 * Cross-check of TLA+ epoll_epollout.tla model.
 *
 * Verifies:
 * 1. EPOLLOUT is enabled iff there are pending connects or writes for the fd.
 * 2. After all pending connects/writes complete, EPOLLOUT is cleared.
 * 3. EPOLLERR drains all pending reads and writes (L2 fix).
 * 4. No spurious EPOLLOUT wakeups (M5 fix).
 *
 * Run:
 *   cbmc epoll_epollout_inv.c --unwind 6 --bounds-check --pointer-check
 */

#include <stdbool.h>
#include <assert.h>

/* Model state */
#define MAX_PENDING 3

typedef struct {
    bool pending_connects[MAX_PENDING];
    bool pending_writes[MAX_PENDING];
    bool pending_reads[MAX_PENDING];
    bool epollout_enabled;
    int  num_connects;
    int  num_writes;
    int  num_reads;
} epoll_state;

/* Check if any pending connects or writes exist */
static bool has_pending_output(const epoll_state *s) {
    for (int i = 0; i < MAX_PENDING; i++) {
        if (s->pending_connects[i] || s->pending_writes[i])
            return true;
    }
    return false;
}

/* ensure_epollout: add EPOLLOUT to fd events */
static void ensure_epollout(epoll_state *s) {
    s->epollout_enabled = true;
}

/* maybe_clear_epollout: remove EPOLLOUT if no pending output ops */
static void maybe_clear_epollout(epoll_state *s) {
    if (!has_pending_output(s))
        s->epollout_enabled = false;
}

/* submit_connect: queue a connect and enable EPOLLOUT */
static void submit_connect(epoll_state *s, int idx) {
    assert(idx >= 0 && idx < MAX_PENDING);
    s->pending_connects[idx] = true;
    s->num_connects++;
    ensure_epollout(s);
}

/* submit_write: queue a write and enable EPOLLOUT */
static void submit_write(epoll_state *s, int idx) {
    assert(idx >= 0 && idx < MAX_PENDING);
    s->pending_writes[idx] = true;
    s->num_writes++;
    ensure_epollout(s);
}

/* submit_read: queue a read (no EPOLLOUT change) */
static void submit_read(epoll_state *s, int idx) {
    assert(idx >= 0 && idx < MAX_PENDING);
    s->pending_reads[idx] = true;
    s->num_reads++;
}

/* complete_connect: handle EPOLLOUT for connect completion */
static void complete_connect(epoll_state *s, int idx) {
    assert(idx >= 0 && idx < MAX_PENDING);
    if (s->pending_connects[idx]) {
        s->pending_connects[idx] = false;
        maybe_clear_epollout(s);
    }
}

/* complete_write: handle EPOLLOUT for write completion */
static void complete_write(epoll_state *s, int idx) {
    assert(idx >= 0 && idx < MAX_PENDING);
    if (s->pending_writes[idx]) {
        s->pending_writes[idx] = false;
        maybe_clear_epollout(s);
    }
}

/* error_drain: EPOLLERR drains all pending reads and writes (L2 fix) */
static void error_drain(epoll_state *s) {
    for (int i = 0; i < MAX_PENDING; i++) {
        s->pending_reads[i] = false;
        s->pending_writes[i] = false;
        s->pending_connects[i] = false;
    }
    maybe_clear_epollout(s);
}

int main(void) {
    epoll_state s = {0};

    /* Invariant 0: initially EPOLLOUT is disabled */
    assert(!s.epollout_enabled);
    assert(!has_pending_output(&s));

    /* Test 1: submit_connect enables EPOLLOUT */
    submit_connect(&s, 0);
    assert(s.epollout_enabled);
    assert(has_pending_output(&s));

    /* Test 2: completing connect with no other pending clears EPOLLOUT */
    complete_connect(&s, 0);
    assert(!s.epollout_enabled);
    assert(!has_pending_output(&s));

    /* Test 3: submit_write enables EPOLLOUT */
    submit_write(&s, 0);
    assert(s.epollout_enabled);

    /* Test 4: submit_read does NOT affect EPOLLOUT */
    bool before = s.epollout_enabled;
    submit_read(&s, 0);
    assert(s.epollout_enabled == before);

    /* Test 5: completing write clears EPOLLOUT */
    complete_write(&s, 0);
    assert(!s.epollout_enabled);

    /* Test 6: multiple pending — EPOLLOUT stays until all complete */
    submit_connect(&s, 0);
    submit_write(&s, 1);
    assert(s.epollout_enabled);

    complete_connect(&s, 0);
    assert(s.epollout_enabled); /* write still pending */

    complete_write(&s, 1);
    assert(!s.epollout_enabled); /* both done */

    /* Test 7: error_drain clears everything (L2 fix) */
    submit_connect(&s, 0);
    submit_write(&s, 1);
    submit_read(&s, 2);
    assert(s.epollout_enabled);

    error_drain(&s);
    assert(!s.epollout_enabled);
    assert(!has_pending_output(&s));
    for (int i = 0; i < MAX_PENDING; i++) {
        assert(!s.pending_reads[i]);
        assert(!s.pending_writes[i]);
        assert(!s.pending_connects[i]);
    }

    /* Test 8: Symbolic exploration — nondet sequence of operations */
    epoll_state sym = {0};
    int num_ops;
    __CPROVER_assume(num_ops >= 1 && num_ops <= 4);

    for (int op = 0; op < num_ops; op++) {
        int action;
        int slot;
        __CPROVER_assume(slot >= 0 && slot < MAX_PENDING);
        __CPROVER_assume(action >= 0 && action <= 4);

        switch (action) {
        case 0: submit_connect(&sym, slot); break;
        case 1: submit_write(&sym, slot); break;
        case 2: submit_read(&sym, slot); break;
        case 3: complete_connect(&sym, slot); break;
        case 4: complete_write(&sym, slot); break;
        }

        /* INVARIANT: EPOLLOUT ↔ has_pending_output */
        assert(sym.epollout_enabled == has_pending_output(&sym));
    }

    return 0;
}
