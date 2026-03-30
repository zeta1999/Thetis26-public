#pragma once

/// @file ws_frame.hpp
/// @brief WebSocket frame encode/decode (RFC 6455).
///
/// Client frames are masked (required by spec). Server frames are unmasked.
/// Supports text (0x1), binary (0x2), close (0x8), ping (0x9), pong (0xA).

#include <cstdint>
#include <cstring>

namespace thetis::net {

enum class ws_opcode : uint8_t {
    continuation = 0x0,
    text         = 0x1,
    binary       = 0x2,
    close        = 0x8,
    ping         = 0x9,
    pong         = 0xA,
};

struct ws_frame_header {
    bool fin{true};
    ws_opcode opcode{ws_opcode::text};
    bool masked{false};
    uint64_t payload_len{0};
    uint8_t mask_key[4]{};
    std::size_t header_size{0};  // Total header bytes consumed
};

/// Parse a WebSocket frame header from a buffer.
/// Returns the number of header bytes consumed, or 0 if incomplete.
inline std::size_t ws_parse_header(const uint8_t* buf, std::size_t len,
                                    ws_frame_header& hdr) {
    if (len < 2) return 0;

    hdr.fin = (buf[0] & 0x80) != 0;
    hdr.opcode = static_cast<ws_opcode>(buf[0] & 0x0F);
    hdr.masked = (buf[1] & 0x80) != 0;

    uint64_t payload_len = buf[1] & 0x7F;
    std::size_t pos = 2;

    if (payload_len == 126) {
        if (len < 4) return 0;
        payload_len = (static_cast<uint64_t>(buf[2]) << 8) |
                       static_cast<uint64_t>(buf[3]);
        pos = 4;
    } else if (payload_len == 127) {
        if (len < 10) return 0;
        payload_len = 0;
        for (int i = 0; i < 8; ++i) {
            payload_len = (payload_len << 8) | buf[2 + i];
        }
        pos = 10;
    }

    if (hdr.masked) {
        if (len < pos + 4) return 0;
        std::memcpy(hdr.mask_key, buf + pos, 4);
        pos += 4;
    }

    hdr.payload_len = payload_len;
    hdr.header_size = pos;
    return pos;
}

/// Apply/remove XOR mask to WebSocket payload (in-place).
inline void ws_mask_payload(uint8_t* data, std::size_t len,
                             const uint8_t mask[4]) {
    for (std::size_t i = 0; i < len; ++i) {
        data[i] ^= mask[i & 3];
    }
}

/// Encode a WebSocket frame into the output buffer.
/// Client frames must be masked (masked=true).
/// Set fin=false for fragmented messages (continuation frames).
/// Returns total frame size written, or 0 if buffer too small.
inline std::size_t ws_encode_frame(uint8_t* out, std::size_t out_len,
                                    ws_opcode opcode,
                                    const void* payload, std::size_t payload_len,
                                    bool masked = true,
                                    const uint8_t mask_key[4] = nullptr,
                                    bool fin = true) {
    // Calculate header size
    std::size_t header_size = 2;
    if (payload_len >= 126 && payload_len <= 0xFFFF) {
        header_size += 2;
    } else if (payload_len > 0xFFFF) {
        header_size += 8;
    }
    if (masked) header_size += 4;

    std::size_t total = header_size + payload_len;
    if (out_len < total) return 0;

    // Byte 0: FIN + opcode
    out[0] = (fin ? 0x80 : 0x00) | static_cast<uint8_t>(opcode);

    // Byte 1: MASK + payload length
    std::size_t pos = 1;
    if (payload_len < 126) {
        out[pos++] = (masked ? 0x80 : 0x00) |
                     static_cast<uint8_t>(payload_len);
    } else if (payload_len <= 0xFFFF) {
        out[pos++] = (masked ? 0x80 : 0x00) | 126;
        out[pos++] = static_cast<uint8_t>(payload_len >> 8);
        out[pos++] = static_cast<uint8_t>(payload_len & 0xFF);
    } else {
        out[pos++] = (masked ? 0x80 : 0x00) | 127;
        for (int i = 7; i >= 0; --i) {
            out[pos++] = static_cast<uint8_t>(
                (payload_len >> (static_cast<unsigned>(i) * 8)) & 0xFF);
        }
    }

    // Mask key
    uint8_t mk[4] = {0, 0, 0, 0};
    if (masked) {
        if (mask_key) {
            std::memcpy(mk, mask_key, 4);
        }
        std::memcpy(out + pos, mk, 4);
        pos += 4;
    }

    // Payload (apply mask if needed)
    if (payload_len > 0) {
        std::memcpy(out + pos, payload, payload_len);
        if (masked) {
            ws_mask_payload(out + pos, payload_len, mk);
        }
    }

    return total;
}

/// Minimum buffer size needed to encode a frame with given payload length.
inline std::size_t ws_frame_size(std::size_t payload_len, bool masked = true) {
    std::size_t header = 2;
    if (payload_len >= 126 && payload_len <= 0xFFFF) header += 2;
    else if (payload_len > 0xFFFF) header += 8;
    if (masked) header += 4;
    return header + payload_len;
}

} // namespace thetis::net
