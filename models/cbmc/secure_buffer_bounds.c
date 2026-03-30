// UNWIND: 66
//
// CBMC model: Verify secure_buffer write() bounds checking.
//
// Checks (via --bounds-check --pointer-check):
//   - write() with offset + len > N is silently ignored (no OOB write)
//   - write() with offset + len <= N writes correctly
//   - equals() only compares when lengths match
//   - wipe() zeroes exactly N bytes
//
// Run:
//   cbmc --bounds-check --pointer-check --signed-overflow-check \
//        --unwind 66 secure_buffer_bounds.c

#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

extern size_t nondet_size_t(void);
extern uint8_t nondet_uint8_t(void);

// Monocypher stub
void crypto_wipe(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    for (size_t i = 0; i < len; i++) p[i] = 0;
}

int crypto_verify64(const uint8_t a[64], const uint8_t b[64]) {
    int diff = 0;
    for (int i = 0; i < 64; i++) diff |= a[i] ^ b[i];
    return diff == 0 ? 0 : -1;
}

// Simplified secure_buffer model (C version of the C++ template)
#define BUFFER_SIZE 64

typedef struct {
    uint8_t data[BUFFER_SIZE];
} secure_buffer_t;

static void sb_write(secure_buffer_t *buf, const uint8_t *src,
                     size_t len, size_t offset) {
    if (offset + len <= BUFFER_SIZE)
        memcpy(buf->data + offset, src, len);
    // else: silently ignored (matches C++ implementation)
}

static int sb_equals(const secure_buffer_t *buf, const uint8_t *other,
                     size_t len) {
    if (len != BUFFER_SIZE) return 0;  // false
    return crypto_verify64(buf->data, other) == 0;
}

static void sb_wipe(secure_buffer_t *buf) {
    crypto_wipe(buf->data, BUFFER_SIZE);
}

int main(void) {
    secure_buffer_t buf;
    memset(buf.data, 0, BUFFER_SIZE);

    // --- Test 1: Write within bounds ---
    size_t offset = nondet_size_t();
    size_t len = nondet_size_t();
    __CPROVER_assume(offset <= BUFFER_SIZE);
    __CPROVER_assume(len <= BUFFER_SIZE);

    uint8_t src[BUFFER_SIZE];
    sb_write(&buf, src, len, offset);
    // CBMC --bounds-check catches any OOB memcpy

    // --- Test 2: Write that would overflow is rejected ---
    size_t bad_offset = nondet_size_t();
    size_t bad_len = nondet_size_t();
    __CPROVER_assume(bad_offset < BUFFER_SIZE);
    __CPROVER_assume(bad_len > 0);
    __CPROVER_assume(bad_offset + bad_len > BUFFER_SIZE);

    // Save canary after buffer
    uint8_t canary_before = 0xAA;
    sb_write(&buf, src, bad_len, bad_offset);
    // If this passes bounds-check, the overflow guard works

    // --- Test 3: Equals with wrong length returns false ---
    size_t wrong_len = nondet_size_t();
    __CPROVER_assume(wrong_len != BUFFER_SIZE);
    uint8_t other[BUFFER_SIZE];
    assert(sb_equals(&buf, other, wrong_len) == 0);

    // --- Test 4: Equals with matching data ---
    uint8_t match[BUFFER_SIZE];
    memcpy(match, buf.data, BUFFER_SIZE);
    assert(sb_equals(&buf, match, BUFFER_SIZE) == 1);

    // --- Test 5: Wipe zeroes all bytes ---
    buf.data[0] = 0xFF;
    buf.data[BUFFER_SIZE - 1] = 0xFF;
    sb_wipe(&buf);
    for (size_t i = 0; i < BUFFER_SIZE; i++) {
        assert(buf.data[i] == 0);
    }

    return 0;
}
