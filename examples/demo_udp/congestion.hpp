#pragma once

/// @file congestion.hpp
/// @brief AIMD congestion controller for sensor->decision UDP flow.
///
/// Additive-increase / multiplicative-decrease:
///   - On ACK:  send_rate += 1 pkt/s
///   - On NACK: send_rate *= 0.5
///   - Floor: 10 pkt/s, ceiling: 1000 pkt/s

#include <algorithm>
#include <cstdint>

namespace demo {

class congestion_controller {
public:
    explicit congestion_controller(double initial_rate = 100.0)
        : rate_(std::clamp(initial_rate, kFloor, kCeiling)) {}

    /// Call when decision node ACKs data.
    void on_ack() {
        rate_ = std::min(rate_ + kAdditive, kCeiling);
    }

    /// Call when decision node NACKs (gap detected).
    void on_nack() {
        rate_ = std::max(rate_ * kMultiplicative, kFloor);
    }

    /// Current send rate in packets per second.
    double send_rate() const { return rate_; }

    /// Inter-packet interval in milliseconds.
    double interval_ms() const { return 1000.0 / rate_; }

private:
    static constexpr double kFloor         = 10.0;
    static constexpr double kCeiling       = 1000.0;
    static constexpr double kAdditive      = 1.0;
    static constexpr double kMultiplicative = 0.5;

    double rate_;
};

} // namespace demo
