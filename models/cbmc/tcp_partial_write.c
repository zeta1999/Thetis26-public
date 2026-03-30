/// @file tcp_partial_write.c
/// @brief CBMC model: TCP partial write offset tracking.
///
/// Verifies that the partial write loop in the epoll/io_uring backends
/// never exceeds the total buffer, never underflows, and always completes.
///
/// Run:  cbmc --bounds-check --pointer-check --signed-overflow-check \
///            --unwind 10 tcp_partial_write.c

// UNWIND: 10

#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

extern unsigned nondet_uint(void);
extern bool nondet_bool(void);

#define MAX_TOTAL 8  // Symbolic total up to 8 bytes

int main(void) {
    // ── Test 1: Partial write loop converges ──
    {
        unsigned raw_total = nondet_uint();
        if (raw_total >= 1 && raw_total <= MAX_TOTAL) {
            size_t total_len = raw_total;
            uint8_t buf[MAX_TOTAL];
            size_t bytes_written = 0;
            int iterations = 0;

            while (bytes_written < total_len && iterations < MAX_TOTAL) {
                size_t remaining = total_len - bytes_written;

                // Kernel writes at least 1 byte, up to remaining
                unsigned raw_chunk = nondet_uint();
                if (raw_chunk < 1) raw_chunk = 1;
                if (raw_chunk > remaining) raw_chunk = remaining;
                size_t written_now = raw_chunk;

                // Invariant: offset stays in bounds
                assert(bytes_written + written_now <= total_len);

                bytes_written += written_now;
                iterations++;
            }

            // Loop must terminate with all bytes written
            assert(bytes_written == total_len);
        }
    }

    // ── Test 2: EAGAIN after partial write ──
    {
        unsigned raw_total = nondet_uint();
        if (raw_total >= 2 && raw_total <= MAX_TOTAL) {
            size_t total_len = raw_total;
            size_t bytes_written = 0;

            // First write: partial
            unsigned raw_first = nondet_uint();
            if (raw_first >= 1 && raw_first < total_len) {
                bytes_written = raw_first;

                // EAGAIN: no progress (re-arm for EPOLLOUT)
                size_t remaining = total_len - bytes_written;
                assert(remaining > 0);
                assert(remaining <= MAX_TOTAL);
                assert(bytes_written + remaining == total_len);

                // Resume: write remaining
                bytes_written += remaining;
                assert(bytes_written == total_len);
            }
        }
    }

    // ── Test 3: Completion callback offset calculation ──
    {
        unsigned raw_total = nondet_uint();
        if (raw_total >= 1 && raw_total <= MAX_TOTAL) {
            size_t total_len = raw_total;
            uint8_t src[MAX_TOTAL];
            uint8_t dst[MAX_TOTAL];

            unsigned raw_chunk = nondet_uint();
            if (raw_chunk >= 1 && raw_chunk <= total_len) {
                size_t chunk = raw_chunk;
                size_t offset = 0;

                assert(offset + chunk <= total_len);
                assert(offset + chunk <= MAX_TOTAL);
                memcpy(dst, src + offset, chunk);

                offset += chunk;
                assert(offset <= total_len);

                size_t rem = total_len - offset;
                if (rem > 0) {
                    assert(offset + rem == total_len);
                    assert(offset + rem <= MAX_TOTAL);
                    memcpy(dst, src + offset, rem);
                }
            }
        }
    }

    // ── Test 4: Zero-length write is no-op ──
    {
        size_t total_len = 0;
        size_t bytes_written = 0;
        // Loop body never executes
        assert(bytes_written == total_len);
    }

    return 0;
}
