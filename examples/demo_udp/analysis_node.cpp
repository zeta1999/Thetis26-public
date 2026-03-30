/// @file analysis_node.cpp
/// @brief Analysis node implementation: snapshot collection, zone management.

#include "analysis_node.hpp"
#include "message_auth.hpp"

#include <sstream>

namespace demo {

// ── run ─────────────────────────────────────────────────────────────────────

int analysis_node::run() {
    boot_time_ = clk::now();

    // RX: multicast receiver
    thetis::net::udp_socket rx;
    if (!rx.valid()) { std::fprintf(stderr, "analysis: rx socket failed\n"); return 1; }
    rx.set_nonblocking();
    rx.set_reuse_addr();

    auto bind_ep = thetis::net::endpoint::any(cfg_.mcast_port);
    if (!rx.bind(bind_ep)) return 1;

    auto mcast_ep = thetis::net::endpoint::multicast(cfg_.mcast_group, cfg_.mcast_port);
    if (!rx.join_multicast(mcast_ep)) return 1;
    rx_sock_ = &rx;

    // TX: unicast for commands
    thetis::net::udp_socket tx;
    if (!tx.valid()) return 1;
    tx.set_nonblocking();
    tx_sock_ = &tx;

    // Event loop
    thetis::net::event_loop loop;
    if (!loop.valid()) return 1;
    loop_ = &loop;

    loop.add(rx);
    loop.add(tx);
    arm_recv();

    identity_.print_fingerprint();
    std::fprintf(stderr, "analysis: running (mcast=%s:%u)\n",
                 cfg_.mcast_group, cfg_.mcast_port);

    while (!stopped_.load(std::memory_order_acquire)) {
        loop.run_once(10);
    }

    loop_ = nullptr;
    rx_sock_ = nullptr;
    tx_sock_ = nullptr;
    return 0;
}

// ── handle_packet ───────────────────────────────────────────────────────────

void analysis_node::handle_packet(const uint8_t* data, std::size_t len,
                                   const thetis::net::endpoint& from) {
    auto msg_len = verify_mac(data, len);
    if (msg_len == 0) return;
    len = msg_len;

    uint8_t pkt[kMaxDatagram];
    if (len > kMaxDatagram) return;
    std::memcpy(pkt, data, len);

    msg_header hdr{};
    if (!deserialize_header(pkt, len, hdr)) return;
    if (hdr.node_id >= kMaxSensors) return;

    // Track sensor endpoint
    auto& si = sensors_[hdr.node_id];
    si.active = true;
    si.last_recv_ms = elapsed_ms();
    uint16_t fb_port = htons(static_cast<uint16_t>(6001 + hdr.node_id));
    si.feedback_ep = thetis::net::endpoint{from.ip, fb_port};

    switch (static_cast<msg_type>(hdr.type)) {
    case msg_type::geo_report:
        handle_geo_report(hdr, pkt + kHeaderSize);
        break;
    case msg_type::snapshot_response:
        handle_snapshot_response(hdr, pkt + kHeaderSize);
        break;
    default:
        break;
    }
}

// ── handle_geo_report ───────────────────────────────────────────────────────

void analysis_node::handle_geo_report(const msg_header& hdr,
                                       const uint8_t* pay) {
    detection_report report{};
    report.sensor_id = hdr.node_id;
    report.timestamp_ms = hdr.timestamp_ms;

    geo_report_payload gp{};
    if (!deserialize_geo_report(pay, hdr.payload_len, gp,
                                report.detections, report.plates))
        return;

    report.num_detections = gp.num_detections;
    report.num_plates = gp.num_plates;

    auto& si = sensors_[hdr.node_id];
    si.recent_reports.push_back(report);
    // Keep only last 100 reports
    if (si.recent_reports.size() > 100)
        si.recent_reports.erase(si.recent_reports.begin());

    if (detection_cb_) detection_cb_(report);
}

// ── handle_snapshot_response ────────────────────────────────────────────────

void analysis_node::handle_snapshot_response(const msg_header& hdr,
                                              const uint8_t* pay) {
    snapshot_response_payload sr{};
    if (!deserialize_snapshot_response(pay, hdr.payload_len, sr)) return;

    // Find or create pending snapshot
    snapshot_data* sd = nullptr;
    for (auto& ps : pending_snapshots_) {
        if (ps.request_id == sr.request_id) { sd = &ps; break; }
    }
    if (!sd) {
        for (auto& ps : pending_snapshots_) {
            if (!ps.request_id) { sd = &ps; break; }
        }
    }
    if (!sd) return;

    sd->request_id = sr.request_id;
    sd->sensor_id = hdr.node_id;
    sd->width = sr.frame_width;
    sd->height = sr.frame_height;
    sd->total_bytes = sr.total_bytes;

    std::fprintf(stderr, "analysis: snapshot response id=%u from sensor %u (%ux%u, %u bytes)\n",
                 sr.request_id, hdr.node_id, sr.frame_width, sr.frame_height,
                 sr.total_bytes);

    // Mark complete for the callback (actual JPEG data arrives as chunked packets)
    sd->complete = true;
    if (snapshot_cb_) snapshot_cb_(*sd);
}

// ── request_snapshot ────────────────────────────────────────────────────────

void analysis_node::request_snapshot(uint8_t node_id, uint8_t quality) {
    if (node_id >= kMaxSensors || !sensors_[node_id].active) {
        std::fprintf(stderr, "analysis: sensor %u not active\n", node_id);
        return;
    }

    static uint32_t next_id = 1;
    uint32_t req_id = next_id++;

    uint8_t buf[kMaxDatagram];
    auto len = serialize_snapshot_request(buf, node_id, out_seq_++,
                                           elapsed_ms(), req_id, quality);
    len = append_mac(buf, len);

    loop_->async_send_to(*tx_sock_, buf, len, sensors_[node_id].feedback_ep,
                         [](thetis::net::completion&) {});
    loop_->flush();

    std::fprintf(stderr, "analysis: snapshot request sent to sensor %u (id=%u)\n",
                 node_id, req_id);
}

// ── define_zone ─────────────────────────────────────────────────────────────

void analysis_node::define_zone(uint8_t node_id, const zone_suggestion& zone) {
    if (node_id >= kMaxSensors || !sensors_[node_id].active) return;
    if (zone.vertices.empty()) return;

    uint16_t vx[kMaxZoneVertices]{}, vy[kMaxZoneVertices]{};
    uint8_t n = static_cast<uint8_t>(
        std::min(zone.vertices.size(), static_cast<std::size_t>(kMaxZoneVertices)));
    for (uint8_t i = 0; i < n; i++) {
        vx[i] = zone.vertices[i].first;
        vy[i] = zone.vertices[i].second;
    }

    uint8_t buf[kMaxDatagram];
    auto len = serialize_zone_define(buf, node_id, out_seq_++, elapsed_ms(),
                                      zone.zone_id, zone.trigger_class,
                                      vx, vy, n,
                                      static_cast<uint16_t>(zone.pre_seconds * 10),
                                      static_cast<uint16_t>(zone.post_seconds * 10));
    len = append_mac(buf, len);

    loop_->async_send_to(*tx_sock_, buf, len, sensors_[node_id].feedback_ep,
                         [](thetis::net::completion&) {});
    loop_->flush();

    std::fprintf(stderr, "analysis: zone %u defined on sensor %u (%zu vertices, class=%u)\n",
                 zone.zone_id, node_id, zone.vertices.size(), zone.trigger_class);
}

// ── clear_zones ─────────────────────────────────────────────────────────────

void analysis_node::clear_zones(uint8_t node_id, uint8_t zone_id) {
    if (node_id >= kMaxSensors || !sensors_[node_id].active) return;

    uint8_t buf[kMaxDatagram];
    auto len = serialize_zone_clear(buf, node_id, out_seq_++, elapsed_ms(), zone_id);
    len = append_mac(buf, len);

    loop_->async_send_to(*tx_sock_, buf, len, sensors_[node_id].feedback_ep,
                         [](thetis::net::completion&) {});
    loop_->flush();
}

// ── apply_zone_suggestions ──────────────────────────────────────────────────

void analysis_node::apply_zone_suggestions(uint8_t node_id,
                                            const std::vector<zone_suggestion>& zones) {
    // Clear existing zones first
    clear_zones(node_id, 0xFF);

    // Apply each suggestion
    for (const auto& z : zones) {
        define_zone(node_id, z);
    }

    std::fprintf(stderr, "analysis: applied %zu zone suggestions to sensor %u\n",
                 zones.size(), node_id);
}

// ── generate_ai_report ──────────────────────────────────────────────────────

std::string analysis_node::generate_ai_report(uint8_t node_id) const {
    if (node_id >= kMaxSensors) return "{}";

    const auto& si = sensors_[node_id];
    std::ostringstream ss;

    ss << "{\n";
    ss << "  \"sensor_id\": " << static_cast<int>(node_id) << ",\n";
    ss << "  \"active\": " << (si.active ? "true" : "false") << ",\n";
    ss << "  \"recent_detections\": [\n";

    // Include last 10 reports
    int start = static_cast<int>(si.recent_reports.size()) - 10;
    if (start < 0) start = 0;

    for (int i = start; i < static_cast<int>(si.recent_reports.size()); i++) {
        const auto& r = si.recent_reports[static_cast<std::size_t>(i)];
        if (i > start) ss << ",\n";
        ss << "    {\"timestamp_ms\": " << r.timestamp_ms
           << ", \"detections\": [";

        for (uint8_t d = 0; d < r.num_detections; d++) {
            if (d > 0) ss << ", ";
            const char* cls = "unknown";
            switch (static_cast<detect_class>(r.detections[d].class_id)) {
            case detect_class::person:  cls = "person"; break;
            case detect_class::vehicle: cls = "vehicle"; break;
            case detect_class::plate:   cls = "plate"; break;
            }
            ss << "{\"class\": \"" << cls
               << "\", \"confidence\": " << static_cast<int>(r.detections[d].confidence)
               << ", \"cx\": " << r.detections[d].cx
               << ", \"cy\": " << r.detections[d].cy
               << ", \"w\": " << r.detections[d].w
               << ", \"h\": " << r.detections[d].h << "}";
        }
        ss << "]";

        if (r.num_plates > 0) {
            ss << ", \"plates\": [";
            for (uint8_t p = 0; p < r.num_plates; p++) {
                if (p > 0) ss << ", ";
                std::string text(r.plates[p].text,
                                 std::min(static_cast<std::size_t>(r.plates[p].text_len),
                                          kMaxPlateText));
                ss << "{\"text\": \"" << text
                   << "\", \"confidence\": " << static_cast<int>(r.plates[p].confidence) << "}";
            }
            ss << "]";
        }
        ss << "}";
    }

    ss << "\n  ],\n";
    ss << "  \"zone_format\": {\n";
    ss << "    \"description\": \"Define trigger zones as polygons in pixel coordinates (640x480 frame)\",\n";
    ss << "    \"schema\": {\n";
    ss << "      \"zone_id\": \"0-15\",\n";
    ss << "      \"trigger_class\": \"0=person, 1=vehicle, 2=plate, 255=any\",\n";
    ss << "      \"vertices\": [{\"x\": \"uint16\", \"y\": \"uint16\"}],\n";
    ss << "      \"pre_seconds\": \"float, buffer before trigger\",\n";
    ss << "      \"post_seconds\": \"float, buffer after trigger\"\n";
    ss << "    },\n";
    ss << "    \"example\": {\n";
    ss << "      \"zone_id\": 0,\n";
    ss << "      \"trigger_class\": 0,\n";
    ss << "      \"vertices\": [{\"x\": 100, \"y\": 200}, {\"x\": 400, \"y\": 200}, "
       << "{\"x\": 400, \"y\": 400}, {\"x\": 100, \"y\": 400}],\n";
    ss << "      \"pre_seconds\": 5.0,\n";
    ss << "      \"post_seconds\": 3.0,\n";
    ss << "      \"description\": \"Door entrance - trigger on person\"\n";
    ss << "    }\n";
    ss << "  }\n";
    ss << "}\n";

    return ss.str();
}

// ── arm_recv ────────────────────────────────────────────────────────────────

void analysis_node::arm_recv() {
    auto* self = this;
    loop_->async_recv_from(*rx_sock_, rx_buf_, sizeof(rx_buf_),
        [](thetis::net::completion& c) {
            auto* node = static_cast<analysis_node*>(c.user_data);
            if (c.error == 0 && c.bytes_transferred > 0) {
                node->handle_packet(node->rx_buf_,
                                    static_cast<std::size_t>(c.bytes_transferred),
                                    c.remote);
            }
            node->arm_recv();
        }, self);
}

} // namespace demo
