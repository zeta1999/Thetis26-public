#pragma once

/// @file sensor_node.hpp
/// @brief Sensor node: generates data, buffers locally, multicasts to decision.

#include "congestion.hpp"
#include "fake_data.hpp"
#include "fake_ml.hpp"
#include "frame_source.hpp"
#include "motion_detect.hpp"
#include "identity.hpp"
#include "dbnet_detector.hpp"
#include "ncnn_detector.hpp"
#include "plate_ocr.hpp"
#include "pose_estimator.hpp"
#include "protocol.hpp"
#include "video_buffer.hpp"
#include "zone.hpp"

#include "thetis/net/event_loop.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>

namespace demo {

/// Buffered sensor sample stored in the local ring buffer.
struct sensor_sample {
    uint32_t sequence;
    uint32_t timestamp_ms;
    uint8_t  wire[kMaxDatagram];   // pre-serialized datagram
    uint16_t wire_len;
};

/// Configuration for a sensor node.
struct sensor_config {
    uint8_t     node_id{0};
    sensor_type type{sensor_type::temperature};
    const char* mcast_group{"224.1.1.1"};
    uint16_t    mcast_port{6000};
    uint16_t    feedback_port{6001};   // unicast port for NACKs/ACKs
    double      initial_rate{100.0};   // packets/sec
    bool        use_real_camera{false}; // when true, pull from frame_source
    bool        use_real_audio{false};  // when true, pull from audio_source
    bool        use_ml{false};          // when true, use NCNN detector (Android)
    void*       asset_manager{nullptr}; // AAssetManager* for loading models
};

class sensor_node {
public:
    explicit sensor_node(const sensor_config& cfg)
        : cfg_(cfg)
        , cc_(cfg.initial_rate)
        , temp_gen_(42 + cfg.node_id)
        , hum_gen_(137 + cfg.node_id)
        , cam_gen_(7919 + cfg.node_id)
        , motion_(1337 + cfg.node_id)
        , person_(2749 + cfg.node_id)
        , detector_(4919 + cfg.node_id)
    {}

    /// Run the sensor node (blocks until stopped).
    int run();

    /// Stop the event loop (safe from signal handler or another thread).
    void stop() {
        stopped_.store(true, std::memory_order_release);
        if (loop_) loop_->stop();
    }

    /// Push a real camera frame (thread-safe, called from JNI/Camera2 thread).
    bool push_camera_frame(const uint8_t* jpeg, std::size_t len) {
        if (!cfg_.use_real_camera) return false;
        frame_src_.push_frame(jpeg, len);
        return true;
    }

    /// Push a real audio buffer (thread-safe, called from JNI/AudioRecord thread).
    bool push_audio_frame(const uint8_t* pcm, std::size_t len) {
        if (!cfg_.use_real_audio) return false;
        audio_src_.push_frame(pcm, len);
        return true;
    }

private:
    using clk = std::chrono::steady_clock;

    void generate_and_send();
    void handle_feedback(const uint8_t* data, std::size_t len,
                         const thetis::net::endpoint& from);
    void retransmit(uint32_t first, uint32_t last);
    void arm_recv();
    void evaluate_zones_and_report(uint32_t seq, uint32_t ts);
    void handle_snapshot_request(uint32_t request_id, uint8_t max_quality,
                                 const thetis::net::endpoint& from);

    uint32_t elapsed_ms() const {
        auto now = clk::now();
        return static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                now - boot_time_).count());
    }

    sensor_config cfg_;
    node_identity identity_{cfg_.node_id};
    congestion_controller cc_;

    // Data generators
    temp_generator     temp_gen_;
    humidity_generator hum_gen_;
    camera_generator   cam_gen_;
    threshold_detector threshold_;
    motion_detector    motion_;
    person_detector    person_;
    fake_detector      detector_;

    // Zone management for geometric triggers
    zone_manager       zones_;

    // Real data sources (used when cfg_.use_real_{camera,audio} is true)
    frame_source       frame_src_;
    frame_source       audio_src_;

    // Video ring buffer (60s at 15 FPS = 900 frames)
    video_buffer       video_buf_{900};

    // Motion detector (pixel-diff on grayscale frames)
    motion_detect      motion_det_;
    bool               motion_det_init_{false};

#ifdef THETIS_HAS_NCNN
    // NCNN-based object detector (loaded on first use)
    ncnn_detector      ml_detector_;
    bool               ml_init_attempted_{false};
    // Korean plate OCR (loaded on first use)
    plate_ocr          plate_ocr_;
    bool               ocr_init_attempted_{false};
    // MoveNet pose estimation (loaded on first use)
    pose_estimator     pose_;
    bool               pose_init_attempted_{false};
    // DBNet text detection (loaded on first use)
    dbnet_detector     dbnet_;
    bool               dbnet_init_attempted_{false};
#endif

    // Retransmit window: plain circular array indexed by (seq & mask).
    // Random access by sequence number is needed for NACK-based retransmission.
    static constexpr std::size_t kBufCapacity = 1024;
    static constexpr std::size_t kBufMask     = kBufCapacity - 1;
    std::array<sensor_sample, kBufCapacity> buffer_{};
    uint32_t oldest_seq_{1};   // oldest sequence still in the window

    // Networking
    thetis::net::event_loop*  loop_{nullptr};
    thetis::net::udp_socket*  tx_sock_{nullptr};
    thetis::net::udp_socket*  rx_sock_{nullptr};

    // State
    std::atomic<bool> stopped_{false};
    uint32_t next_seq_{1};
    clk::time_point boot_time_;
    clk::time_point last_send_;

    // Receive buffer for feedback
    uint8_t rx_buf_[kMaxDatagram]{};
};

} // namespace demo
