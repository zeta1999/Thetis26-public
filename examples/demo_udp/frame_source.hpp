#pragma once

/// @file frame_source.hpp
/// @brief Thread-safe frame source for real camera data.
///
/// Camera2 (Kotlin) pushes JPEG frames via JNI. The sensor_node thread
/// pulls chunks one at a time at its congestion-controlled rate.
/// A mutex-protected single-frame buffer provides latest-frame semantics.

#include "protocol.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace demo {

/// Effective chunk data after accounting for header (16), camera_payload (8),
/// AEAD overhead (40), and packet MAC (16) within kMaxDatagram (1400).
inline constexpr std::size_t kEffectiveChunkData = kMaxDatagram - 16 - 8 - 40 - 16;
// = 1320 bytes per chunk

/// Thread-safe JPEG frame source with multi-chunk framing.
///
/// Producer (Camera2/JNI thread): calls push_frame() with JPEG bytes.
/// Consumer (sensor_node thread): calls next_chunk() to get successive chunks.
/// When all chunks of the current frame are sent, the next pending frame
/// (if any) is loaded. If Camera2 is faster than the send rate, intermediate
/// frames are silently replaced (latest-frame semantics).
class frame_source {
public:
    /// Push a new JPEG frame (called from JNI/Camera2 thread).
    /// Replaces any previously pending frame.
    void push_frame(const uint8_t* jpeg, std::size_t len) {
        std::lock_guard<std::mutex> lock(mtx_);
        pending_.assign(jpeg, jpeg + len);
        pending_id_++;
        has_pending_ = true;
    }

    /// Get the next chunk of the current frame.
    /// Returns false if no frame data is available.
    bool next_chunk(uint8_t* out, std::size_t max_len,
                    uint16_t& frame_id, uint16_t& chunk_index,
                    uint16_t& total_chunks, uint16_t& chunk_len) {
        // If current frame is fully chunked, try to load next
        if (cur_chunk_ >= cur_total_) {
            std::lock_guard<std::mutex> lock(mtx_);
            if (!has_pending_) return false;
            current_ = std::move(pending_);
            cur_id_ = pending_id_;
            has_pending_ = false;
            cur_chunk_ = 0;
            cur_total_ = static_cast<uint16_t>(
                (current_.size() + kEffectiveChunkData - 1) / kEffectiveChunkData);
            if (cur_total_ == 0) cur_total_ = 1;
        }

        // Produce next chunk
        std::size_t offset = static_cast<std::size_t>(cur_chunk_) * kEffectiveChunkData;
        std::size_t remaining = current_.size() > offset ? current_.size() - offset : 0;
        std::size_t this_chunk = std::min({remaining, kEffectiveChunkData, max_len});

        if (this_chunk > 0)
            std::memcpy(out, current_.data() + offset, this_chunk);

        frame_id     = cur_id_;
        chunk_index  = cur_chunk_;
        total_chunks = cur_total_;
        chunk_len    = static_cast<uint16_t>(this_chunk);

        cur_chunk_++;
        return true;
    }

    /// Check if there is frame data available (pending or mid-chunk).
    bool has_data() const {
        if (cur_chunk_ < cur_total_) return true;
        std::lock_guard<std::mutex> lock(mtx_);
        return has_pending_;
    }

    /// Get the current frame being chunked (consumer thread only).
    /// Valid between next_chunk() calls while chunking is in progress.
    const std::vector<uint8_t>& current_frame() const { return current_; }
    std::size_t current_frame_size() const { return current_.size(); }

private:
    mutable std::mutex mtx_;

    // Pending frame (written by producer, read by consumer under lock)
    std::vector<uint8_t> pending_;
    uint16_t pending_id_{0};
    bool has_pending_{false};

    // Current frame being chunked (consumer-only after swap)
    std::vector<uint8_t> current_;
    uint16_t cur_id_{0};
    uint16_t cur_chunk_{0};
    uint16_t cur_total_{0};
};

} // namespace demo
