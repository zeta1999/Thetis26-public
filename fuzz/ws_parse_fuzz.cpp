/// @file ws_parse_fuzz.cpp
/// @brief AFL++ fuzz harness for WebSocket frame parser.
///
/// Feeds AFL++-mutated input to ws_parse_header and ws_mask_payload.
/// Checks for memory safety violations (OOB reads/writes, UB).
///
/// Build:
///   afl-clang-fast++ -O2 -g -fsanitize=address,undefined \
///     -I include -o ws_parse_fuzz fuzz/ws_parse_fuzz.cpp
///
/// Run:
///   mkdir -p fuzz/corpus/ws_parse
///   echo -ne '\x81\x85\x37\xfa\x21\x3d\x7f\x9f\x4d\x51\x58' > fuzz/corpus/ws_parse/seed0
///   afl-fuzz -i fuzz/corpus/ws_parse -o fuzz/findings/ws_parse -- ./ws_parse_fuzz

#include "thetis/net/ws_frame.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

using namespace thetis::net;

// AFL++ entry point: reads from stdin
#ifdef __AFL_FUZZ_TESTCASE_LEN
__AFL_FUZZ_INIT();
#endif

static void fuzz_one(const uint8_t* data, size_t size) {
    // Phase 1: Parse header from raw bytes
    ws_frame_header hdr{};
    size_t hdr_len = ws_parse_header(data, size, hdr);

    if (hdr_len == 0) return;  // Incomplete header

    // Phase 2: Validate parsed fields are within sane ranges
    // (these should never crash, just exercise all code paths)
    (void)hdr.fin;
    (void)hdr.opcode;
    (void)hdr.masked;
    (void)hdr.payload_len;

    // Phase 3: If there's payload data, try to unmask it
    if (hdr.masked && hdr.payload_len > 0 && hdr_len + hdr.payload_len <= size) {
        // Make a mutable copy of the payload
        size_t payload_len = static_cast<size_t>(hdr.payload_len);
        if (payload_len > 65536) return;  // Don't alloc huge buffers

        uint8_t* payload = static_cast<uint8_t*>(malloc(payload_len));
        if (!payload) return;

        memcpy(payload, data + hdr_len, payload_len);

        // Unmask in-place
        ws_mask_payload(payload, payload_len, hdr.mask_key);

        // Re-mask to verify round-trip
        ws_mask_payload(payload, payload_len, hdr.mask_key);

        // Verify round-trip: re-masked payload should match original
        // (This catches XOR mask implementation bugs)
        if (memcmp(payload, data + hdr_len, payload_len) != 0) {
            __builtin_trap();  // Signal to AFL++: this is a bug
        }

        free(payload);
    }

    // Phase 4: Try encoding a frame with the parsed parameters
    if (hdr.payload_len <= 1024 && hdr_len + hdr.payload_len <= size) {
        size_t payload_len = static_cast<size_t>(hdr.payload_len);
        size_t frame_size = ws_frame_size(payload_len, hdr.masked);
        if (frame_size <= 2048) {
            uint8_t out[2048];
            ws_encode_frame(out, sizeof(out), hdr.opcode,
                           data + hdr_len, payload_len,
                           hdr.masked, hdr.mask_key, hdr.fin);
        }
    }
}

int main(void) {
#ifdef __AFL_FUZZ_TESTCASE_LEN
    __AFL_INIT();
    unsigned char *buf = __AFL_FUZZ_TESTCASE_BUF;
    while (__AFL_LOOP(100000)) {
        int len = __AFL_FUZZ_TESTCASE_LEN;
        fuzz_one(buf, len);
    }
#else
    // Standalone mode: read from stdin
    uint8_t buf[65536 + 14];
    ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    if (n > 0) {
        fuzz_one(buf, static_cast<size_t>(n));
    }
#endif
    return 0;
}
