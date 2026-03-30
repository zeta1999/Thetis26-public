/// @file sensor_node.cpp
/// @brief Sensor node implementation: generate, buffer, multicast, retransmit.

#include "sensor_node.hpp"
#include "message_auth.hpp"

#ifdef THETIS_HAS_NCNN
// stb_image for JPEG→grayscale decode (implementation in ncnn_detector.cpp)
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "stb_image.h"

/// Decode JPEG to grayscale at the motion detection analysis resolution.
/// Returns a vector of grayscale pixels, or empty on failure.
static std::vector<uint8_t> jpeg_to_gray(const uint8_t* jpeg, std::size_t jpeg_len,
                                          int target_w, int target_h) {
    int w = 0, h = 0, c = 0;
    unsigned char* rgb = stbi_load_from_memory(
        jpeg, static_cast<int>(jpeg_len), &w, &h, &c, 1);  // 1 = grayscale
    if (!rgb) return {};

    // If already at target resolution, use directly
    if (w == target_w && h == target_h) {
        std::vector<uint8_t> gray(rgb, rgb + w * h);
        stbi_image_free(rgb);
        return gray;
    }

    // Simple area-average downscale to target resolution
    std::vector<uint8_t> gray(static_cast<std::size_t>(target_w * target_h));
    for (int ty = 0; ty < target_h; ty++) {
        int sy = ty * h / target_h;
        for (int tx = 0; tx < target_w; tx++) {
            int sx = tx * w / target_w;
            gray[static_cast<std::size_t>(ty * target_w + tx)] =
                rgb[static_cast<std::size_t>(sy * w + sx)];
        }
    }
    stbi_image_free(rgb);
    return gray;
}
#endif

namespace demo {

// ── run ─────────────────────────────────────────────────────────────────────

int sensor_node::run() {
    boot_time_ = clk::now();
    last_send_ = boot_time_;

    // --- TX socket: multicast sender ---
    thetis::net::udp_socket tx;
    if (!tx.valid()) { std::fprintf(stderr, "sensor %u: tx socket failed\n", cfg_.node_id); return 1; }
    tx.set_nonblocking();
    tx.set_multicast_ttl(1);
    tx.set_multicast_loop(true);   // see own packets in loopback testing
    tx_sock_ = &tx;

    // --- RX socket: unicast feedback (NACK/ACK from decision node) ---
    thetis::net::udp_socket rx;
    if (!rx.valid()) { std::fprintf(stderr, "sensor %u: rx socket failed\n", cfg_.node_id); return 1; }
    rx.set_nonblocking();
    rx.set_reuse_addr();
    auto fb_ep = thetis::net::endpoint::any(cfg_.feedback_port);
    if (!rx.bind(fb_ep)) { std::fprintf(stderr, "sensor %u: bind feedback port %u failed\n", cfg_.node_id, cfg_.feedback_port); return 1; }
    rx_sock_ = &rx;

    // --- Event loop ---
    thetis::net::event_loop loop;
    if (!loop.valid()) { std::fprintf(stderr, "sensor %u: event loop failed\n", cfg_.node_id); return 1; }
    loop_ = &loop;

    loop.add(tx);
    loop.add(rx);

    // Start receiving feedback
    arm_recv();

    // Print PQC identity fingerprint
    identity_.print_fingerprint();

    std::fprintf(stderr, "sensor %u: running (type=%u, rate=%.0f pkt/s, mcast=%s:%u, fb=%u)\n",
                 cfg_.node_id, static_cast<unsigned>(cfg_.type),
                 cc_.send_rate(), cfg_.mcast_group, cfg_.mcast_port, cfg_.feedback_port);

    // Main loop: poll + generate at the congestion-controlled rate
    while (!stopped_.load(std::memory_order_acquire)) {
        auto now = clk::now();
        auto interval = std::chrono::duration<double, std::milli>(cc_.interval_ms());
        auto since_last = std::chrono::duration_cast<std::chrono::duration<double, std::milli>>(now - last_send_);

        if (since_last >= interval) {
            generate_and_send();
            last_send_ = now;
        }

        // Poll with short timeout (1ms) so we can check the send rate
        int n = loop.run_once(1);
        (void)n;
    }

    loop_ = nullptr;
    tx_sock_ = nullptr;
    rx_sock_ = nullptr;
    return 0;
}

// ── generate_and_send ───────────────────────────────────────────────────────

void sensor_node::generate_and_send() {
    uint32_t seq = next_seq_++;
    uint32_t ts  = elapsed_ms();

    sensor_sample& sample = buffer_[seq & kBufMask];
    sample.sequence     = seq;
    sample.timestamp_ms = ts;
    sample.wire_len     = 0;

    // Serialize based on sensor type
    switch (cfg_.type) {
    case sensor_type::temperature: {
        float val = temp_gen_.next(ts);
        sample.wire_len = static_cast<uint16_t>(
            serialize_scalar(sample.wire, cfg_.node_id, seq, ts,
                             sensor_type::temperature, val));
        // Check threshold trigger
        if (threshold_.check(sensor_type::temperature, val)) {
            uint8_t trig_buf[kMaxDatagram];
            auto trig_len = serialize_trigger(
                trig_buf, cfg_.node_id, next_seq_++, ts,
                threshold_.type(), threshold_.confidence(),
                seq, seq);
            trig_len = append_mac(trig_buf, trig_len);
            auto dest = thetis::net::endpoint::multicast(cfg_.mcast_group, cfg_.mcast_port);
            loop_->async_send_to(*tx_sock_, trig_buf, trig_len, dest,
                                 [](thetis::net::completion&) {});
        }
        break;
    }
    case sensor_type::humidity: {
        float val = hum_gen_.next(ts);
        sample.wire_len = static_cast<uint16_t>(
            serialize_scalar(sample.wire, cfg_.node_id, seq, ts,
                             sensor_type::humidity, val));
        if (threshold_.check(sensor_type::humidity, val)) {
            uint8_t trig_buf[kMaxDatagram];
            auto trig_len = serialize_trigger(
                trig_buf, cfg_.node_id, next_seq_++, ts,
                threshold_.type(), threshold_.confidence(),
                seq, seq);
            trig_len = append_mac(trig_buf, trig_len);
            auto dest = thetis::net::endpoint::multicast(cfg_.mcast_group, cfg_.mcast_port);
            loop_->async_send_to(*tx_sock_, trig_buf, trig_len, dest,
                                 [](thetis::net::completion&) {});
        }
        break;
    }
    case sensor_type::camera: {
        uint16_t frame_id, chunk_index, total_chunks;
        uint8_t chunk_data[kEffectiveChunkData];
        uint16_t chunk_len;

        if (cfg_.use_real_camera) {
            // Real camera: pull next chunk from frame_source
            if (!frame_src_.next_chunk(chunk_data, kEffectiveChunkData,
                                       frame_id, chunk_index, total_chunks, chunk_len)) {
                return;  // no frame available yet, skip this tick
            }
        } else {
            // Fake camera: single-chunk random data
            frame_id     = cam_gen_.next_frame_id();
            chunk_index  = 0;
            total_chunks = 1;
            chunk_len    = static_cast<uint16_t>(
                cam_gen_.generate_chunk(chunk_data, std::min(kEffectiveChunkData, std::size_t{1024})));
        }

        // Serialize camera header + chunk
        auto off = serialize_header(sample.wire, msg_type::data, cfg_.node_id,
                                    static_cast<uint16_t>(sizeof(camera_payload) + chunk_len),
                                    seq, ts);
        camera_payload cp{};
        cp.frame_id     = htons(frame_id);
        cp.chunk_index  = htons(chunk_index);
        cp.total_chunks = htons(total_chunks);
        cp.chunk_len    = htons(chunk_len);
        std::memcpy(sample.wire + off, &cp, sizeof(cp));
        off += sizeof(cp);
        std::memcpy(sample.wire + off, chunk_data, chunk_len);
        off += chunk_len;

        // Encrypt camera payload with AEAD (header stays plaintext as AD)
        auto enc_len = encrypt_payload(sample.wire, off);
        if (enc_len > 0) off = enc_len;
        sample.wire_len = static_cast<uint16_t>(off);

        // Buffer JPEG frames for pre/post-trigger recording
        if (cfg_.use_real_camera && chunk_index == 0) {
            const auto& frame = frame_src_.current_frame();
            if (!frame.empty()) {
                video_buf_.push(seq, ts, frame.data(), frame.size());
            }
        }

        // Only run triggers/detectors on first chunk of each frame
        if (chunk_index == 0) {
            if (motion_.check()) {
                trigger_type tt = motion_.type();
                uint8_t conf = motion_.confidence();
                if (person_.check()) {
                    tt   = person_.type();
                    conf = person_.confidence();
                }
                uint8_t trig_buf[kMaxDatagram];
                auto trig_len = serialize_trigger(
                    trig_buf, cfg_.node_id, next_seq_++, ts,
                    tt, conf, seq, seq);
                trig_len = append_mac(trig_buf, trig_len);
                auto dest = thetis::net::endpoint::multicast(cfg_.mcast_group, cfg_.mcast_port);
                loop_->async_send_to(*tx_sock_, trig_buf, trig_len, dest,
                                     [](thetis::net::completion&) {});
            }

            // Run pixel-diff motion detection on real camera frames
            if (cfg_.use_real_camera) {
                if (!motion_det_init_) {
                    motion_det_init_ = true;
                    motion_det_.init();
                }
#ifdef THETIS_HAS_NCNN
                const auto& mframe = frame_src_.current_frame();
                if (!mframe.empty()) {
                    auto gray = jpeg_to_gray(mframe.data(), mframe.size(),
                                             motion_det_.cfg().width,
                                             motion_det_.cfg().height);
                    if (!gray.empty()) {
                        float ratio = 0.0f;
                        if (motion_det_.check(gray.data(), gray.size(), ratio)) {
                            std::fprintf(stderr, "sensor %u: MOTION %.1f%%\n",
                                         cfg_.node_id, ratio * 100);
                        }
                    }
                }
#endif
            }

            evaluate_zones_and_report(seq, ts);
        }
        break;
    }
    case sensor_type::audio: {
        uint16_t frame_id, chunk_index, total_chunks;
        uint8_t chunk_data[kEffectiveChunkData];
        uint16_t chunk_len;

        if (cfg_.use_real_audio) {
            if (!audio_src_.next_chunk(chunk_data, kEffectiveChunkData,
                                       frame_id, chunk_index, total_chunks, chunk_len)) {
                return;  // no audio data yet
            }
        } else {
            // Fake audio: single-chunk random PCM (640 bytes = 20ms at 16kHz/16bit/mono)
            frame_id     = cam_gen_.next_frame_id();
            chunk_index  = 0;
            total_chunks = 1;
            chunk_len    = static_cast<uint16_t>(
                cam_gen_.generate_chunk(chunk_data, 640));
        }

        // Reuse camera_payload for audio chunking (same structure)
        auto off = serialize_header(sample.wire, msg_type::data, cfg_.node_id,
                                    static_cast<uint16_t>(sizeof(camera_payload) + chunk_len),
                                    seq, ts);
        camera_payload cp{};
        cp.frame_id     = htons(frame_id);
        cp.chunk_index  = htons(chunk_index);
        cp.total_chunks = htons(total_chunks);
        cp.chunk_len    = htons(chunk_len);
        std::memcpy(sample.wire + off, &cp, sizeof(cp));
        off += sizeof(cp);
        std::memcpy(sample.wire + off, chunk_data, chunk_len);
        off += chunk_len;

        // Encrypt audio payload
        auto enc_len = encrypt_payload(sample.wire, off);
        if (enc_len > 0) off = enc_len;
        sample.wire_len = static_cast<uint16_t>(off);
        break;
    }
    }

    // Update oldest_seq_ if we've wrapped around
    if (next_seq_ - oldest_seq_ > kBufCapacity) {
        oldest_seq_ = next_seq_ - static_cast<uint32_t>(kBufCapacity);
    }

    // Append MAC and multicast the data packet
    sample.wire_len = static_cast<uint16_t>(append_mac(sample.wire, sample.wire_len));
    auto dest = thetis::net::endpoint::multicast(cfg_.mcast_group, cfg_.mcast_port);
    loop_->async_send_to(*tx_sock_, sample.wire, sample.wire_len, dest,
                         [](thetis::net::completion&) {});
    loop_->flush();
}

// ── handle_feedback ─────────────────────────────────────────────────────────

void sensor_node::handle_feedback(const uint8_t* data, std::size_t len,
                                   const thetis::net::endpoint& from) {
    auto msg_len = verify_mac(data, len);
    if (msg_len == 0) return;  // MAC failed
    len = msg_len;

    msg_header hdr{};
    if (!deserialize_header(data, len, hdr)) return;

    switch (static_cast<msg_type>(hdr.type)) {
    case msg_type::nack: {
        nack_payload np{};
        if (!deserialize_nack(data + kHeaderSize, hdr.payload_len, np)) return;
        cc_.on_nack();
        std::fprintf(stderr, "sensor %u: NACK [%u..%u], rate=%.0f\n",
                     cfg_.node_id, np.first_missing, np.last_missing, cc_.send_rate());
        retransmit(np.first_missing, np.last_missing);
        break;
    }
    case msg_type::ack: {
        ack_payload ap{};
        if (!deserialize_ack(data + kHeaderSize, hdr.payload_len, ap)) return;
        cc_.on_ack();
        break;
    }
    case msg_type::zone_define: {
        zone_define_payload zp{};
        uint16_t vx[kMaxZoneVertices], vy[kMaxZoneVertices];
        if (!deserialize_zone_define(data + kHeaderSize, hdr.payload_len, zp, vx, vy))
            return;
        zones_.define(zp, vx, vy);
        break;
    }
    case msg_type::zone_clear: {
        zone_clear_payload zc{};
        if (!deserialize_zone_clear(data + kHeaderSize, hdr.payload_len, zc))
            return;
        zones_.clear(zc.zone_id);
        break;
    }
    case msg_type::record_cmd: {
        record_cmd_payload rc{};
        if (!deserialize_record_cmd(data + kHeaderSize, hdr.payload_len, rc))
            return;
        std::fprintf(stderr, "sensor %u: RECORD CMD zone=%u [%u..%u]\n",
                     cfg_.node_id, rc.zone_id, rc.pre_seq, rc.post_seq);
        retransmit(rc.pre_seq, rc.post_seq);
        break;
    }
    case msg_type::snapshot_request: {
        snapshot_request_payload sp{};
        if (!deserialize_snapshot_request(data + kHeaderSize, hdr.payload_len, sp))
            return;
        std::fprintf(stderr, "sensor %u: SNAPSHOT REQUEST id=%u quality=%u\n",
                     cfg_.node_id, sp.request_id, sp.max_quality);
        handle_snapshot_request(sp.request_id, sp.max_quality, from);
        break;
    }
    default:
        break;
    }
}

// ── retransmit ──────────────────────────────────────────────────────────────

void sensor_node::retransmit(uint32_t first, uint32_t last) {
    // Clamp to what we still have in the buffer
    if (first < oldest_seq_) first = oldest_seq_;
    if (last >= next_seq_) last = next_seq_ - 1;

    auto dest = thetis::net::endpoint::multicast(cfg_.mcast_group, cfg_.mcast_port);
    uint32_t count = 0;

    for (uint32_t s = first; s <= last && count < 64; ++s) {
        const sensor_sample& sample = buffer_[s & kBufMask];
        if (sample.sequence != s) continue;  // overwritten, too old
        if (sample.wire_len == 0)  continue;

        loop_->async_send_to(*tx_sock_, sample.wire, sample.wire_len, dest,
                             [](thetis::net::completion&) {});
        ++count;
    }

    if (count > 0) {
        loop_->flush();
        std::fprintf(stderr, "sensor %u: retransmitted %u packets [%u..%u]\n",
                     cfg_.node_id, count, first, last);
    }
}

// ── evaluate_zones_and_report ────────────────────────────────────────────────

void sensor_node::evaluate_zones_and_report(uint32_t seq, uint32_t ts) {
    if (!zones_.has_zones()) return;

    detection_entry dets[kMaxDetections];
    uint8_t n_dets = 0;

#ifdef THETIS_HAS_NCNN
    // Try NCNN detector on real camera frames
    if (cfg_.use_ml && cfg_.use_real_camera) {
        // Lazy-init: load model on first frame
        if (!ml_init_attempted_) {
            ml_init_attempted_ = true;
            if (cfg_.asset_manager) {
                ml_detector_.load(
                    static_cast<AAssetManager*>(cfg_.asset_manager));
            }
        }
        if (ml_detector_.loaded()) {
            const auto& frame = frame_src_.current_frame();
            if (!frame.empty()) {
                n_dets = ml_detector_.detect(
                    frame.data(), frame.size(), dets, kMaxDetections);
            }
        }
    }
#endif

    // Fallback to fake detector
    if (n_dets == 0) {
        n_dets = detector_.detect(dets, kMaxDetections);
    }
    if (n_dets == 0) return;

    // Collect plate text entries for geo_report
    plate_text_entry plates[kMaxDetections];
    uint8_t n_plates = 0;

#ifdef THETIS_HAS_NCNN
    // Run pose estimation on person detections
    if (cfg_.use_ml && cfg_.use_real_camera) {
        if (!pose_init_attempted_) {
            pose_init_attempted_ = true;
            if (cfg_.asset_manager)
                pose_.load(static_cast<AAssetManager*>(cfg_.asset_manager));
        }
        if (pose_.loaded()) {
            const auto& frame = frame_src_.current_frame();
            if (!frame.empty()) {
                auto pr = pose_.estimate(frame.data(), frame.size());
                if (pr.num_valid >= 5) {
                    std::fprintf(stderr, "sensor %u: POSE %d keypoints (%.0f%%)\n",
                                 cfg_.node_id, pr.num_valid,
                                 pr.overall_confidence * 100);
                }
            }
        }
    }

    // Run plate OCR on vehicle detections
    if (cfg_.use_ml && cfg_.use_real_camera) {
        if (!ocr_init_attempted_) {
            ocr_init_attempted_ = true;
            if (cfg_.asset_manager)
                plate_ocr_.load(static_cast<AAssetManager*>(cfg_.asset_manager));
        }
        if (!dbnet_init_attempted_) {
            dbnet_init_attempted_ = true;
            if (cfg_.asset_manager)
                dbnet_.load(static_cast<AAssetManager*>(cfg_.asset_manager));
        }
        if (plate_ocr_.loaded()) {
            const auto& frame = frame_src_.current_frame();
            if (!frame.empty()) {
                for (uint8_t i = 0; i < n_dets; i++) {
                    if (dets[i].class_id != static_cast<uint8_t>(detect_class::vehicle))
                        continue;

                    // Try DBNet-guided OCR first, fall back to heuristic crop
                    std::vector<plate_result> plate_results;
                    if (dbnet_.loaded()) {
                        plate_results = plate_ocr_.detect_and_read_dbnet(
                            frame.data(), frame.size(), dbnet_,
                            dets[i].cx, dets[i].cy, dets[i].w, dets[i].h);
                    }

                    if (plate_results.empty()) {
                        // Fallback: heuristic crop (lower 40% of vehicle bbox)
                        auto pr = plate_ocr_.detect_and_read(
                            frame.data(), frame.size(),
                            dets[i].cx, dets[i].cy, dets[i].w, dets[i].h);
                        if (!pr.text.empty() && pr.confidence > 0.3f)
                            plate_results.push_back(pr);
                    }

                    for (const auto& pr : plate_results) {
                        bool valid = plate_ocr::validate_korean_plate(pr.text);
                        std::fprintf(stderr, "sensor %u: PLATE \"%s\" (%.0f%% %s) at (%u,%u)\n",
                                     cfg_.node_id, pr.text.c_str(),
                                     pr.confidence * 100,
                                     valid ? "VALID" : "raw",
                                     pr.cx, pr.cy);

                        if (n_plates < kMaxDetections) {
                            auto& pe = plates[n_plates];
                            pe.det_index = i;
                            pe.confidence = static_cast<uint8_t>(pr.confidence * 100);
                            pe.pad = 0;
                            std::size_t tlen = std::min(pr.text.size(), kMaxPlateText);
                            pe.text_len = static_cast<uint8_t>(tlen);
                            std::memset(pe.text, 0, kMaxPlateText);
                            std::memcpy(pe.text, pr.text.data(), tlen);
                            n_plates++;
                        }
                    }
                }
            }
        }
    }
#endif

    // Send geo_report with detections + plate text
    {
        uint8_t buf[kMaxDatagram];
        std::size_t len;
        if (n_plates > 0) {
            len = serialize_geo_report_with_plates(
                buf, cfg_.node_id, next_seq_++, ts,
                80, 60, dets, n_dets, plates, n_plates);
        } else {
            len = serialize_geo_report(buf, cfg_.node_id, next_seq_++, ts,
                                        80, 60, dets, n_dets);
        }
        len = append_mac(buf, len);
        auto dest = thetis::net::endpoint::multicast(cfg_.mcast_group, cfg_.mcast_port);
        loop_->async_send_to(*tx_sock_, buf, len, dest,
                             [](thetis::net::completion&) {});
    }

    // Evaluate each detection against zones
    for (uint8_t i = 0; i < n_dets; ++i) {
        zone_hit hits[kMaxZones];
        int n_hits = zones_.evaluate(dets[i], hits, static_cast<int>(kMaxZones));

        for (int h = 0; h < n_hits; ++h) {
            std::fprintf(stderr, "sensor %u: ZONE INTRUSION zone=%u class=%u conf=%u%% at (%u,%u)\n",
                         cfg_.node_id, hits[h].zone_id, hits[h].detect_class,
                         hits[h].confidence, dets[i].cx, dets[i].cy);

            // Send zone intrusion trigger
            uint8_t trig_buf[kMaxDatagram];
            auto trig_len = serialize_trigger(
                trig_buf, cfg_.node_id, next_seq_++, ts,
                trigger_type::zone_intrusion, hits[h].confidence,
                seq, seq);
            trig_len = append_mac(trig_buf, trig_len);
            auto dest = thetis::net::endpoint::multicast(cfg_.mcast_group, cfg_.mcast_port);
            loop_->async_send_to(*tx_sock_, trig_buf, trig_len, dest,
                                 [](thetis::net::completion&) {});
        }
    }
}

// ── handle_snapshot_request ──────────────────────────────────────────────────

void sensor_node::handle_snapshot_request(uint32_t request_id, uint8_t /*max_quality*/,
                                           const thetis::net::endpoint& from) {
    const auto& frame = frame_src_.current_frame();
    if (frame.empty()) {
        std::fprintf(stderr, "sensor %u: snapshot failed (no frame available)\n",
                     cfg_.node_id);
        return;
    }

    uint32_t ts = elapsed_ms();

    // Send snapshot_response header
    {
        uint8_t buf[kMaxDatagram];
        auto len = serialize_snapshot_response(buf, cfg_.node_id, next_seq_++, ts,
                                                request_id, 640, 480,
                                                static_cast<uint32_t>(frame.size()));
        len = append_mac(buf, len);
        loop_->async_send_to(*tx_sock_, buf, len, from,
                             [](thetis::net::completion&) {});
    }

    // Send JPEG data as chunked camera_payload datagrams
    uint16_t frame_id = static_cast<uint16_t>(request_id & 0xFFFF);
    uint16_t total_chunks = static_cast<uint16_t>(
        (frame.size() + kEffectiveChunkData - 1) / kEffectiveChunkData);
    if (total_chunks == 0) total_chunks = 1;

    for (uint16_t ci = 0; ci < total_chunks; ++ci) {
        std::size_t offset = static_cast<std::size_t>(ci) * kEffectiveChunkData;
        std::size_t remaining = frame.size() > offset ? frame.size() - offset : 0;
        auto chunk_len = static_cast<uint16_t>(
            std::min(remaining, kEffectiveChunkData));

        uint8_t buf[kMaxDatagram];
        auto off = serialize_header(buf, msg_type::snapshot_response, cfg_.node_id,
                                    static_cast<uint16_t>(sizeof(camera_payload) + chunk_len),
                                    next_seq_++, ts);
        camera_payload cp{};
        cp.frame_id     = htons(frame_id);
        cp.chunk_index  = htons(ci);
        cp.total_chunks = htons(total_chunks);
        cp.chunk_len    = htons(chunk_len);
        std::memcpy(buf + off, &cp, sizeof(cp));
        off += sizeof(cp);
        std::memcpy(buf + off, frame.data() + offset, chunk_len);
        off += chunk_len;

        auto enc_len = encrypt_payload(buf, off);
        if (enc_len > 0) off = enc_len;

        off = append_mac(buf, off);
        loop_->async_send_to(*tx_sock_, buf, off, from,
                             [](thetis::net::completion&) {});
    }

    loop_->flush();
    std::fprintf(stderr, "sensor %u: snapshot sent (id=%u, %zu bytes, %u chunks)\n",
                 cfg_.node_id, request_id, frame.size(), total_chunks);
}

// ── arm_recv ────────────────────────────────────────────────────────────────

void sensor_node::arm_recv() {
    auto* self = this;
    loop_->async_recv_from(*rx_sock_, rx_buf_, sizeof(rx_buf_),
        [](thetis::net::completion& c) {
            auto* node = static_cast<sensor_node*>(c.user_data);
            if (c.error == 0 && c.bytes_transferred > 0) {
                node->handle_feedback(node->rx_buf_,
                                      static_cast<std::size_t>(c.bytes_transferred),
                                      c.remote);
            }
            // Re-arm for next feedback message
            node->arm_recv();
        }, self);
}

} // namespace demo
