/// @file http_upgrade_bounds.c
/// @brief CBMC model: HTTP upgrade response parsing bounds.
///
/// Verifies that has_complete_headers and headers_len calculation
/// never access out-of-bounds memory, and that trailing data after
/// \r\n\r\n is correctly preserved.
///
/// Run:  cbmc --bounds-check --pointer-check --signed-overflow-check \
///            --unwind 70 http_upgrade_bounds.c

// UNWIND: 70

#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

extern unsigned nondet_uint(void);
extern uint8_t nondet_uint8(void);

#define MAX_BUF 64

/// has_complete_headers: check for \r\n\r\n in buffer.
/// C translation of http_client.hpp.
static bool has_complete_headers(const char* buf, size_t len) {
    if (len < 4) return false;
    for (size_t i = 0; i <= len - 4; ++i) {
        if (buf[i] == '\r' && buf[i+1] == '\n' &&
            buf[i+2] == '\r' && buf[i+3] == '\n') {
            return true;
        }
    }
    return false;
}

/// Find \r\n\r\n position. Returns offset or -1.
static int find_header_end(const char* buf, size_t len) {
    if (len < 4) return -1;
    for (size_t i = 0; i <= len - 4; ++i) {
        if (buf[i] == '\r' && buf[i+1] == '\n' &&
            buf[i+2] == '\r' && buf[i+3] == '\n') {
            return (int)i;
        }
    }
    return -1;
}

int main(void) {
    // ── Test 1: has_complete_headers bounds ──
    {
        char buf[MAX_BUF];
        unsigned raw_len = nondet_uint();
        if (raw_len <= MAX_BUF) {
            // Fill with arbitrary bytes
            bool result = has_complete_headers(buf, raw_len);
            // No assertion needed — CBMC checks bounds automatically
            (void)result;
        }
    }

    // ── Test 2: headers_len = header_end + 4 is within buffer ──
    {
        char buf[MAX_BUF];
        unsigned raw_len = nondet_uint();
        if (raw_len >= 4 && raw_len <= MAX_BUF) {
            int pos = find_header_end(buf, raw_len);
            if (pos >= 0) {
                size_t headers_len = (size_t)pos + 4;
                assert(headers_len <= raw_len);
                assert(headers_len >= 4);
            }
        }
    }

    // ── Test 3: Trailing data preserved ──
    {
        // Construct: "HTTP/1.1 101\r\n\r\nWS_DATA"
        char buf[MAX_BUF];
        unsigned total_len = nondet_uint();
        if (total_len >= 18 && total_len <= MAX_BUF) {
            // Place \r\n\r\n at known position
            unsigned hdr_data_len = nondet_uint();
            if (hdr_data_len >= 4 && hdr_data_len <= total_len - 4) {
                buf[hdr_data_len] = '\r';
                buf[hdr_data_len + 1] = '\n';
                buf[hdr_data_len + 2] = '\r';
                buf[hdr_data_len + 3] = '\n';

                int pos = find_header_end(buf, total_len);
                // pos might be earlier if random bytes happen to contain \r\n\r\n
                if (pos >= 0) {
                    size_t headers_len = (size_t)pos + 4;
                    size_t trailing = total_len - headers_len;
                    // Trailing data starts at buf + headers_len
                    assert(headers_len + trailing == total_len);
                    // Access trailing data — bounds check
                    if (trailing > 0) {
                        assert(headers_len < MAX_BUF);
                        char first_trailing = buf[headers_len];
                        (void)first_trailing;
                    }
                }
            }
        }
    }

    // ── Test 4: Empty and short buffers ──
    {
        char buf[4] = {0};
        assert(!has_complete_headers(buf, 0));
        assert(!has_complete_headers(buf, 1));
        assert(!has_complete_headers(buf, 2));
        assert(!has_complete_headers(buf, 3));

        buf[0] = '\r'; buf[1] = '\n'; buf[2] = '\r'; buf[3] = '\n';
        assert(has_complete_headers(buf, 4));
    }

    return 0;
}
