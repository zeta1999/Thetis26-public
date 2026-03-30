#pragma once

/// @file fake_data.hpp
/// @brief Deterministic fake sensor data generators for the demo.

#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>

namespace demo {

/// Temperature generator: sinusoidal 15-35 C with Gaussian noise.
class temp_generator {
public:
    explicit temp_generator(uint32_t seed = 42)
        : rng_(seed), noise_(0.0f, 0.5f) {}

    float next(uint32_t ts_ms) {
        // Sinusoidal base with 60-second period
        float phase = static_cast<float>(ts_ms) / 60000.0f * 2.0f *
                      3.14159265f;
        float base = 25.0f + 10.0f * std::sin(phase);
        return base + noise_(rng_);
    }

private:
    std::mt19937 rng_;
    std::normal_distribution<float> noise_;
};

/// Humidity generator: correlated with temperature, 40-90%.
class humidity_generator {
public:
    explicit humidity_generator(uint32_t seed = 137)
        : rng_(seed), noise_(0.0f, 2.0f) {}

    float next(uint32_t ts_ms) {
        float phase = static_cast<float>(ts_ms) / 60000.0f * 2.0f *
                      3.14159265f;
        // Inversely correlated with temperature
        float base = 65.0f - 25.0f * std::sin(phase);
        float val = base + noise_(rng_);
        return std::clamp(val, 0.0f, 100.0f);
    }

private:
    std::mt19937 rng_;
    std::normal_distribution<float> noise_;
};

/// Camera frame generator: produces chunks of random bytes.
class camera_generator {
public:
    explicit camera_generator(uint32_t seed = 7919)
        : rng_(seed) {}

    /// Fill buf with fake pixel data. Returns bytes written.
    std::size_t generate_chunk(uint8_t* buf, std::size_t max_len) {
        auto len = std::min(max_len, std::size_t{1024});
        for (std::size_t i = 0; i < len; i += 4) {
            auto r = rng_();
            auto n = std::min(len - i, std::size_t{4});
            std::memcpy(buf + i, &r, n);
        }
        return len;
    }

    uint16_t next_frame_id() { return frame_id_++; }

private:
    std::mt19937 rng_;
    uint16_t frame_id_{0};
};

} // namespace demo
