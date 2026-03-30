#pragma once

/// @file tcp_socket.hpp
/// @brief RAII TCP socket wrapper — connect, read, write.
///
/// Mirrors udp_socket.hpp but for stream-oriented connections.
/// Non-copyable, movable. Configure before registering with an event_loop.

#include "endpoint.hpp"
#include "detail/socket_ops.hpp"

namespace thetis::net {

class tcp_socket {
public:
    tcp_socket() : fd_(detail::create_tcp_socket()) {}

    ~tcp_socket() { detail::close_socket(fd_); }

    // Non-copyable
    tcp_socket(const tcp_socket&) = delete;
    tcp_socket& operator=(const tcp_socket&) = delete;

    // Movable
    tcp_socket(tcp_socket&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
    tcp_socket& operator=(tcp_socket&& o) noexcept {
        if (this != &o) {
            detail::close_socket(fd_);
            fd_ = o.fd_;
            o.fd_ = -1;
        }
        return *this;
    }

    bool valid() const { return fd_ >= 0; }
    int fd() const { return fd_; }

    bool bind(const endpoint& local) {
        auto sa = local.to_sockaddr();
        return detail::bind_socket(fd_, sa);
    }

    bool set_nonblocking()       { return detail::set_nonblocking(fd_); }
    bool set_reuse_addr()        { return detail::set_reuse_addr(fd_); }
    bool set_nodelay()           { return detail::set_nodelay(fd_); }
    bool set_keepalive()         { return detail::set_keepalive(fd_); }
    bool set_recv_buffer_size(int b) { return detail::set_recv_buffer_size(fd_, b); }
    bool set_send_buffer_size(int b) { return detail::set_send_buffer_size(fd_, b); }

    /// Initiate non-blocking connect. Returns 0 on immediate success,
    /// -EINPROGRESS if connect is in progress, or negative errno on error.
    int connect(const endpoint& remote) {
        auto sa = remote.to_sockaddr();
        return detail::tcp_connect(fd_, sa);
    }

private:
    int fd_{-1};
};

} // namespace thetis::net
