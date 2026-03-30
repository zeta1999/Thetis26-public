#pragma once

/// @file udp_socket.hpp
/// @brief UdpSocket: bind, multicast, set_option.
///
/// Thin RAII wrapper around a UDP file descriptor. Non-copyable, movable.
/// Configure before registering with an event_loop.

#include "endpoint.hpp"
#include "detail/socket_ops.hpp"

namespace thetis::net {

class udp_socket {
public:
    udp_socket() : fd_(detail::create_udp_socket()) {}

    ~udp_socket() { detail::close_socket(fd_); }

    // Non-copyable
    udp_socket(const udp_socket&) = delete;
    udp_socket& operator=(const udp_socket&) = delete;

    // Movable
    udp_socket(udp_socket&& o) noexcept : fd_(o.fd_) { o.fd_ = -1; }
    udp_socket& operator=(udp_socket&& o) noexcept {
        if (this != &o) {
            detail::close_socket(fd_);
            fd_ = o.fd_;
            o.fd_ = -1;
        }
        return *this;
    }

    bool valid() const { return fd_ >= 0; }

    bool bind(const endpoint& local) {
        auto sa = local.to_sockaddr();
        return detail::bind_socket(fd_, sa);
    }

    bool join_multicast(const endpoint& group, uint32_t iface_ip = 0) {
        return detail::join_multicast(fd_, group.ip, iface_ip);
    }

    bool leave_multicast(const endpoint& group, uint32_t iface_ip = 0) {
        return detail::leave_multicast(fd_, group.ip, iface_ip);
    }

    bool set_nonblocking()          { return detail::set_nonblocking(fd_); }
    bool set_reuse_addr()           { return detail::set_reuse_addr(fd_); }
    bool set_reuse_port()           { return detail::set_reuse_port(fd_); }
    bool set_multicast_ttl(int ttl) { return detail::set_multicast_ttl(fd_, ttl); }
    bool set_multicast_loop(bool e) { return detail::set_multicast_loop(fd_, e); }
    bool set_recv_buffer_size(int b){ return detail::set_recv_buffer_size(fd_, b); }
    bool set_send_buffer_size(int b){ return detail::set_send_buffer_size(fd_, b); }

    int fd() const { return fd_; }

private:
    int fd_{-1};
};

} // namespace thetis::net
