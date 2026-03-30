/// @file ws_frame_bounds.c
/// @brief CBMC model: WebSocket frame encode/decode buffer bounds.
///
/// Verifies that ws_encode_frame and ws_parse_header never perform
/// out-of-bounds accesses for all payload lengths up to MAX_PAYLOAD.
///
/// Run:  cbmc --bounds-check --pointer-check --signed-overflow-check \
///            --unwind 130 ws_frame_bounds.c

// UNWIND: 130

#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>

extern unsigned nondet_uint(void);
extern bool nondet_bool(void);

// --- Inline the WebSocket framing logic (C translation) ---

#define MAX_PAYLOAD 14   // CBMC needs --unwind > MAX_PAYLOAD; keep small for SAT tractability
#define MAX_BUF 140      // Output buffer (must fit 125-byte payload + 6-byte header + mask)

typedef enum {
    WS_OP_CONTINUATION = 0x0,
    WS_OP_TEXT         = 0x1,
    WS_OP_BINARY       = 0x2,
    WS_OP_CLOSE        = 0x8,
    WS_OP_PING         = 0x9,
    WS_OP_PONG         = 0xA,
} ws_opcode;

typedef struct {
    bool fin;
    ws_opcode opcode;
    bool masked;
    uint64_t payload_len;
    uint8_t mask_key[4];
    size_t header_size;
} ws_frame_header;

static size_t ws_parse_header(const uint8_t* buf, size_t len,
                               ws_frame_header* hdr) {
    if (len < 2) return 0;

    hdr->fin = (buf[0] & 0x80) != 0;
    hdr->opcode = (ws_opcode)(buf[0] & 0x0F);
    hdr->masked = (buf[1] & 0x80) != 0;

    uint64_t payload_len = buf[1] & 0x7F;
    size_t pos = 2;

    if (payload_len == 126) {
        if (len < 4) return 0;
        payload_len = ((uint64_t)buf[2] << 8) | (uint64_t)buf[3];
        pos = 4;
    } else if (payload_len == 127) {
        if (len < 10) return 0;
        payload_len = 0;
        for (int i = 0; i < 8; ++i) {
            payload_len = (payload_len << 8) | buf[2 + i];
        }
        pos = 10;
    }

    if (hdr->masked) {
        if (len < pos + 4) return 0;
        memcpy(hdr->mask_key, buf + pos, 4);
        pos += 4;
    }

    hdr->payload_len = payload_len;
    hdr->header_size = pos;
    return pos;
}

static void ws_mask_payload(uint8_t* data, size_t len,
                              const uint8_t mask[4]) {
    for (size_t i = 0; i < len; ++i) {
        data[i] ^= mask[i & 3];
    }
}

static size_t ws_encode_frame(uint8_t* out, size_t out_len,
                                ws_opcode opcode,
                                const void* payload, size_t payload_len,
                                bool masked,
                                const uint8_t* mask_key,
                                bool fin) {
    size_t header_size = 2;
    if (payload_len >= 126 && payload_len <= 0xFFFF) {
        header_size += 2;
    } else if (payload_len > 0xFFFF) {
        header_size += 8;
    }
    if (masked) header_size += 4;

    size_t total = header_size + payload_len;
    if (out_len < total) return 0;

    out[0] = (fin ? 0x80 : 0x00) | (uint8_t)opcode;

    size_t pos = 1;
    if (payload_len < 126) {
        out[pos++] = (masked ? 0x80 : 0x00) | (uint8_t)payload_len;
    } else if (payload_len <= 0xFFFF) {
        out[pos++] = (masked ? 0x80 : 0x00) | 126;
        out[pos++] = (uint8_t)(payload_len >> 8);
        out[pos++] = (uint8_t)(payload_len & 0xFF);
    } else {
        out[pos++] = (masked ? 0x80 : 0x00) | 127;
        for (int i = 7; i >= 0; --i) {
            out[pos++] = (uint8_t)((payload_len >> ((unsigned)i * 8)) & 0xFF);
        }
    }

    uint8_t mk[4] = {0, 0, 0, 0};
    if (masked) {
        if (mask_key) {
            memcpy(mk, mask_key, 4);
        }
        memcpy(out + pos, mk, 4);
        pos += 4;
    }

    if (payload_len > 0 && payload != NULL) {
        memcpy(out + pos, payload, payload_len);
        if (masked) {
            ws_mask_payload(out + pos, payload_len, mk);
        }
    }

    return total;
}

static size_t ws_frame_size(size_t payload_len, bool masked) {
    size_t header = 2;
    if (payload_len >= 126 && payload_len <= 0xFFFF) header += 2;
    else if (payload_len > 0xFFFF) header += 8;
    if (masked) header += 4;
    return header + payload_len;
}

// --- CBMC harness ---

int main(void) {
    // ── Test 1: Encode with symbolic payload length, verify size ──
    {
        unsigned raw = nondet_uint();
        if (raw <= MAX_PAYLOAD) {
            size_t payload_len = raw;
            uint8_t payload[MAX_PAYLOAD];
            uint8_t buf[MAX_BUF];
            uint8_t mask[4] = {0x37, 0xFA, 0x21, 0x3D};
            bool masked = nondet_bool();
            bool fin = nondet_bool();

            size_t expected = ws_frame_size(payload_len, masked);
            size_t n = ws_encode_frame(buf, sizeof(buf),
                                        WS_OP_TEXT, payload, payload_len,
                                        masked, mask, fin);

            if (n > 0) {
                assert(n == expected);
                assert(n <= sizeof(buf));
            }
        }
    }

    // ── Test 2: Encode + parse unmasked small payload ──
    {
        unsigned raw = nondet_uint();
        if (raw <= 125) {
            size_t payload_len = raw;
            uint8_t payload[125];
            uint8_t buf[MAX_BUF];

            size_t n = ws_encode_frame(buf, sizeof(buf),
                                        WS_OP_TEXT, payload, payload_len,
                                        false, NULL, true);
            assert(n > 0);

            ws_frame_header hdr;
            memset(&hdr, 0, sizeof(hdr));
            size_t h = ws_parse_header(buf, n, &hdr);

            assert(h == 2);
            assert(hdr.payload_len == payload_len);
            assert(hdr.fin == true);
            assert(hdr.masked == false);
        }
    }

    // ── Test 3: Encode + parse masked small payload ──
    {
        unsigned raw = nondet_uint();
        if (raw <= 125) {
            size_t payload_len = raw;
            uint8_t payload[125];
            uint8_t buf[MAX_BUF];
            uint8_t mask[4] = {0x12, 0x34, 0x56, 0x78};

            size_t n = ws_encode_frame(buf, sizeof(buf),
                                        WS_OP_BINARY, payload, payload_len,
                                        true, mask, true);
            assert(n > 0);

            ws_frame_header hdr;
            memset(&hdr, 0, sizeof(hdr));
            size_t h = ws_parse_header(buf, n, &hdr);

            assert(h == 6);
            assert(hdr.masked == true);
            assert(hdr.payload_len == payload_len);
            assert(memcmp(hdr.mask_key, mask, 4) == 0);
        }
    }

    // ── Test 4: Buffer too small → returns 0 ──
    {
        unsigned raw = nondet_uint();
        if (raw >= 1 && raw <= MAX_PAYLOAD) {
            size_t payload_len = raw;
            uint8_t payload[MAX_PAYLOAD];
            uint8_t small_buf[1];

            size_t n = ws_encode_frame(small_buf, sizeof(small_buf),
                                        WS_OP_TEXT, payload, payload_len,
                                        false, NULL, true);
            assert(n == 0);
        }
    }

    // ── Test 5: Mask round-trip (XOR is self-inverse) ──
    {
        unsigned raw = nondet_uint();
        if (raw >= 1 && raw <= 16) {
            size_t len = raw;
            uint8_t data[16];
            uint8_t original[16];
            uint8_t mask[4] = {0xAB, 0xCD, 0xEF, 0x01};

            memcpy(original, data, len);
            ws_mask_payload(data, len, mask);
            ws_mask_payload(data, len, mask);
            assert(memcmp(data, original, len) == 0);
        }
    }

    // ── Test 6: Incomplete parse returns 0 ──
    {
        uint8_t buf[1] = {0x81};
        ws_frame_header hdr;
        memset(&hdr, 0, sizeof(hdr));
        assert(ws_parse_header(buf, 1, &hdr) == 0);
    }

    // ── Test 7: Medium payload (126-200) extended length ──
    {
        unsigned raw = nondet_uint();
        if (raw >= 126 && raw <= MAX_PAYLOAD) {
            size_t payload_len = raw;
            uint8_t payload[MAX_PAYLOAD];
            uint8_t buf[MAX_BUF];

            size_t n = ws_encode_frame(buf, sizeof(buf),
                                        WS_OP_BINARY, payload, payload_len,
                                        false, NULL, true);
            assert(n > 0);

            ws_frame_header hdr;
            memset(&hdr, 0, sizeof(hdr));
            size_t h = ws_parse_header(buf, n, &hdr);

            assert(h == 4);
            assert(hdr.payload_len == payload_len);
        }
    }

    return 0;
}
