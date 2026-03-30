#pragma once

/// @file timer.hpp
/// @brief Timer fd wrapper for event loop integration.
///
/// On Linux: uses timerfd_create() (kernel 2.6.25+).
/// On macOS/FreeBSD: uses EVFILT_TIMER via kqueue (no timerfd).
/// The timer fd is registered with the event loop like any other fd.

#include "detail/socket_ops.hpp"

#include <atomic>
#include <cstdint>

#if defined(__linux__)
#include <sys/timerfd.h>
#endif

namespace thetis::net {

class timer {
    // Unique timer ID generator for kqueue EVFILT_TIMER (non-Linux).
    // Starts at 100000 to avoid collision with real file descriptors.
    static int next_timer_id() {
        static std::atomic<int> id{100000};
        return id.fetch_add(1, std::memory_order_relaxed);
    }

public:
    timer() {
#if defined(__linux__)
        fd_ = ::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
#else
        // macOS/FreeBSD: use a unique ID as kqueue EVFILT_TIMER ident.
        fd_ = next_timer_id();
#endif
    }

    ~timer() {
#if defined(__linux__)
        detail::close_socket(fd_);
#endif
    }

    timer(const timer&) = delete;
    timer& operator=(const timer&) = delete;

    timer(timer&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
    timer& operator=(timer&& o) noexcept {
        if (this != &o) {
#if defined(__linux__)
            detail::close_socket(fd_);
#endif
            fd_ = o.fd_;
            o.fd_ = -1;
        }
        return *this;
    }

    bool valid() const {
#if defined(__linux__)
        return fd_ >= 0;
#else
        return true;  // kqueue timer doesn't need fd
#endif
    }

    int fd() const { return fd_; }

    /// Arm the timer: fires after initial_ms, then every interval_ms
    /// (0 = one-shot). Returns true on success.
    bool arm(uint64_t initial_ms, uint64_t interval_ms = 0) {
#if defined(__linux__)
        if (fd_ < 0) return false;
        struct itimerspec its{};
        its.it_value.tv_sec = static_cast<time_t>(initial_ms / 1000);
        its.it_value.tv_nsec = static_cast<long>((initial_ms % 1000) * 1000000);
        its.it_interval.tv_sec = static_cast<time_t>(interval_ms / 1000);
        its.it_interval.tv_nsec = static_cast<long>((interval_ms % 1000) * 1000000);
        return ::timerfd_settime(fd_, 0, &its, nullptr) == 0;
#else
        initial_ms_ = initial_ms;
        interval_ms_ = interval_ms;
        return true;
#endif
    }

    /// Disarm the timer.
    bool disarm() {
#if defined(__linux__)
        if (fd_ < 0) return false;
        struct itimerspec its{};
        return ::timerfd_settime(fd_, 0, &its, nullptr) == 0;
#else
        return true;
#endif
    }

#if !defined(__linux__)
    uint64_t initial_ms() const { return initial_ms_; }
    uint64_t interval_ms() const { return interval_ms_; }
#endif

private:
    int fd_{-1};
#if !defined(__linux__)
    uint64_t initial_ms_{0};
    uint64_t interval_ms_{0};
#endif
};

} // namespace thetis::net
