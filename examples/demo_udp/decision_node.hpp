#pragma once

/// @file decision_node.hpp
/// @brief Decision node: receives multicast feeds, detects gaps, sends NACKs/ACKs.

#include "identity.hpp"
#include "protocol.hpp"
#include "zone.hpp"

#include "thetis/net/event_loop.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>

namespace demo {

/// Configuration for the decision node.
struct decision_config {
    const char* mcast_group{"224.1.1.1"};
    uint16_t    mcast_port{6000};
    uint16_t    ack_interval_ms{500};   // send ACKs every N ms
    uint16_t    nack_timeout_ms{200};   // gap older than this triggers NACK
    uint8_t     max_sensors{8};         // max tracked sensor nodes
};

/// Per-sensor state tracked by the decision node.
struct sensor_state {
    bool     active{false};
    uint32_t expected_seq{1};        // next expected sequence number
    uint32_t highest_acked{0};       // last ACK'd sequence
    uint32_t last_recv_ms{0};        // timestamp of last received packet
    uint32_t data_count{0};          // total data packets received
    uint32_t trigger_count{0};       // total trigger packets received
    uint32_t nack_count{0};          // total NACKs sent
    uint32_t gap_first{0};           // first missing in current gap (0 = none)
    uint32_t gap_last{0};            // last missing in current gap
    thetis::net::endpoint feedback_ep{};  // unicast address for NACKs/ACKs
};

class decision_node {
public:
    explicit decision_node(const decision_config& cfg)
        : cfg_(cfg) {}

    /// Run the decision node (blocks until stopped).
    int run();

    /// Stop the event loop (safe from signal handler or another thread).
    void stop() {
        stopped_.store(true, std::memory_order_release);
        if (loop_) loop_->stop();
    }

    /// Get stats for a sensor node.
    const sensor_state& get_sensor(uint8_t id) const { return sensors_[id]; }

    /// Request a snapshot photo from a sensor node.
    void request_snapshot(uint8_t node_id, uint8_t quality = 85);

private:
    using clk = std::chrono::steady_clock;

    void handle_packet(const uint8_t* data, std::size_t len,
                       const thetis::net::endpoint& from);
    void handle_data(const msg_header& hdr, const uint8_t* payload,
                     const thetis::net::endpoint& from);
    void handle_trigger(const msg_header& hdr, const uint8_t* payload);
    void handle_geo_report(const msg_header& hdr, const uint8_t* payload);
    void handle_snapshot_response(const msg_header& hdr, const uint8_t* payload);
    void check_gaps_and_ack();
    void send_nack(uint8_t node_id, uint32_t first, uint32_t last);
    void send_ack(uint8_t node_id, uint32_t ack_seq);
    void send_zone_define(uint8_t node_id);
    void arm_recv();

    uint32_t elapsed_ms() const {
        auto now = clk::now();
        return static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                now - boot_time_).count());
    }

    decision_config cfg_;
    node_identity identity_{255};  // decision node ID = 255

    // Per-sensor tracking
    static constexpr std::size_t kMaxSensors = 8;
    std::array<sensor_state, kMaxSensors> sensors_{};

    // Networking
    thetis::net::event_loop* loop_{nullptr};
    thetis::net::udp_socket* rx_sock_{nullptr};
    thetis::net::udp_socket* tx_sock_{nullptr};  // for NACKs/ACKs (unicast)

    // State
    std::atomic<bool> stopped_{false};
    clk::time_point boot_time_;
    clk::time_point last_ack_check_;

    // Receive buffer
    uint8_t rx_buf_[kMaxDatagram]{};

    // Sequence number for outgoing NACKs/ACKs
    uint32_t out_seq_{1};

    // Demo zone: a rectangular area in the center of a 640×480 frame.
    // Zone 0: person detection polygon covering center 320×240 region.
    bool zones_sent_[kMaxSensors]{};
    uint32_t geo_report_count_{0};
    uint32_t zone_intrusion_count_{0};
    uint32_t next_snapshot_id_{1};
};

} // namespace demo
