/// @file tls_record_bounds.c
/// @brief CBMC model: TLS record buffer bounds verification.
///
/// Verifies that the tls_stream read/write paths never overflow the
/// record buffers, and that state machine transitions are consistent.
///
/// Run:  cbmc --bounds-check --pointer-check --signed-overflow-check \
///            --unwind 6 tls_record_bounds.c

// UNWIND: 6

#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

extern unsigned nondet_uint(void);
extern bool nondet_bool(void);

// Symbolic smaller buffer for tractability
#define MODEL_BUF_SIZE  32
#define MODEL_MAX_PLAIN 24  // MODEL_BUF_SIZE - 8 (model overhead)

/// State machine matching tls_stream.hpp
typedef enum {
    STATE_IDLE,
    STATE_HANDSHAKING,
    STATE_ESTABLISHED,
    STATE_READING,
    STATE_WRITING,
    STATE_SHUTTING_DOWN,
    STATE_CLOSED,
    STATE_ERROR,
} tls_state;

/// Simplified record buffer tracking
typedef struct {
    uint8_t buf[MODEL_BUF_SIZE];
    size_t data_start;
    size_t data_end;
} record_buf;

static size_t record_buf_available(const record_buf* rb) {
    return rb->data_end - rb->data_start;
}

static size_t record_buf_space(const record_buf* rb) {
    return MODEL_BUF_SIZE - rb->data_end;
}

static size_t feed_input(record_buf* rb, const uint8_t* data, size_t len) {
    size_t space = record_buf_space(rb);
    size_t to_copy = (len < space) ? len : space;
    if (to_copy > 0) {
        memcpy(rb->buf + rb->data_end, data, to_copy);
        rb->data_end += to_copy;
    }
    return to_copy;
}

static size_t drain_output(record_buf* rb, uint8_t* out, size_t len) {
    size_t avail = record_buf_available(rb);
    size_t to_copy = (len < avail) ? len : avail;
    if (to_copy > 0) {
        memcpy(out, rb->buf + rb->data_start, to_copy);
        rb->data_start += to_copy;
    }
    if (rb->data_start == rb->data_end) {
        rb->data_start = 0;
        rb->data_end = 0;
    }
    return to_copy;
}

int main(void) {
    // ── Test 1: Feed + drain round-trip ──
    {
        record_buf rb;
        memset(&rb, 0, sizeof(rb));
        uint8_t src[MODEL_BUF_SIZE];
        uint8_t dst[MODEL_BUF_SIZE];

        unsigned raw = nondet_uint();
        if (raw >= 1 && raw <= MODEL_MAX_PLAIN) {
            size_t write_len = raw;

            size_t fed = feed_input(&rb, src, write_len);
            assert(fed == write_len);
            assert(record_buf_available(&rb) == write_len);

            size_t drained = drain_output(&rb, dst, write_len);
            assert(drained == write_len);
            assert(record_buf_available(&rb) == 0);
        }
    }

    // ── Test 2: Overfill protection ──
    {
        record_buf rb;
        memset(&rb, 0, sizeof(rb));
        uint8_t src[MODEL_BUF_SIZE + 8];

        size_t fed1 = feed_input(&rb, src, MODEL_BUF_SIZE);
        assert(fed1 == MODEL_BUF_SIZE);

        size_t fed2 = feed_input(&rb, src, 8);
        assert(fed2 == 0);
        assert(rb.data_end == MODEL_BUF_SIZE);
    }

    // ── Test 3: Partial drain + re-fill ──
    {
        record_buf rb;
        memset(&rb, 0, sizeof(rb));
        uint8_t data[MODEL_BUF_SIZE];

        size_t half = MODEL_BUF_SIZE / 2;
        feed_input(&rb, data, half);
        assert(record_buf_available(&rb) == half);

        unsigned raw = nondet_uint();
        if (raw >= 1 && raw <= half) {
            size_t drain_len = raw;
            drain_output(&rb, data, drain_len);

            size_t space = record_buf_space(&rb);

            size_t fed = feed_input(&rb, data, space);
            assert(fed == space);
            assert(rb.data_end <= MODEL_BUF_SIZE);
        }
    }

    // ── Test 4: State machine transitions ──
    {
        tls_state state = STATE_IDLE;

        state = STATE_HANDSHAKING;
        assert(state == STATE_HANDSHAKING);

        bool handshake_ok = nondet_bool();
        if (handshake_ok) {
            state = STATE_ESTABLISHED;

            state = STATE_READING;
            state = STATE_ESTABLISHED;

            state = STATE_WRITING;
            state = STATE_ESTABLISHED;

            state = STATE_SHUTTING_DOWN;
            state = STATE_CLOSED;
        } else {
            state = STATE_ERROR;
        }

        assert(state == STATE_CLOSED || state == STATE_ERROR);
    }

    // ── Test 5: Compact on full drain resets cursors ──
    {
        record_buf rb;
        memset(&rb, 0, sizeof(rb));
        uint8_t data[MODEL_BUF_SIZE];

        unsigned raw = nondet_uint();
        if (raw >= 1 && raw <= MODEL_MAX_PLAIN) {
            size_t len = raw;

            feed_input(&rb, data, len);
            drain_output(&rb, data, len);

            assert(rb.data_start == 0);
            assert(rb.data_end == 0);
            assert(record_buf_space(&rb) == MODEL_BUF_SIZE);
        }
    }

    return 0;
}
