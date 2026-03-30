/*
 * GenMC model: ring_buffer_v4 UNKNOWN->SPSC transition (BUG-12 fix).
 *
 * EXPECTED FAILURE — GenMC finds assertion violation because bounded retries
 * are insufficient under C11's full exploration. The real code uses unbounded
 * spin-waits which are correct on hardware but unsupported by GenMC.
 * Verified by TLA+ (ring_buffer_v4_spsc_mpmc.tla) and SPIN equivalents.
 *
 * Models the critical interleaving that caused BUG-12:
 *   1. Mode starts UNKNOWN (both threads use MPMC path).
 *   2. MPMC push increments tail_ via fetch_add(relaxed) BEFORE
 *      writing data or setting slot state to FULL.
 *   3. Mode transitions to SPSC after both sides register.
 *   4. SPSC pop sees the incremented tail, reads the slot — must
 *      wait for FULL state before reading data.
 *
 * The fix: SPSC pop waits for slot state == FULL before reading data
 * (acquire load), bridging the MPMC→SPSC gap.
 *
 * Simplified for GenMC: N=2 capacity, 2 items, bounded retries.
 *
 * Run: genmc -- ring_buffer_v4_transition.c
 */

#include <stdatomic.h>
#include <assert.h>
#include <stdint.h>
#include <pthread.h>

/* ── Parameters (minimized for GenMC) ─────────────────────────── */

#define N       2
#define MASK    (N - 1)
#define ITEMS   2       /* Reduced from 4 to avoid state explosion */
#define MAX_RETRY 8     /* Bounded retries instead of unbounded spin */

/* Phase encoding */
#define PHASE_EMPTY   0
#define PHASE_CLAIMED 1
#define PHASE_FULL    2

static uint32_t make_state(uint32_t cycle, uint32_t idx, uint32_t phase) {
    return 3 * (cycle * N + idx) + phase;
}

/* ── Mode detection ───────────────────────────────────────────── */

#define MODE_UNKNOWN 0
#define MODE_SPSC    1
#define MODE_MPMC    2

_Atomic uint32_t mode;
_Atomic uint32_t push_owner;
_Atomic uint32_t pop_owner;

/* ── Ring buffer state ────────────────────────────────────────── */

_Atomic uint32_t head;
_Atomic uint32_t tail;
_Atomic uint32_t slot_state[N];
_Atomic uint32_t slot_data[N];

uint32_t cached_head;
uint32_t cached_tail;

/* ── Verification ─────────────────────────────────────────────── */

_Atomic uint32_t popped[ITEMS];
_Atomic uint32_t pop_count;

/* ── Mode detection (mirrors ring_buffer_v4.hpp) ──────────────── */

static void detect_push_mode(uint32_t tid) {
    uint32_t m = atomic_load_explicit(&mode, memory_order_relaxed);
    if (m == MODE_MPMC) return;

    uint32_t me = tid + 1;
    uint32_t owner = atomic_load_explicit(&push_owner, memory_order_relaxed);

    if (owner == 0) {
        uint32_t expected = 0;
        if (!atomic_compare_exchange_strong_explicit(&push_owner, &expected, me,
                memory_order_relaxed, memory_order_relaxed)) {
            if (expected != me) {
                atomic_store_explicit(&mode, MODE_MPMC, memory_order_relaxed);
                return;
            }
        }
    } else if (owner != me) {
        atomic_store_explicit(&mode, MODE_MPMC, memory_order_relaxed);
        return;
    }

    if (m == MODE_UNKNOWN &&
        atomic_load_explicit(&pop_owner, memory_order_relaxed) != 0) {
        uint32_t exp = MODE_UNKNOWN;
        atomic_compare_exchange_strong_explicit(&mode, &exp, MODE_SPSC,
            memory_order_relaxed, memory_order_relaxed);
    }
}

static void detect_pop_mode(uint32_t tid) {
    uint32_t m = atomic_load_explicit(&mode, memory_order_relaxed);
    if (m == MODE_MPMC) return;

    uint32_t me = tid + 1;
    uint32_t owner = atomic_load_explicit(&pop_owner, memory_order_relaxed);

    if (owner == 0) {
        uint32_t expected = 0;
        if (!atomic_compare_exchange_strong_explicit(&pop_owner, &expected, me,
                memory_order_relaxed, memory_order_relaxed)) {
            if (expected != me) {
                atomic_store_explicit(&mode, MODE_MPMC, memory_order_relaxed);
                return;
            }
        }
    } else if (owner != me) {
        atomic_store_explicit(&mode, MODE_MPMC, memory_order_relaxed);
        return;
    }

    if (m == MODE_UNKNOWN &&
        atomic_load_explicit(&push_owner, memory_order_relaxed) != 0) {
        uint32_t exp = MODE_UNKNOWN;
        atomic_compare_exchange_strong_explicit(&mode, &exp, MODE_SPSC,
            memory_order_relaxed, memory_order_relaxed);
    }
}

/* ── SPSC push (BUG-10 fix: wait for slot release) ────────────── */

static int spsc_push(uint32_t value) {
    uint32_t t = atomic_load_explicit(&tail, memory_order_relaxed);
    if (t - cached_head >= N) {
        cached_head = atomic_load_explicit(&head, memory_order_acquire);
        if (t - cached_head >= N)
            return 0;
    }
    uint32_t idx = t & MASK;
    uint32_t cycle = t / N;
    uint32_t st_empty = make_state(cycle, idx, PHASE_EMPTY);

    /* Wait for slot to be released — handles in-flight mpmc_pop
       during UNKNOWN→SPSC transition (bounded for GenMC). */
    for (int spin = 0; spin < MAX_RETRY; ++spin) {
        if (atomic_load_explicit(&slot_state[idx], memory_order_acquire) == st_empty)
            goto slot_ready;
    }
    return 0;  /* Retry later (GenMC bounded) */

slot_ready:
    atomic_store_explicit(&slot_data[idx], value, memory_order_relaxed);
    atomic_store_explicit(&slot_state[idx],
        make_state(cycle, idx, PHASE_FULL), memory_order_relaxed);
    atomic_store_explicit(&tail, t + 1, memory_order_release);
    return 1;
}

/* ── SPSC pop (BUG-10 fix: reset state + bounded wait for FULL) ── */

static int spsc_pop(uint32_t *out) {
    uint32_t h = atomic_load_explicit(&head, memory_order_relaxed);
    if (h >= cached_tail) {
        cached_tail = atomic_load_explicit(&tail, memory_order_acquire);
        if (h >= cached_tail)
            return 0;
    }
    uint32_t idx = h & MASK;
    uint32_t cycle = h / N;
    uint32_t st_full = make_state(cycle, idx, PHASE_FULL);

    /* Bounded wait for FULL (handles in-flight MPMC push) */
    for (int spin = 0; spin < MAX_RETRY; ++spin) {
        if (atomic_load_explicit(&slot_state[idx], memory_order_acquire) == st_full) {
            *out = atomic_load_explicit(&slot_data[idx], memory_order_relaxed);
            /* Reset state for next cycle — prevents stale state at
               wrap-around and ensures spsc_push can detect slot release. */
            atomic_store_explicit(&slot_state[idx],
                make_state(cycle + 1, idx, PHASE_EMPTY), memory_order_release);
            atomic_store_explicit(&head, h + 1, memory_order_release);
            return 1;
        }
    }
    return 0;  /* Retry later */
}

/* ── MPMC push (v3 FAA protocol) ──────────────────────────────── */

static int mpmc_push(uint32_t value) {
    uint32_t h = atomic_load_explicit(&head, memory_order_relaxed);
    uint32_t t = atomic_load_explicit(&tail, memory_order_relaxed);
    if ((int32_t)(t - h) >= (int32_t)N)
        return 0;

    uint32_t pos = atomic_fetch_add_explicit(&tail, 1, memory_order_relaxed);
    uint32_t cycle = pos / N;
    uint32_t idx = pos & MASK;

    uint32_t st_empty   = make_state(cycle, idx, PHASE_EMPTY);
    uint32_t st_claimed = make_state(cycle, idx, PHASE_CLAIMED);
    uint32_t st_full    = make_state(cycle, idx, PHASE_FULL);

    for (int spin = 0; spin < MAX_RETRY; ++spin) {
        uint32_t s = atomic_load_explicit(&slot_state[idx], memory_order_acquire);
        if (s == st_empty) {
            uint32_t exp = st_empty;
            if (atomic_compare_exchange_strong_explicit(&slot_state[idx],
                    &exp, st_claimed,
                    memory_order_acquire, memory_order_relaxed)) {
                atomic_store_explicit(&slot_data[idx], value, memory_order_relaxed);
                atomic_store_explicit(&slot_state[idx], st_full,
                    memory_order_release);
                return 1;
            }
        }
        if (s > st_empty)
            return 0;
    }
    return 0;
}

/* ── MPMC pop (v3 FAA protocol) ───────────────────────────────── */

static int mpmc_pop(uint32_t *out) {
    uint32_t h = atomic_load_explicit(&head, memory_order_relaxed);
    uint32_t t = atomic_load_explicit(&tail, memory_order_relaxed);
    if (h >= t)
        return 0;

    uint32_t pos = atomic_fetch_add_explicit(&head, 1, memory_order_relaxed);
    uint32_t cycle = pos / N;
    uint32_t idx = pos & MASK;

    uint32_t st_full    = make_state(cycle, idx, PHASE_FULL);
    uint32_t next_empty = make_state(cycle + 1, idx, PHASE_EMPTY);

    for (int spin = 0; spin < MAX_RETRY; ++spin) {
        uint32_t s = atomic_load_explicit(&slot_state[idx], memory_order_acquire);
        if (s == st_full) {
            *out = atomic_load_explicit(&slot_data[idx], memory_order_relaxed);
            atomic_store_explicit(&slot_state[idx], next_empty,
                memory_order_release);
            return 1;
        }
        if (s > st_full)
            return 0;
    }
    return 0;
}

/* ── Producer ─────────────────────────────────────────────────── */

void *producer(void *arg) {
    (void)arg;

    for (uint32_t i = 1; i <= ITEMS; ++i) {
        detect_push_mode(0);

        int ok = 0;
        for (int retry = 0; retry < MAX_RETRY && !ok; ++retry) {
            uint32_t m = atomic_load_explicit(&mode, memory_order_relaxed);
            if (m == MODE_SPSC)
                ok = spsc_push(i);
            else
                ok = mpmc_push(i);
        }
        assert(ok);  /* Must succeed within bounded retries */
    }
    return NULL;
}

/* ── Consumer ─────────────────────────────────────────────────── */

void *consumer(void *arg) {
    (void)arg;

    for (uint32_t i = 0; i < ITEMS; ++i) {
        detect_pop_mode(1);

        uint32_t val = 0;
        int ok = 0;
        for (int retry = 0; retry < MAX_RETRY && !ok; ++retry) {
            uint32_t m = atomic_load_explicit(&mode, memory_order_relaxed);
            if (m == MODE_SPSC)
                ok = spsc_pop(&val);
            else
                ok = mpmc_pop(&val);
        }
        assert(ok);

        uint32_t idx = atomic_fetch_add_explicit(&pop_count, 1, memory_order_relaxed);
        atomic_store_explicit(&popped[idx], val, memory_order_relaxed);
    }
    return NULL;
}

/* ── Main ─────────────────────────────────────────────────────── */

int main(void) {
    atomic_store_explicit(&mode, MODE_UNKNOWN, memory_order_relaxed);
    atomic_store_explicit(&push_owner, 0, memory_order_relaxed);
    atomic_store_explicit(&pop_owner, 0, memory_order_relaxed);
    atomic_store_explicit(&head, 0, memory_order_relaxed);
    atomic_store_explicit(&tail, 0, memory_order_relaxed);
    atomic_store_explicit(&pop_count, 0, memory_order_relaxed);
    cached_head = 0;
    cached_tail = 0;

    for (int i = 0; i < N; ++i) {
        atomic_store_explicit(&slot_state[i],
            make_state(0, (uint32_t)i, PHASE_EMPTY), memory_order_relaxed);
        atomic_store_explicit(&slot_data[i], 0, memory_order_relaxed);
    }

    for (int i = 0; i < ITEMS; ++i)
        atomic_store_explicit(&popped[i], 0, memory_order_relaxed);

    pthread_t t1, t2;
    pthread_create(&t1, NULL, producer, NULL);
    pthread_create(&t2, NULL, consumer, NULL);
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);

    /* Verify: all items popped in FIFO order */
    assert(atomic_load_explicit(&pop_count, memory_order_relaxed) == ITEMS);
    for (uint32_t i = 0; i < ITEMS; ++i) {
        uint32_t val = atomic_load_explicit(&popped[i], memory_order_relaxed);
        assert(val == i + 1);
    }

    return 0;
}
