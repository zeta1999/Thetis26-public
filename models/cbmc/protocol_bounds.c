/// @file protocol_bounds.c
/// @brief CBMC model: Protocol deserializer buffer bounds verification.
///
/// Verifies that all deserializers in protocol.hpp:
/// 1. Never read past the input buffer
/// 2. Never write past the output arrays
/// 3. Reject all inputs shorter than minimum required length
/// 4. Bound num_detections, num_plates, num_vertices to array limits
///
/// Run:  cbmc --bounds-check --pointer-check --signed-overflow-check \
///            --unwind 8 protocol_bounds.c

// UNWIND: 8

#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

extern unsigned nondet_uint(void);
extern uint8_t nondet_uint8(void);
extern uint16_t nondet_uint16(void);
extern bool nondet_bool(void);

// ── Protocol constants (matching protocol.hpp) ──

// Reduced bounds for CBMC tractability. The real constants are 1400/16/16/20
// but the SAT problem with 1400 bytes of symbolic input is intractable.
// These bounds still cover all code paths (header parsing, array bounds,
// short-input rejection) with a much smaller state space.
#define kMaxDatagram    128
#define kHeaderSize     16
#define kMaxPayload     (kMaxDatagram - kHeaderSize)
#define kMaxDetections  4
#define kMaxZoneVertices 4
#define kMaxPlateText   8

// ── Structs (matching protocol.hpp, C translation) ──

typedef struct {
    uint8_t  type;
    uint8_t  node_id;
    uint16_t payload_len;
    uint32_t sequence;
    uint32_t timestamp_ms;
    uint32_t reserved;
} msg_header;

typedef struct {
    uint32_t value;
    uint8_t  subtype;
    uint8_t  pad[3];
} scalar_payload;

typedef struct {
    uint8_t  trig_type;
    uint8_t  confidence;
    uint16_t pad;
    uint32_t seq_begin;
    uint32_t seq_end;
} trigger_payload;

typedef struct {
    uint32_t first_missing;
    uint32_t last_missing;
} nack_payload;

typedef struct {
    uint32_t ack_seq;
} ack_payload;

typedef struct {
    uint8_t  zone_id;
    uint8_t  trigger_class;
    uint8_t  num_vertices;
    uint8_t  pad;
    uint16_t pre_seconds_x10;
    uint16_t post_seconds_x10;
} zone_define_payload;

typedef struct {
    uint8_t  class_id;
    uint8_t  confidence;
    uint16_t cx, cy;
    uint16_t w, h;
} detection_entry;

typedef struct {
    uint8_t  num_detections;
    uint8_t  frame_width_div8;
    uint8_t  frame_height_div8;
    uint8_t  num_plates;
} geo_report_payload;

typedef struct {
    uint8_t  det_index;
    uint8_t  text_len;
    uint8_t  confidence;
    uint8_t  pad;
    char     text[kMaxPlateText];
} plate_text_entry;

// ── Deserializers (C translation of protocol.hpp) ──

static bool deserialize_header(const uint8_t* buf, size_t len,
                                msg_header* out) {
    if (len < kHeaderSize) return false;
    memcpy(out, buf, kHeaderSize);
    // In real code: ntohs/ntohl. Here we skip byte-swap (irrelevant for bounds).
    return (out->type >= 1 && out->type <= 5) ||
           (out->type >= 10 && out->type <= 15);
}

static bool deserialize_scalar(const uint8_t* payload, uint16_t len,
                                float* value_out, uint8_t* subtype_out) {
    if (len < sizeof(scalar_payload)) return false;
    scalar_payload sp;
    memcpy(&sp, payload, sizeof(sp));
    *subtype_out = sp.subtype;
    return true;
}

static bool deserialize_trigger(const uint8_t* payload, uint16_t len,
                                 trigger_payload* out) {
    if (len < sizeof(trigger_payload)) return false;
    memcpy(out, payload, sizeof(*out));
    return true;
}

static bool deserialize_nack(const uint8_t* payload, uint16_t len,
                              nack_payload* out) {
    if (len < sizeof(nack_payload)) return false;
    memcpy(out, payload, sizeof(*out));
    return true;
}

static bool deserialize_ack(const uint8_t* payload, uint16_t len,
                             ack_payload* out) {
    if (len < sizeof(ack_payload)) return false;
    memcpy(out, payload, sizeof(*out));
    return true;
}

static bool deserialize_zone_define(const uint8_t* payload, uint16_t len,
                                     zone_define_payload* out,
                                     uint16_t* vx, uint16_t* vy) {
    if (len < sizeof(zone_define_payload)) return false;
    memcpy(out, payload, sizeof(*out));

    if (out->num_vertices < 3 || out->num_vertices > kMaxZoneVertices) return false;
    if (len < sizeof(zone_define_payload) + (size_t)out->num_vertices * 4u) return false;

    const uint8_t* p = payload + sizeof(zone_define_payload);
    for (uint8_t i = 0; i < out->num_vertices; ++i) {
        uint16_t x, y;
        memcpy(&x, p, 2); p += 2;
        memcpy(&y, p, 2); p += 2;
        vx[i] = x;
        vy[i] = y;
    }
    return true;
}

static bool deserialize_geo_report(const uint8_t* payload, uint16_t len,
                                    geo_report_payload* out,
                                    detection_entry* dets) {
    if (len < sizeof(geo_report_payload)) return false;
    memcpy(out, payload, sizeof(*out));
    if (out->num_detections > kMaxDetections) return false;
    if (len < sizeof(geo_report_payload) + out->num_detections * sizeof(detection_entry))
        return false;

    const uint8_t* p = payload + sizeof(geo_report_payload);
    for (uint8_t i = 0; i < out->num_detections; ++i) {
        memcpy(&dets[i], p, sizeof(detection_entry));
        p += sizeof(detection_entry);
    }
    return true;
}

static bool deserialize_geo_report_plates(const uint8_t* payload, uint16_t len,
                                           geo_report_payload* out,
                                           detection_entry* dets,
                                           plate_text_entry* plates) {
    if (len < sizeof(geo_report_payload)) return false;
    memcpy(out, payload, sizeof(*out));
    if (out->num_detections > kMaxDetections) return false;
    if (out->num_plates > kMaxDetections) return false;
    size_t min_len = sizeof(geo_report_payload) +
                     out->num_detections * sizeof(detection_entry) +
                     out->num_plates * sizeof(plate_text_entry);
    if (len < min_len) return false;

    const uint8_t* p = payload + sizeof(geo_report_payload);
    for (uint8_t i = 0; i < out->num_detections; ++i) {
        memcpy(&dets[i], p, sizeof(detection_entry));
        p += sizeof(detection_entry);
    }
    for (uint8_t i = 0; i < out->num_plates; ++i) {
        memcpy(&plates[i], p, sizeof(plate_text_entry));
        p += sizeof(plate_text_entry);
    }
    return true;
}

// ── CBMC harness ──

int main(void) {
    // ── Test 1: Header deserialization ──
    {
        uint8_t buf[kMaxDatagram];
        unsigned raw_len = nondet_uint();
        if (raw_len <= kMaxDatagram) {
            msg_header hdr;
            bool ok = deserialize_header(buf, raw_len, &hdr);
            if (ok) {
                assert(raw_len >= kHeaderSize);
            }
            if (raw_len < kHeaderSize) {
                assert(!ok);
            }
        }
    }

    // ── Test 2: Scalar deserialization — short input rejected ──
    {
        uint8_t buf[64];
        unsigned raw_len = nondet_uint();
        if (raw_len <= 64) {
            float val;
            uint8_t sub;
            bool ok = deserialize_scalar(buf, (uint16_t)raw_len, &val, &sub);
            if (raw_len < sizeof(scalar_payload)) {
                assert(!ok);
            }
        }
    }

    // ── Test 3: Trigger deserialization ──
    {
        uint8_t buf[64];
        unsigned raw_len = nondet_uint();
        if (raw_len <= 64) {
            trigger_payload tp;
            bool ok = deserialize_trigger(buf, (uint16_t)raw_len, &tp);
            if (raw_len < sizeof(trigger_payload)) {
                assert(!ok);
            }
        }
    }

    // ── Test 4: Zone define — vertex array bounds ──
    {
        uint8_t buf[kMaxPayload];
        unsigned raw_len = nondet_uint();
        if (raw_len <= kMaxPayload) {
            zone_define_payload zd;
            uint16_t vx[kMaxZoneVertices];
            uint16_t vy[kMaxZoneVertices];
            bool ok = deserialize_zone_define(buf, (uint16_t)raw_len, &zd, vx, vy);
            if (ok) {
                // Must have written within array bounds
                assert(zd.num_vertices >= 3);
                assert(zd.num_vertices <= kMaxZoneVertices);
            }
        }
    }

    // ── Test 5: Geo report — detection array bounds ──
    {
        uint8_t buf[kMaxPayload];
        unsigned raw_len = nondet_uint();
        if (raw_len <= kMaxPayload) {
            geo_report_payload gr;
            detection_entry dets[kMaxDetections];
            bool ok = deserialize_geo_report(buf, (uint16_t)raw_len, &gr, dets);
            if (ok) {
                assert(gr.num_detections <= kMaxDetections);
            }
        }
    }

    // ── Test 6: Geo report with plates — both arrays bounded ──
    {
        uint8_t buf[kMaxPayload];
        unsigned raw_len = nondet_uint();
        if (raw_len <= kMaxPayload) {
            geo_report_payload gr;
            detection_entry dets[kMaxDetections];
            plate_text_entry plates[kMaxDetections];
            bool ok = deserialize_geo_report_plates(buf, (uint16_t)raw_len,
                                                     &gr, dets, plates);
            if (ok) {
                assert(gr.num_detections <= kMaxDetections);
                assert(gr.num_plates <= kMaxDetections);
            }
        }
    }

    // ── Test 7: NACK/ACK deserialization ──
    {
        uint8_t buf[16];
        unsigned raw_len = nondet_uint();
        if (raw_len <= 16) {
            nack_payload np;
            bool ok_nack = deserialize_nack(buf, (uint16_t)raw_len, &np);
            if (raw_len < sizeof(nack_payload)) assert(!ok_nack);

            ack_payload ap;
            bool ok_ack = deserialize_ack(buf, (uint16_t)raw_len, &ap);
            if (raw_len < sizeof(ack_payload)) assert(!ok_ack);
        }
    }

    return 0;
}
