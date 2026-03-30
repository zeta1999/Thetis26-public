#pragma once

/// @file protocol.hpp
/// @brief Wire protocol for the sensor network demo.
///
/// All multi-byte fields are in network byte order (big-endian).
/// Header is 16 bytes, followed by a type-specific payload.
/// Maximum datagram: 1400 bytes (safe for all links incl. ESP32).

#include <cstdint>
#include <cstring>

#ifdef _WIN32
#  include <winsock2.h>
#else
#  include <arpa/inet.h>
#endif

namespace demo {

// ── Float byte-order helpers ────────────────────────────────────────────────
// IEEE 754 float → network byte order (big-endian uint32) and back.
// Ensures cross-endian correctness between e.g. ESP32 (LE) and any BE host.

inline uint32_t htonf(float f) {
    uint32_t u;
    std::memcpy(&u, &f, sizeof(u));
    return htonl(u);
}

inline float ntohf(uint32_t u) {
    u = ntohl(u);
    float f;
    std::memcpy(&f, &u, sizeof(f));
    return f;
}

// ── Maximum sizes ────────────────────────────────────────────────────────────

inline constexpr std::size_t kMaxDatagram = 1400;
inline constexpr std::size_t kHeaderSize  = 16;
inline constexpr std::size_t kMaxPayload  = kMaxDatagram - kHeaderSize;

// ── Message types ────────────────────────────────────────────────────────────

enum class msg_type : uint8_t {
    data              = 1,   // sensor reading (temp/humidity/camera chunk)
    trigger           = 2,   // ML model detected an event
    nack              = 3,   // decision -> sensor: missing sequences
    ack               = 4,   // decision -> sensor: received up to seq N
    heartbeat         = 5,   // liveness check
    zone_define       = 10,  // analysis -> sensor: define trigger zone polygon
    zone_clear        = 11,  // analysis -> sensor: clear zone(s)
    geo_report        = 12,  // sensor -> analysis: periodic geometric detections
    record_cmd        = 13,  // analysis -> sensor: request buffered video sequence
    snapshot_request  = 14,  // control -> sensor: request a photo
    snapshot_response = 15,  // sensor -> control: photo data (chunked like camera)
};

// ── Sensor subtypes ──────────────────────────────────────────────────────────

enum class sensor_type : uint8_t {
    temperature = 0,
    humidity    = 1,
    camera      = 2,
    audio       = 3,
};

// ── Trigger types ────────────────────────────────────────────────────────────

enum class trigger_type : uint8_t {
    threshold       = 0,   // scalar sensor exceeded threshold
    motion_detected = 1,   // camera: pixel diff above threshold
    person_detected = 2,   // camera: ML person detection
    zone_intrusion  = 3,   // detection center inside a trigger zone polygon
};

// ── Message header (16 bytes, packed) ────────────────────────────────────────

struct msg_header {
    uint8_t  type;          // msg_type
    uint8_t  node_id;
    uint16_t payload_len;   // network byte order
    uint32_t sequence;      // network byte order, per-node monotonic
    uint32_t timestamp_ms;  // network byte order, ms since boot
    uint32_t reserved;      // zero
};

static_assert(sizeof(msg_header) == 16, "header must be 16 bytes");

// ── Payload: sensor data (scalar) ────────────────────────────────────────────

struct scalar_payload {
    uint32_t value;         // htonf(float) — network byte order IEEE 754
    uint8_t  subtype;       // sensor_type
    uint8_t  pad[3];
};

static_assert(sizeof(scalar_payload) == 8);

// ── Payload: camera chunk ────────────────────────────────────────────────────

inline constexpr std::size_t kMaxChunkData =
    kMaxPayload - 8;  // 8 bytes for camera header fields

struct camera_payload {
    uint16_t frame_id;      // network byte order
    uint16_t chunk_index;   // network byte order (0-based)
    uint16_t total_chunks;  // network byte order
    uint16_t chunk_len;     // network byte order
    // followed by chunk_len bytes of fake pixel data
};

static_assert(sizeof(camera_payload) == 8);

// ── Payload: trigger ─────────────────────────────────────────────────────────

struct trigger_payload {
    uint8_t  trig_type;     // trigger_type
    uint8_t  confidence;    // 0-100
    uint16_t pad;
    uint32_t seq_begin;     // network byte order
    uint32_t seq_end;       // network byte order
};

static_assert(sizeof(trigger_payload) == 12);

// ── Payload: NACK ────────────────────────────────────────────────────────────

struct nack_payload {
    uint32_t first_missing; // network byte order
    uint32_t last_missing;  // network byte order
};

static_assert(sizeof(nack_payload) == 8);

// ── Payload: ACK ─────────────────────────────────────────────────────────────

struct ack_payload {
    uint32_t ack_seq;       // network byte order: received up to this seq
};

static_assert(sizeof(ack_payload) == 4);

// ── Serialization helpers ────────────────────────────────────────────────────

/// Serialize header into buf[0..15]. Returns 16.
inline std::size_t serialize_header(uint8_t* buf, msg_type type,
                                     uint8_t node_id, uint16_t payload_len,
                                     uint32_t sequence, uint32_t timestamp_ms) {
    msg_header h{};
    h.type        = static_cast<uint8_t>(type);
    h.node_id     = node_id;
    h.payload_len = htons(payload_len);
    h.sequence    = htonl(sequence);
    h.timestamp_ms= htonl(timestamp_ms);
    h.reserved    = 0;
    std::memcpy(buf, &h, kHeaderSize);
    return kHeaderSize;
}

/// Deserialize header from buf[0..15]. Returns true if valid.
inline bool deserialize_header(const uint8_t* buf, std::size_t len,
                                msg_header& out) {
    if (len < kHeaderSize) return false;
    std::memcpy(&out, buf, kHeaderSize);
    out.payload_len = ntohs(out.payload_len);
    out.sequence    = ntohl(out.sequence);
    out.timestamp_ms= ntohl(out.timestamp_ms);
    out.reserved    = 0;
    return (out.type >= 1 && out.type <= 5) ||
           (out.type >= 10 && out.type <= 15);
}

/// Serialize a scalar sensor reading. Returns total bytes written.
inline std::size_t serialize_scalar(uint8_t* buf, uint8_t node_id,
                                     uint32_t seq, uint32_t ts_ms,
                                     sensor_type subtype, float value) {
    auto off = serialize_header(buf, msg_type::data, node_id,
                                sizeof(scalar_payload), seq, ts_ms);
    scalar_payload p{};
    p.value   = htonf(value);
    p.subtype = static_cast<uint8_t>(subtype);
    std::memcpy(buf + off, &p, sizeof(p));
    return off + sizeof(p);
}

/// Serialize a trigger. Returns total bytes written.
inline std::size_t serialize_trigger(uint8_t* buf, uint8_t node_id,
                                      uint32_t seq, uint32_t ts_ms,
                                      trigger_type ttype, uint8_t confidence,
                                      uint32_t seq_begin, uint32_t seq_end) {
    auto off = serialize_header(buf, msg_type::trigger, node_id,
                                sizeof(trigger_payload), seq, ts_ms);
    trigger_payload p{};
    p.trig_type  = static_cast<uint8_t>(ttype);
    p.confidence = confidence;
    p.pad        = 0;
    p.seq_begin  = htonl(seq_begin);
    p.seq_end    = htonl(seq_end);
    std::memcpy(buf + off, &p, sizeof(p));
    return off + sizeof(p);
}

/// Serialize a NACK. Returns total bytes written.
inline std::size_t serialize_nack(uint8_t* buf, uint8_t node_id,
                                   uint32_t seq, uint32_t ts_ms,
                                   uint32_t first_missing, uint32_t last_missing) {
    auto off = serialize_header(buf, msg_type::nack, node_id,
                                sizeof(nack_payload), seq, ts_ms);
    nack_payload p{};
    p.first_missing = htonl(first_missing);
    p.last_missing  = htonl(last_missing);
    std::memcpy(buf + off, &p, sizeof(p));
    return off + sizeof(p);
}

/// Serialize an ACK. Returns total bytes written.
inline std::size_t serialize_ack(uint8_t* buf, uint8_t node_id,
                                  uint32_t seq, uint32_t ts_ms,
                                  uint32_t ack_seq) {
    auto off = serialize_header(buf, msg_type::ack, node_id,
                                sizeof(ack_payload), seq, ts_ms);
    ack_payload p{};
    p.ack_seq = htonl(ack_seq);
    std::memcpy(buf + off, &p, sizeof(p));
    return off + sizeof(p);
}

/// Serialize a heartbeat (no payload). Returns total bytes written.
inline std::size_t serialize_heartbeat(uint8_t* buf, uint8_t node_id,
                                        uint32_t seq, uint32_t ts_ms) {
    return serialize_header(buf, msg_type::heartbeat, node_id, 0, seq, ts_ms);
}

/// Deserialize scalar payload from buf (after header).
/// Deserialize scalar payload. Returns value as host-order float via value_out.
inline bool deserialize_scalar(const uint8_t* payload, uint16_t len,
                                float& value_out, uint8_t& subtype_out) {
    if (len < sizeof(scalar_payload)) return false;
    scalar_payload sp{};
    std::memcpy(&sp, payload, sizeof(sp));
    value_out   = ntohf(sp.value);
    subtype_out = sp.subtype;
    return true;
}

/// Deserialize trigger payload.
inline bool deserialize_trigger(const uint8_t* payload, uint16_t len,
                                 trigger_payload& out) {
    if (len < sizeof(trigger_payload)) return false;
    std::memcpy(&out, payload, sizeof(out));
    out.seq_begin = ntohl(out.seq_begin);
    out.seq_end   = ntohl(out.seq_end);
    return true;
}

/// Deserialize NACK payload.
inline bool deserialize_nack(const uint8_t* payload, uint16_t len,
                              nack_payload& out) {
    if (len < sizeof(nack_payload)) return false;
    std::memcpy(&out, payload, sizeof(out));
    out.first_missing = ntohl(out.first_missing);
    out.last_missing  = ntohl(out.last_missing);
    return true;
}

/// Deserialize ACK payload.
inline bool deserialize_ack(const uint8_t* payload, uint16_t len,
                             ack_payload& out) {
    if (len < sizeof(ack_payload)) return false;
    std::memcpy(&out, payload, sizeof(out));
    out.ack_seq = ntohl(out.ack_seq);
    return true;
}

// ── Detection classes (for geometric reports) ──────────────────────────────

enum class detect_class : uint8_t {
    person  = 0,
    vehicle = 1,
    plate   = 2,
};

// ── Payload: zone_define (analysis → sensor) ────────────────────────────────
// Defines a trigger polygon zone on the sensor node.
// Followed by num_vertices × (uint16_t x, uint16_t y) in pixel coords.

struct zone_define_payload {
    uint8_t  zone_id;           // 0-15 zones per sensor
    uint8_t  trigger_class;     // detect_class (0=person, 1=vehicle, 2=plate)
    uint8_t  num_vertices;      // polygon vertex count (3-16)
    uint8_t  pad;
    uint16_t pre_seconds_x10;   // 0.1s resolution, e.g. 50 = 5.0s (network order)
    uint16_t post_seconds_x10;  // network byte order
};

static_assert(sizeof(zone_define_payload) == 8);

inline constexpr std::size_t kMaxZoneVertices = 16;

// ── Payload: zone_clear (analysis → sensor) ─────────────────────────────────

struct zone_clear_payload {
    uint8_t  zone_id;    // 0xFF = clear all zones
    uint8_t  pad[3];
};

static_assert(sizeof(zone_clear_payload) == 4);

// ── Payload: detection entry (within geo_report) ────────────────────────────

struct detection_entry {
    uint8_t  class_id;     // detect_class
    uint8_t  confidence;   // 0-100
    uint16_t cx, cy;       // center point, pixel coords (network order)
    uint16_t w, h;         // bounding box size (network order)
};

static_assert(sizeof(detection_entry) == 10);

inline constexpr std::size_t kMaxDetections = 16;

// ── Payload: geo_report (sensor → analysis) ─────────────────────────────────
// Followed by num_detections × detection_entry.

struct geo_report_payload {
    uint8_t  num_detections;     // up to kMaxDetections per frame
    uint8_t  frame_width_div8;   // frame width / 8 (for coordinate scaling)
    uint8_t  frame_height_div8;  // frame height / 8
    uint8_t  num_plates;         // plate_text_entry count after detection array
};

static_assert(sizeof(geo_report_payload) == 4);

// ── Plate text entry (within geo_report, after detection_entry array) ────

inline constexpr std::size_t kMaxPlateText = 20;

struct plate_text_entry {
    uint8_t  det_index;                // which detection_entry this belongs to
    uint8_t  text_len;                 // UTF-8 text length (0-20)
    uint8_t  confidence;               // 0-100
    uint8_t  pad;
    char     text[kMaxPlateText];      // UTF-8 plate text, null-padded
};

static_assert(sizeof(plate_text_entry) == 24);

// ── Payload: record_cmd (analysis → sensor) ─────────────────────────────────

struct record_cmd_payload {
    uint8_t  zone_id;            // which zone triggered
    uint8_t  detect_cls;         // detect_class
    uint8_t  confidence;
    uint8_t  pad;
    uint32_t pre_seq;            // start sending from this seq (network order)
    uint32_t post_seq;           // stop sending at this seq (network order)
};

static_assert(sizeof(record_cmd_payload) == 12);

// ── Payload: snapshot_request (control → sensor) ─────────────────────────────

struct snapshot_request_payload {
    uint32_t request_id;         // network byte order, echoed in response
    uint8_t  max_quality;        // JPEG quality 1-100 (0 = default)
    uint8_t  pad[3];
};

static_assert(sizeof(snapshot_request_payload) == 8);

// ── Payload: snapshot_response (sensor → control) ────────────────────────────
// Photo data is sent as chunked datagrams (same framing as camera_payload).
// The frame_id field in camera_payload is set to (request_id & 0xFFFF).
// This header is sent once before the chunks, confirming the snapshot.

struct snapshot_response_payload {
    uint32_t request_id;         // network byte order, echoed from request
    uint16_t frame_width;        // network byte order
    uint16_t frame_height;       // network byte order
    uint32_t total_bytes;        // network byte order, total JPEG size
};

static_assert(sizeof(snapshot_response_payload) == 12);

// ── Point-in-polygon (ray-casting algorithm) ────────────────────────────────

inline bool point_in_polygon(uint16_t px, uint16_t py,
                              const uint16_t* vx, const uint16_t* vy, int n) {
    bool inside = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        if (((vy[i] > py) != (vy[j] > py)) &&
            (px < static_cast<uint16_t>(
                (vx[j] - vx[i]) * (py - vy[i]) / (vy[j] - vy[i]) + vx[i])))
            inside = !inside;
    }
    return inside;
}

// ── Serialization: zone_define ──────────────────────────────────────────────

/// Serialize a zone_define message. vx/vy are host-order vertex arrays.
/// Returns total bytes written.
inline std::size_t serialize_zone_define(uint8_t* buf, uint8_t node_id,
                                          uint32_t seq, uint32_t ts_ms,
                                          uint8_t zone_id, uint8_t trig_class,
                                          const uint16_t* vx, const uint16_t* vy,
                                          uint8_t n_verts,
                                          uint16_t pre_x10, uint16_t post_x10) {
    uint16_t pay_len = static_cast<uint16_t>(sizeof(zone_define_payload) +
                                              static_cast<std::size_t>(n_verts) * 4);  // 2×uint16 per vertex
    auto off = serialize_header(buf, msg_type::zone_define, node_id,
                                pay_len, seq, ts_ms);
    zone_define_payload zp{};
    zp.zone_id         = zone_id;
    zp.trigger_class   = trig_class;
    zp.num_vertices    = n_verts;
    zp.pad             = 0;
    zp.pre_seconds_x10 = htons(pre_x10);
    zp.post_seconds_x10= htons(post_x10);
    std::memcpy(buf + off, &zp, sizeof(zp));
    off += sizeof(zp);

    for (uint8_t i = 0; i < n_verts; ++i) {
        uint16_t x = htons(vx[i]);
        uint16_t y = htons(vy[i]);
        std::memcpy(buf + off, &x, 2); off += 2;
        std::memcpy(buf + off, &y, 2); off += 2;
    }
    return off;
}

/// Deserialize zone_define payload. Writes host-order vertices into vx/vy.
/// Returns true if valid.
inline bool deserialize_zone_define(const uint8_t* payload, uint16_t len,
                                     zone_define_payload& out,
                                     uint16_t* vx, uint16_t* vy) {
    if (len < sizeof(zone_define_payload)) return false;
    std::memcpy(&out, payload, sizeof(out));
    out.pre_seconds_x10 = ntohs(out.pre_seconds_x10);
    out.post_seconds_x10= ntohs(out.post_seconds_x10);

    if (out.num_vertices < 3 || out.num_vertices > kMaxZoneVertices) return false;
    if (len < sizeof(zone_define_payload) + static_cast<std::size_t>(out.num_vertices) * 4u) return false;

    const uint8_t* p = payload + sizeof(zone_define_payload);
    for (uint8_t i = 0; i < out.num_vertices; ++i) {
        uint16_t x, y;
        std::memcpy(&x, p, 2); p += 2;
        std::memcpy(&y, p, 2); p += 2;
        vx[i] = ntohs(x);
        vy[i] = ntohs(y);
    }
    return true;
}

// ── Serialization: zone_clear ───────────────────────────────────────────────

inline std::size_t serialize_zone_clear(uint8_t* buf, uint8_t node_id,
                                         uint32_t seq, uint32_t ts_ms,
                                         uint8_t zone_id) {
    auto off = serialize_header(buf, msg_type::zone_clear, node_id,
                                sizeof(zone_clear_payload), seq, ts_ms);
    zone_clear_payload zc{};
    zc.zone_id = zone_id;
    std::memcpy(buf + off, &zc, sizeof(zc));
    return off + sizeof(zc);
}

inline bool deserialize_zone_clear(const uint8_t* payload, uint16_t len,
                                    zone_clear_payload& out) {
    if (len < sizeof(zone_clear_payload)) return false;
    std::memcpy(&out, payload, sizeof(out));
    return true;
}

// ── Serialization: geo_report ───────────────────────────────────────────────

/// Serialize a geo_report message with detections.
/// det_count entries starting at dets[].
inline std::size_t serialize_geo_report(uint8_t* buf, uint8_t node_id,
                                         uint32_t seq, uint32_t ts_ms,
                                         uint8_t fw_div8, uint8_t fh_div8,
                                         const detection_entry* dets,
                                         uint8_t det_count) {
    if (det_count > kMaxDetections) det_count = kMaxDetections;
    uint16_t pay_len = static_cast<uint16_t>(sizeof(geo_report_payload) +
                                              det_count * sizeof(detection_entry));
    auto off = serialize_header(buf, msg_type::geo_report, node_id,
                                pay_len, seq, ts_ms);
    geo_report_payload gp{};
    gp.num_detections    = det_count;
    gp.frame_width_div8  = fw_div8;
    gp.frame_height_div8 = fh_div8;
    gp.num_plates        = 0;
    std::memcpy(buf + off, &gp, sizeof(gp));
    off += sizeof(gp);

    for (uint8_t i = 0; i < det_count; ++i) {
        detection_entry de = dets[i];
        de.cx = htons(de.cx);
        de.cy = htons(de.cy);
        de.w  = htons(de.w);
        de.h  = htons(de.h);
        std::memcpy(buf + off, &de, sizeof(de));
        off += sizeof(de);
    }
    return off;
}

/// Serialize a geo_report with detections and plate text entries.
inline std::size_t serialize_geo_report_with_plates(
    uint8_t* buf, uint8_t node_id,
    uint32_t seq, uint32_t ts_ms,
    uint8_t fw_div8, uint8_t fh_div8,
    const detection_entry* dets, uint8_t det_count,
    const plate_text_entry* plates, uint8_t plate_count) {

    if (det_count > kMaxDetections) det_count = kMaxDetections;
    uint16_t pay_len = static_cast<uint16_t>(sizeof(geo_report_payload) +
                                              det_count * sizeof(detection_entry) +
                                              plate_count * sizeof(plate_text_entry));
    auto off = serialize_header(buf, msg_type::geo_report, node_id,
                                pay_len, seq, ts_ms);
    geo_report_payload gp{};
    gp.num_detections    = det_count;
    gp.frame_width_div8  = fw_div8;
    gp.frame_height_div8 = fh_div8;
    gp.num_plates        = plate_count;
    std::memcpy(buf + off, &gp, sizeof(gp));
    off += sizeof(gp);

    for (uint8_t i = 0; i < det_count; ++i) {
        detection_entry de = dets[i];
        de.cx = htons(de.cx);
        de.cy = htons(de.cy);
        de.w  = htons(de.w);
        de.h  = htons(de.h);
        std::memcpy(buf + off, &de, sizeof(de));
        off += sizeof(de);
    }
    for (uint8_t i = 0; i < plate_count; ++i) {
        std::memcpy(buf + off, &plates[i], sizeof(plate_text_entry));
        off += sizeof(plate_text_entry);
    }
    return off;
}

inline bool deserialize_geo_report(const uint8_t* payload, uint16_t len,
                                    geo_report_payload& out,
                                    detection_entry* dets) {
    if (len < sizeof(geo_report_payload)) return false;
    std::memcpy(&out, payload, sizeof(out));
    if (out.num_detections > kMaxDetections) return false;
    if (len < sizeof(geo_report_payload) + out.num_detections * sizeof(detection_entry))
        return false;

    const uint8_t* p = payload + sizeof(geo_report_payload);
    for (uint8_t i = 0; i < out.num_detections; ++i) {
        std::memcpy(&dets[i], p, sizeof(detection_entry));
        dets[i].cx = ntohs(dets[i].cx);
        dets[i].cy = ntohs(dets[i].cy);
        dets[i].w  = ntohs(dets[i].w);
        dets[i].h  = ntohs(dets[i].h);
        p += sizeof(detection_entry);
    }
    return true;
}

/// Deserialize geo_report with optional plate text entries.
inline bool deserialize_geo_report(const uint8_t* payload, uint16_t len,
                                    geo_report_payload& out,
                                    detection_entry* dets,
                                    plate_text_entry* plates) {
    if (len < sizeof(geo_report_payload)) return false;
    std::memcpy(&out, payload, sizeof(out));
    if (out.num_detections > kMaxDetections) return false;
    if (out.num_plates > kMaxDetections) return false;
    std::size_t min_len = sizeof(geo_report_payload) +
                          out.num_detections * sizeof(detection_entry) +
                          out.num_plates * sizeof(plate_text_entry);
    if (len < min_len) return false;

    const uint8_t* p = payload + sizeof(geo_report_payload);
    for (uint8_t i = 0; i < out.num_detections; ++i) {
        std::memcpy(&dets[i], p, sizeof(detection_entry));
        dets[i].cx = ntohs(dets[i].cx);
        dets[i].cy = ntohs(dets[i].cy);
        dets[i].w  = ntohs(dets[i].w);
        dets[i].h  = ntohs(dets[i].h);
        p += sizeof(detection_entry);
    }
    for (uint8_t i = 0; i < out.num_plates; ++i) {
        std::memcpy(&plates[i], p, sizeof(plate_text_entry));
        p += sizeof(plate_text_entry);
    }
    return true;
}

// ── Serialization: record_cmd ───────────────────────────────────────────────

inline std::size_t serialize_record_cmd(uint8_t* buf, uint8_t node_id,
                                         uint32_t seq, uint32_t ts_ms,
                                         uint8_t zone_id, uint8_t det_cls,
                                         uint8_t confidence,
                                         uint32_t pre_seq, uint32_t post_seq) {
    auto off = serialize_header(buf, msg_type::record_cmd, node_id,
                                sizeof(record_cmd_payload), seq, ts_ms);
    record_cmd_payload rc{};
    rc.zone_id    = zone_id;
    rc.detect_cls = det_cls;
    rc.confidence = confidence;
    rc.pad        = 0;
    rc.pre_seq    = htonl(pre_seq);
    rc.post_seq   = htonl(post_seq);
    std::memcpy(buf + off, &rc, sizeof(rc));
    return off + sizeof(rc);
}

inline bool deserialize_record_cmd(const uint8_t* payload, uint16_t len,
                                    record_cmd_payload& out) {
    if (len < sizeof(record_cmd_payload)) return false;
    std::memcpy(&out, payload, sizeof(out));
    out.pre_seq  = ntohl(out.pre_seq);
    out.post_seq = ntohl(out.post_seq);
    return true;
}

// ── Serialization: snapshot_request ──────────────────────────────────────────

inline std::size_t serialize_snapshot_request(uint8_t* buf, uint8_t node_id,
                                               uint32_t seq, uint32_t ts_ms,
                                               uint32_t request_id,
                                               uint8_t max_quality) {
    auto off = serialize_header(buf, msg_type::snapshot_request, node_id,
                                sizeof(snapshot_request_payload), seq, ts_ms);
    snapshot_request_payload sp{};
    sp.request_id  = htonl(request_id);
    sp.max_quality = max_quality;
    std::memcpy(buf + off, &sp, sizeof(sp));
    return off + sizeof(sp);
}

inline bool deserialize_snapshot_request(const uint8_t* payload, uint16_t len,
                                          snapshot_request_payload& out) {
    if (len < sizeof(snapshot_request_payload)) return false;
    std::memcpy(&out, payload, sizeof(out));
    out.request_id = ntohl(out.request_id);
    return true;
}

// ── Serialization: snapshot_response ─────────────────────────────────────────

inline std::size_t serialize_snapshot_response(uint8_t* buf, uint8_t node_id,
                                                uint32_t seq, uint32_t ts_ms,
                                                uint32_t request_id,
                                                uint16_t frame_w, uint16_t frame_h,
                                                uint32_t total_bytes) {
    auto off = serialize_header(buf, msg_type::snapshot_response, node_id,
                                sizeof(snapshot_response_payload), seq, ts_ms);
    snapshot_response_payload sr{};
    sr.request_id   = htonl(request_id);
    sr.frame_width  = htons(frame_w);
    sr.frame_height = htons(frame_h);
    sr.total_bytes  = htonl(total_bytes);
    std::memcpy(buf + off, &sr, sizeof(sr));
    return off + sizeof(sr);
}

inline bool deserialize_snapshot_response(const uint8_t* payload, uint16_t len,
                                           snapshot_response_payload& out) {
    if (len < sizeof(snapshot_response_payload)) return false;
    std::memcpy(&out, payload, sizeof(out));
    out.request_id   = ntohl(out.request_id);
    out.frame_width  = ntohs(out.frame_width);
    out.frame_height = ntohs(out.frame_height);
    out.total_bytes  = ntohl(out.total_bytes);
    return true;
}

} // namespace demo
