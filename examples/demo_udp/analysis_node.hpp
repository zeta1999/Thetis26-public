#pragma once

/// @file analysis_node.hpp
/// @brief Analysis node: server-side ML inference and zone management.
///
/// ## Architecture
///
/// The analysis node runs on a server (laptop/desktop/cloud) and provides:
///
/// 1. **Snapshot collection**: Request photos from sensor nodes on demand
/// 2. **Heavy ML inference**: Run ONNX Runtime models too large for mobile
/// 3. **Zone management**: Generate zone definitions from AI-assisted analysis
/// 4. **Report generation**: Produce structured reports for AI agent processing
///
/// ## AI Agent Integration
///
/// The analysis node generates structured reports that can be fed to an AI
/// agent (e.g., Claude) to produce zone definitions. The workflow:
///
///   1. Operator sends snapshot_request to sensor via analysis node
///   2. Sensor responds with JPEG photo
///   3. Analysis node saves photo to disk
///   4. Operator (or script) sends photo + prompt to AI agent:
///      "Given this photo of a field/entrance/parking lot, generate zone
///       polygons that trigger on <person|vehicle> for <security|monitoring>.
///       Zone format: {zone_id, trigger_class, vertices: [{x,y},...],
///                     pre_seconds, post_seconds}"
///   5. AI agent returns zone definitions
///   6. Operator applies zones via analysis_node::define_zone()
///
/// ## Wire Protocol
///
/// Receives: geo_report (12), snapshot_response (15)
/// Sends:    zone_define (10), zone_clear (11), record_cmd (13),
///           snapshot_request (14)

#include "identity.hpp"
#include "protocol.hpp"
#include "zone.hpp"

#include "thetis/net/event_loop.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace demo {

/// Configuration for the analysis node.
struct analysis_config {
    const char* mcast_group{"224.1.1.1"};
    uint16_t    mcast_port{6000};
    uint8_t     max_sensors{8};
};

/// Snapshot data received from a sensor.
struct snapshot_data {
    uint32_t request_id{0};
    uint8_t  sensor_id{0};
    uint16_t width{0}, height{0};
    uint32_t total_bytes{0};
    std::vector<uint8_t> jpeg;
    bool complete{false};
};

/// Detection report from a sensor (parsed geo_report).
struct detection_report {
    uint8_t sensor_id;
    uint32_t timestamp_ms;
    uint8_t num_detections;
    detection_entry detections[kMaxDetections];
    uint8_t num_plates;
    plate_text_entry plates[kMaxDetections];
};

/// AI agent zone suggestion (from external AI analysis).
struct zone_suggestion {
    uint8_t  zone_id;
    uint8_t  trigger_class;     // detect_class
    std::vector<std::pair<uint16_t, uint16_t>> vertices;
    float    pre_seconds{5.0f};
    float    post_seconds{3.0f};
    std::string description;    // human-readable zone purpose
};

class analysis_node {
public:
    explicit analysis_node(const analysis_config& cfg)
        : cfg_(cfg) {}

    /// Run the analysis node (blocks until stopped).
    int run();

    /// Stop the event loop.
    void stop() {
        stopped_.store(true, std::memory_order_release);
        if (loop_) loop_->stop();
    }

    /// Request a snapshot from a sensor node.
    void request_snapshot(uint8_t node_id, uint8_t quality = 85);

    /// Define a zone on a sensor node.
    void define_zone(uint8_t node_id, const zone_suggestion& zone);

    /// Clear zones on a sensor node (zone_id=0xFF for all).
    void clear_zones(uint8_t node_id, uint8_t zone_id = 0xFF);

    /// Apply zone suggestions from AI agent to a sensor node.
    void apply_zone_suggestions(uint8_t node_id,
                                 const std::vector<zone_suggestion>& zones);

    /// Generate a report string for AI agent consumption.
    /// Includes recent detections, plate readings, and zone status.
    std::string generate_ai_report(uint8_t node_id) const;

    /// Set callback for when a snapshot is received.
    void on_snapshot(std::function<void(const snapshot_data&)> cb) {
        snapshot_cb_ = std::move(cb);
    }

    /// Set callback for each detection report received.
    void on_detection(std::function<void(const detection_report&)> cb) {
        detection_cb_ = std::move(cb);
    }

private:
    using clk = std::chrono::steady_clock;

    void handle_packet(const uint8_t* data, std::size_t len,
                       const thetis::net::endpoint& from);
    void handle_geo_report(const msg_header& hdr, const uint8_t* payload);
    void handle_snapshot_response(const msg_header& hdr, const uint8_t* payload);
    void arm_recv();

    uint32_t elapsed_ms() const {
        return static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                clk::now() - boot_time_).count());
    }

    analysis_config cfg_;
    node_identity identity_{254};  // analysis node ID

    // Per-sensor tracking
    static constexpr std::size_t kMaxSensors = 8;
    struct sensor_info {
        bool active{false};
        thetis::net::endpoint feedback_ep{};
        uint32_t last_recv_ms{0};
        std::vector<detection_report> recent_reports;
    };
    std::array<sensor_info, kMaxSensors> sensors_{};

    // Pending snapshots
    std::array<snapshot_data, 4> pending_snapshots_{};

    // Networking
    thetis::net::event_loop* loop_{nullptr};
    thetis::net::udp_socket* rx_sock_{nullptr};
    thetis::net::udp_socket* tx_sock_{nullptr};

    // State
    std::atomic<bool> stopped_{false};
    clk::time_point boot_time_;
    uint32_t out_seq_{1};

    // Callbacks
    std::function<void(const snapshot_data&)> snapshot_cb_;
    std::function<void(const detection_report&)> detection_cb_;

    // Receive buffer
    uint8_t rx_buf_[kMaxDatagram]{};
};

} // namespace demo
