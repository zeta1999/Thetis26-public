#pragma once

/// @file socket_ops.hpp
/// @brief POSIX socket helpers — bind, setsockopt, multicast join/leave.

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

// MSG_NOSIGNAL is not available on macOS — use SO_NOSIGPIPE instead.
// For portability, define it to 0 if missing (TCP writes use it to avoid SIGPIPE).
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace thetis::net::detail {

inline int create_udp_socket() {
    return ::socket(AF_INET, SOCK_DGRAM, 0);
}

inline void close_socket(int fd) {
    if (fd >= 0) ::close(fd);
}

inline bool set_nonblocking(int fd) {
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

inline bool set_reuse_addr(int fd) {
    int on = 1;
    return ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) == 0;
}

inline bool set_reuse_port(int fd) {
#ifdef SO_REUSEPORT
    int on = 1;
    return ::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on)) == 0;
#else
    (void)fd;
    return false;  // lwIP doesn't support SO_REUSEPORT
#endif
}

inline bool bind_socket(int fd, const struct sockaddr_in& addr) {
    return ::bind(fd, reinterpret_cast<const struct sockaddr*>(&addr),
                  sizeof(addr)) == 0;
}

inline bool join_multicast(int fd, uint32_t group_ip, uint32_t iface_ip) {
    struct ip_mreq mreq{};
    mreq.imr_multiaddr.s_addr = group_ip;
    mreq.imr_interface.s_addr = iface_ip;
    return ::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                        &mreq, sizeof(mreq)) == 0;
}

inline bool leave_multicast(int fd, uint32_t group_ip, uint32_t iface_ip) {
    struct ip_mreq mreq{};
    mreq.imr_multiaddr.s_addr = group_ip;
    mreq.imr_interface.s_addr = iface_ip;
    return ::setsockopt(fd, IPPROTO_IP, IP_DROP_MEMBERSHIP,
                        &mreq, sizeof(mreq)) == 0;
}

inline bool set_multicast_ttl(int fd, int ttl) {
    return ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL,
                        &ttl, sizeof(ttl)) == 0;
}

inline bool set_multicast_loop(int fd, bool enable) {
    int val = enable ? 1 : 0;
    return ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP,
                        &val, sizeof(val)) == 0;
}

inline bool set_recv_buffer_size(int fd, int bytes) {
    return ::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes)) == 0;
}

inline bool set_send_buffer_size(int fd, int bytes) {
    return ::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes)) == 0;
}

// --- TCP socket helpers ---

inline int create_tcp_socket() {
    return ::socket(AF_INET, SOCK_STREAM, 0);
}

inline bool set_nodelay(int fd) {
    int on = 1;
    return ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on)) == 0;
}

inline bool set_keepalive(int fd) {
    int on = 1;
    return ::setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on)) == 0;
}

inline int tcp_connect(int fd, const struct sockaddr_in& addr) {
    int ret = ::connect(fd, reinterpret_cast<const struct sockaddr*>(&addr),
                        sizeof(addr));
    if (ret < 0 && errno == EINPROGRESS) return -EINPROGRESS;
    return ret;
}

inline int get_socket_error(int fd) {
    int err = 0;
    socklen_t len = sizeof(err);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0)
        return errno;
    return err;
}

} // namespace thetis::net::detail
