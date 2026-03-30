/// @file decision_node.cpp
/// @brief Decision node: receive multicast feeds, gap detection, NACK/ACK.

#include "decision_node.hpp"
#include "message_auth.hpp"

namespace demo {

// ── run ─────────────────────────────────────────────────────────────────────

int decision_node::run() {
    boot_time_ = clk::now();
    last_ack_check_ = boot_time_;

    // --- RX socket: multicast receiver ---
    thetis::net::udp_socket rx;
    if (!rx.valid()) { std::fprintf(stderr, "decision: rx socket failed\n"); return 1; }
    rx.set_nonblocking();
    rx.set_reuse_addr();

    auto bind_ep = thetis::net::endpoint::any(cfg_.mcast_port);
    if (!rx.bind(bind_ep)) { std::fprintf(stderr, "decision: bind %u failed\n", cfg_.mcast_port); return 1; }

    auto mcast_ep = thetis::net::endpoint::multicast(cfg_.mcast_group, cfg_.mcast_port);
    if (!rx.join_multicast(mcast_ep)) { std::fprintf(stderr, "decision: join multicast failed\n"); return 1; }
    rx_sock_ = &rx;

    // --- TX socket: unicast for NACKs/ACKs ---
    thetis::net::udp_socket tx;
    if (!tx.valid()) { std::fprintf(stderr, "decision: tx socket failed\n"); return 1; }
    tx.set_nonblocking();
    tx_sock_ = &tx;

    // --- Event loop ---
    thetis::net::event_loop loop;
    if (!loop.valid()) { std::fprintf(stderr, "decision: event loop failed\n"); return 1; }
    loop_ = &loop;

    loop.add(rx);
    loop.add(tx);

    arm_recv();

    // Print PQC identity fingerprint
    identity_.print_fingerprint();

    std::fprintf(stderr, "decision: running (mcast=%s:%u, ack_interval=%ums, nack_timeout=%ums)\n",
                 cfg_.mcast_group, cfg_.mcast_port,
                 cfg_.ack_interval_ms, cfg_.nack_timeout_ms);

    while (!stopped_.load(std::memory_order_acquire)) {
        loop.run_once(10);  // 10ms poll
        check_gaps_and_ack();
    }

    loop_ = nullptr;
    rx_sock_ = nullptr;
    tx_sock_ = nullptr;
    return 0;
}

// ── handle_packet ───────────────────────────────────────────────────────────

void decision_node::handle_packet(const uint8_t* data, std::size_t len,
                                   const thetis::net::endpoint& from) {
    // Verify and strip MAC
    auto msg_len = verify_mac(data, len);
    if (msg_len == 0) return;  // MAC verification failed
    len = msg_len;

    // Copy to mutable buffer for potential AEAD decryption
    uint8_t pkt[kMaxDatagram];
    if (len > kMaxDatagram) return;
    std::memcpy(pkt, data, len);

    msg_header hdr{};
    if (!deserialize_header(pkt, len, hdr)) return;
    if (hdr.node_id >= kMaxSensors) return;

    // If this is camera data, it's AEAD-encrypted — decrypt the payload
    if (static_cast<msg_type>(hdr.type) == msg_type::data &&
        len > kHeaderSize + thetis::crypto::kAeadOverhead) {
        auto dec_len = decrypt_payload(pkt, len);
        if (dec_len > 0) {
            len = dec_len;
            // Re-parse header to get correct payload_len
            deserialize_header(pkt, len, hdr);
        }
        // If decryption fails, it might be unencrypted scalar data — proceed anyway
    }

    switch (static_cast<msg_type>(hdr.type)) {
    case msg_type::data:
        handle_data(hdr, pkt + kHeaderSize, from);
        break;
    case msg_type::trigger:
        handle_trigger(hdr, pkt + kHeaderSize);
        break;
    case msg_type::heartbeat:
        sensors_[hdr.node_id].active = true;
        sensors_[hdr.node_id].last_recv_ms = elapsed_ms();
        break;
    case msg_type::geo_report:
        handle_geo_report(hdr, pkt + kHeaderSize);
        break;
    case msg_type::snapshot_response:
        handle_snapshot_response(hdr, pkt + kHeaderSize);
        break;
    default:
        break;  // ignore NACKs/ACKs (we send those, not receive)
    }
}

// ── handle_data ─────────────────────────────────────────────────────────────

void decision_node::handle_data(const msg_header& hdr, const uint8_t* /*payload*/,
                                 const thetis::net::endpoint& from) {
    auto& ss = sensors_[hdr.node_id];
    ss.active = true;
    ss.last_recv_ms = elapsed_ms();
    ss.data_count++;

    // Record feedback endpoint (sender IP + configured feedback port)
    // Use sender's IP but the sensor's feedback port (sensor binds there for NACKs)
    uint16_t fb_port = htons(static_cast<uint16_t>(6001 + hdr.node_id));
    ss.feedback_ep = thetis::net::endpoint{from.ip, fb_port};

    // Send zone definitions to new camera sensors (once, after we know their endpoint)
    if (!zones_sent_[hdr.node_id] && ss.data_count >= 5) {
        zones_sent_[hdr.node_id] = true;
        send_zone_define(hdr.node_id);
    }

    uint32_t seq = hdr.sequence;

    if (seq == ss.expected_seq) {
        // In order — advance
        ss.expected_seq = seq + 1;
        // Clear gap if we've caught up
        if (ss.gap_first != 0 && ss.expected_seq > ss.gap_last) {
            ss.gap_first = 0;
            ss.gap_last  = 0;
        }
    } else if (seq > ss.expected_seq) {
        // Gap detected: missing [expected_seq, seq-1]
        ss.gap_first = ss.expected_seq;
        ss.gap_last  = seq - 1;
        ss.expected_seq = seq + 1;

        std::fprintf(stderr, "decision: sensor %u gap [%u..%u]\n",
                     hdr.node_id, ss.gap_first, ss.gap_last);
    }
    // else: duplicate or retransmit (seq < expected_seq) — ignore
}

// ── handle_trigger ──────────────────────────────────────────────────────────

void decision_node::handle_trigger(const msg_header& hdr, const uint8_t* pay) {
    auto& ss = sensors_[hdr.node_id];
    ss.trigger_count++;

    trigger_payload tp{};
    if (!deserialize_trigger(pay, hdr.payload_len, tp)) return;

    const char* trig_name = "unknown";
    switch (static_cast<trigger_type>(tp.trig_type)) {
    case trigger_type::threshold:       trig_name = "threshold"; break;
    case trigger_type::motion_detected: trig_name = "motion"; break;
    case trigger_type::person_detected: trig_name = "PERSON"; break;
    case trigger_type::zone_intrusion:  trig_name = "ZONE_INTRUSION"; break;
    }

    std::fprintf(stderr, "decision: sensor %u TRIGGER %s (conf=%u%%, seq=[%u..%u])\n",
                 hdr.node_id, trig_name, tp.confidence,
                 tp.seq_begin, tp.seq_end);

    if (static_cast<trigger_type>(tp.trig_type) == trigger_type::zone_intrusion) {
        zone_intrusion_count_++;
    }
}

// ── handle_geo_report ───────────────────────────────────────────────────────

void decision_node::handle_geo_report(const msg_header& hdr, const uint8_t* pay) {
    geo_report_payload gp{};
    detection_entry dets[kMaxDetections];
    plate_text_entry plates[kMaxDetections];

    // Use the plate-aware deserializer (handles num_plates == 0 correctly)
    if (!deserialize_geo_report(pay, hdr.payload_len, gp, dets, plates))
        return;

    geo_report_count_++;

    // Log detections periodically (every 50th report to avoid spam)
    if (geo_report_count_ % 50 == 1) {
        std::fprintf(stderr, "decision: sensor %u geo_report: %u detections, %u plates (total reports: %u)\n",
                     hdr.node_id, gp.num_detections, gp.num_plates, geo_report_count_);
        for (uint8_t i = 0; i < gp.num_detections; ++i) {
            const char* cls = "?";
            switch (static_cast<detect_class>(dets[i].class_id)) {
            case detect_class::person:  cls = "person"; break;
            case detect_class::vehicle: cls = "vehicle"; break;
            case detect_class::plate:   cls = "plate"; break;
            }
            std::fprintf(stderr, "  [%u] %s conf=%u%% at (%u,%u) %ux%u\n",
                         i, cls, dets[i].confidence,
                         dets[i].cx, dets[i].cy, dets[i].w, dets[i].h);
        }
        for (uint8_t i = 0; i < gp.num_plates; ++i) {
            std::string text(plates[i].text,
                             std::min(static_cast<std::size_t>(plates[i].text_len),
                                      kMaxPlateText));
            std::fprintf(stderr, "  plate[%u] det=%u \"%s\" conf=%u%%\n",
                         i, plates[i].det_index, text.c_str(), plates[i].confidence);
        }
    }
}

// ── handle_snapshot_response ────────────────────────────────────────────────

void decision_node::handle_snapshot_response(const msg_header& hdr, const uint8_t* pay) {
    snapshot_response_payload sr{};
    if (!deserialize_snapshot_response(pay, hdr.payload_len, sr)) return;
    std::fprintf(stderr, "decision: sensor %u snapshot response id=%u %ux%u (%u bytes)\n",
                 hdr.node_id, sr.request_id, sr.frame_width, sr.frame_height,
                 sr.total_bytes);
}

// ── request_snapshot ────────────────────────────────────────────────────────

void decision_node::request_snapshot(uint8_t node_id, uint8_t quality) {
    if (node_id >= kMaxSensors || !sensors_[node_id].active) {
        std::fprintf(stderr, "decision: cannot snapshot sensor %u (not active)\n", node_id);
        return;
    }

    uint32_t req_id = next_snapshot_id_++;
    uint8_t buf[kMaxDatagram];
    auto len = serialize_snapshot_request(buf, node_id, out_seq_++, elapsed_ms(),
                                           req_id, quality);
    len = append_mac(buf, len);

    auto& ss = sensors_[node_id];
    loop_->async_send_to(*tx_sock_, buf, len, ss.feedback_ep,
                         [](thetis::net::completion&) {});
    loop_->flush();

    std::fprintf(stderr, "decision: sent snapshot_request to sensor %u (id=%u, quality=%u)\n",
                 node_id, req_id, quality);
}

// ── send_zone_define ────────────────────────────────────────────────────────

void decision_node::send_zone_define(uint8_t node_id) {
    // Demo zone: rectangle in the center of a 640×480 frame
    // Polygon: (160,120) → (480,120) → (480,360) → (160,360)
    uint16_t vx[] = {160, 480, 480, 160};
    uint16_t vy[] = {120, 120, 360, 360};

    uint8_t buf[kMaxDatagram];
    auto len = serialize_zone_define(buf, node_id, out_seq_++, elapsed_ms(),
                                      0,    // zone_id = 0
                                      static_cast<uint8_t>(detect_class::person),
                                      vx, vy, 4,
                                      50,   // pre_seconds_x10 = 5.0s
                                      30);  // post_seconds_x10 = 3.0s
    len = append_mac(buf, len);

    auto& ss = sensors_[node_id];
    loop_->async_send_to(*tx_sock_, buf, len, ss.feedback_ep,
                         [](thetis::net::completion&) {});
    loop_->flush();

    std::fprintf(stderr, "decision: sent zone_define to sensor %u (center rect, person class)\n",
                 node_id);
}

// ── check_gaps_and_ack ──────────────────────────────────────────────────────

void decision_node::check_gaps_and_ack() {
    auto now = clk::now();
    auto since_last = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_ack_check_);
    if (since_last.count() < cfg_.ack_interval_ms) return;
    last_ack_check_ = now;

    for (std::size_t i = 0; i < kMaxSensors; ++i) {
        auto& ss = sensors_[i];
        if (!ss.active) continue;

        // Send NACK if there's an outstanding gap
        if (ss.gap_first != 0 && ss.gap_first < ss.expected_seq) {
            send_nack(static_cast<uint8_t>(i), ss.gap_first, ss.gap_last);
            ss.nack_count++;
            ss.gap_first = 0;  // one NACK per gap period
            ss.gap_last  = 0;
        }

        // Send periodic ACK
        if (ss.expected_seq > 1 && ss.expected_seq - 1 > ss.highest_acked) {
            send_ack(static_cast<uint8_t>(i), ss.expected_seq - 1);
            ss.highest_acked = ss.expected_seq - 1;
        }
    }
}

// ── send_nack ───────────────────────────────────────────────────────────────

void decision_node::send_nack(uint8_t node_id, uint32_t first, uint32_t last) {
    uint8_t buf[kMaxDatagram];
    auto len = serialize_nack(buf, node_id, out_seq_++, elapsed_ms(), first, last);
    len = append_mac(buf, len);

    auto& ss = sensors_[node_id];
    loop_->async_send_to(*tx_sock_, buf, len, ss.feedback_ep,
                         [](thetis::net::completion&) {});
    loop_->flush();

    std::fprintf(stderr, "decision: NACK sensor %u [%u..%u]\n", node_id, first, last);
}

// ── send_ack ────────────────────────────────────────────────────────────────

void decision_node::send_ack(uint8_t node_id, uint32_t ack_seq) {
    uint8_t buf[kMaxDatagram];
    auto len = serialize_ack(buf, node_id, out_seq_++, elapsed_ms(), ack_seq);
    len = append_mac(buf, len);

    auto& ss = sensors_[node_id];
    loop_->async_send_to(*tx_sock_, buf, len, ss.feedback_ep,
                         [](thetis::net::completion&) {});
    loop_->flush();
}

// ── arm_recv ────────────────────────────────────────────────────────────────

void decision_node::arm_recv() {
    auto* self = this;
    loop_->async_recv_from(*rx_sock_, rx_buf_, sizeof(rx_buf_),
        [](thetis::net::completion& c) {
            auto* node = static_cast<decision_node*>(c.user_data);
            if (c.error == 0 && c.bytes_transferred > 0) {
                node->handle_packet(node->rx_buf_,
                                    static_cast<std::size_t>(c.bytes_transferred),
                                    c.remote);
            }
            node->arm_recv();
        }, self);
}

} // namespace demo
