#pragma once

/// @file video_buffer.hpp
/// @brief Circular JPEG frame buffer for pre/post-trigger recording.
///
/// ## Design
///
/// Stores the last N seconds of camera frames in a fixed-size circular buffer.
/// When a trigger fires, the analysis node sends a record_cmd specifying
/// pre_seq and post_seq. The sensor node looks up frames in this buffer
/// and retransmits them.
///
/// ## Sizing
///
/// At 15 FPS and 60 seconds, we need 900 frames.
/// Average JPEG frame ~30 KB → ~27 MB total.
/// Actual memory: 900 × (header + JPEG data).
///
/// ## Thread Safety
///
/// Single producer (camera capture thread via push), single consumer
/// (sensor_node thread via get/iterate). push() and get() use a mutex
/// for simplicity since the camera runs at only 15 FPS.

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <vector>

namespace demo {

class video_buffer {
public:
    struct frame_entry {
        uint32_t sequence{0};          // sensor_node sequence at capture time
        uint32_t timestamp_ms{0};      // ms since boot
        std::vector<uint8_t> jpeg;     // JPEG data
    };

    /// Create buffer with capacity for N frames.
    explicit video_buffer(std::size_t capacity = 900)
        : frames_(capacity), capacity_(capacity) {}

    /// Push a new frame. Overwrites oldest if full.
    void push(uint32_t seq, uint32_t ts_ms,
              const uint8_t* jpeg, std::size_t jpeg_len) {
        std::lock_guard<std::mutex> lock(mtx_);
        auto& f = frames_[write_pos_ % capacity_];
        f.sequence = seq;
        f.timestamp_ms = ts_ms;
        f.jpeg.assign(jpeg, jpeg + jpeg_len);
        write_pos_++;
        if (count_ < capacity_) count_++;
    }

    /// Get a frame by sequence number. Returns nullptr if not found.
    const frame_entry* get(uint32_t seq) const {
        std::lock_guard<std::mutex> lock(mtx_);
        if (count_ == 0) return nullptr;

        // Search backwards from newest
        std::size_t start = (write_pos_ - 1) % capacity_;
        for (std::size_t i = 0; i < count_; i++) {
            std::size_t idx = (start + capacity_ - i) % capacity_;
            if (frames_[idx].sequence == seq) return &frames_[idx];
        }
        return nullptr;
    }

    /// Get frames in a sequence range [first, last].
    /// Calls cb(frame_entry&) for each found frame.
    template<typename Callback>
    void get_range(uint32_t first, uint32_t last, Callback cb) const {
        std::lock_guard<std::mutex> lock(mtx_);
        if (count_ == 0) return;

        std::size_t start = (write_pos_ - count_) % capacity_;
        for (std::size_t i = 0; i < count_; i++) {
            std::size_t idx = (start + i) % capacity_;
            uint32_t s = frames_[idx].sequence;
            if (s >= first && s <= last) cb(frames_[idx]);
        }
    }

    /// Current number of buffered frames.
    std::size_t size() const {
        std::lock_guard<std::mutex> lock(mtx_);
        return count_;
    }

    /// Get the oldest sequence in the buffer, or 0 if empty.
    uint32_t oldest_seq() const {
        std::lock_guard<std::mutex> lock(mtx_);
        if (count_ == 0) return 0;
        return frames_[(write_pos_ - count_) % capacity_].sequence;
    }

    /// Get the newest sequence in the buffer, or 0 if empty.
    uint32_t newest_seq() const {
        std::lock_guard<std::mutex> lock(mtx_);
        if (count_ == 0) return 0;
        return frames_[(write_pos_ - 1) % capacity_].sequence;
    }

private:
    mutable std::mutex mtx_;
    std::vector<frame_entry> frames_;
    std::size_t capacity_;
    std::size_t write_pos_{0};
    std::size_t count_{0};
};

} // namespace demo
