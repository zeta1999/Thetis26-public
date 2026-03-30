#pragma once

/// @file epoll_backend.hpp
/// @brief Linux epoll readiness→completion adapter.
///
/// Strategy: epoll tells us "socket is readable/writable", we call
/// recvmsg/sendmsg, then invoke the completion callback. Edge-triggered
/// (EPOLLET) to avoid redundant notifications.

#include "../completion.hpp"
#include "../endpoint.hpp"
#include "socket_ops.hpp"

#include <cerrno>
#include <cstring>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace thetis::net::detail {

/// A pending async operation (recv/send/connect/read/write) queued by the user.
#ifndef THETIS_NET_PENDING_OP_DEFINED
#define THETIS_NET_PENDING_OP_DEFINED
struct pending_op {
    int             fd;
    void*           buf;
    std::size_t     buf_len;
    endpoint        dest;           // only used for send_to
    completion_cb   cb;
    void*           user_data;
    op_type         type;
    std::size_t     bytes_written{0}; // TCP write offset for partial sends
};
#endif

class epoll_backend {
public:
    explicit epoll_backend(int max_events)
        : max_events_(max_events)
        , events_(static_cast<std::size_t>(max_events))
    {
        epoll_fd_ = ::epoll_create1(EPOLL_CLOEXEC);
    }

    ~epoll_backend() {
        if (epoll_fd_ >= 0) ::close(epoll_fd_);
    }

    epoll_backend(const epoll_backend&) = delete;
    epoll_backend& operator=(const epoll_backend&) = delete;

    bool valid() const { return epoll_fd_ >= 0; }

    bool add_fd(int fd) {
        struct epoll_event ev{};
        // Level-triggered with EPOLLIN only — EPOLLOUT is added on-demand
        // when submit_connect/submit_write is called, and removed when
        // all pending connects/writes complete. This avoids spurious
        // EPOLLOUT wakeups on connected TCP sockets (M5 fix).
        ev.events = EPOLLIN;
        ev.data.fd = fd;
        return ::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev) == 0;
    }

    bool remove_fd(int fd) {
        return ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr) == 0;
    }

    void submit_recv(int fd, void* buf, std::size_t buf_len,
                     completion_cb cb, void* user_data) {
        pending_recvs_.push_back({fd, buf, buf_len, {}, cb, user_data,
                                  op_type::recv_from});
    }

    void submit_send(int fd, const void* buf, std::size_t len,
                     const endpoint& dest, completion_cb cb, void* user_data) {
        pending_sends_.push_back({fd, const_cast<void*>(buf), len, dest,
                                  cb, user_data, op_type::send_to, 0});
    }

    // --- TCP operations ---

    /// Called when connect() returns 0 (immediate success, e.g. FreeBSD
    /// loopback). Registers the fd with epoll so subsequent reads work.
    void post_connect_rearm(int fd) {
        add_fd(fd);
    }

    void submit_connect(int fd, completion_cb cb, void* user_data) {
        // Connect is in progress (EINPROGRESS) — wait for EPOLLOUT.
        // add_fd first: event_loop::add(tcp_socket) is a no-op (kqueue
        // defers registration), so the fd may not yet be in epoll.
        add_fd(fd);  // harmless EEXIST if already added
        pending_connects_.push_back({fd, nullptr, 0, {}, cb, user_data,
                                     op_type::connect, 0});
        ensure_epollout(fd);
    }

    void submit_read(int fd, void* buf, std::size_t len,
                     completion_cb cb, void* user_data) {
        pending_reads_.push_back({fd, buf, len, {}, cb, user_data,
                                  op_type::read, 0});
    }

    void submit_timer(int fd, completion_cb cb, void* user_data) {
        pending_timers_.push_back({fd, nullptr, 0, {}, cb, user_data,
                                   op_type::timer, 0});
    }

    void submit_write(int fd, const void* buf, std::size_t len,
                      completion_cb cb, void* user_data) {
        pending_writes_.push_back({fd, const_cast<void*>(buf), len, {},
                                   cb, user_data, op_type::write, 0});
        ensure_epollout(fd);
    }

    /// Try to complete pending sends immediately (non-blocking).
    /// Returns number of sends completed.
    int flush_sends() {
        int completed = 0;
        auto it = pending_sends_.begin();
        while (it != pending_sends_.end()) {
            auto& op = *it;
            auto sa = op.dest.to_sockaddr();

            struct msghdr msg{};
            struct iovec iov{};
            iov.iov_base = op.buf;
            iov.iov_len = op.buf_len;
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_name = &sa;
            msg.msg_namelen = sizeof(sa);

            ssize_t n = ::sendmsg(op.fd, &msg, MSG_DONTWAIT);

            completion c{};
            c.user_data = op.user_data;
            c.type = op_type::send_to;
            c.remote = op.dest;

            if (n >= 0) {
                c.bytes_transferred = n;
                c.error = 0;
                op.cb(c);
                it = pending_sends_.erase(it);
                ++completed;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // Can't send yet — keep in queue, wait for epoll writable
                ++it;
            } else {
                c.bytes_transferred = -1;
                c.error = errno;
                op.cb(c);
                it = pending_sends_.erase(it);
                ++completed;
            }
        }

        // Flush TCP writes (handle partial sends)
        completed += flush_tcp_writes();

        return completed;
    }

    /// Wait for events and dispatch completions.
    /// Returns number of completions dispatched.
    int poll(int timeout_ms) {
        int dispatched = 0;

        int nfds = ::epoll_wait(epoll_fd_, events_.data(), max_events_,
                                timeout_ms);
        if (nfds < 0) {
            if (errno == EINTR) return 0;
            return -1;
        }

        for (int i = 0; i < nfds; ++i) {
            int fd = events_[static_cast<std::size_t>(i)].data.fd;
            uint32_t ev = events_[static_cast<std::size_t>(i)].events;

            // Readable: drain pending recvs/reads/timers for this fd
            if (ev & EPOLLIN) {
                dispatched += drain_recvs(fd);
                dispatched += drain_tcp_reads(fd);
                dispatched += drain_timers(fd);
            }

            // Writable: complete connects, flush sends/writes for this fd
            if (ev & EPOLLOUT) {
                dispatched += complete_connects(fd);
                dispatched += flush_sends_for_fd(fd);
                dispatched += flush_tcp_writes_for_fd(fd);
                maybe_clear_epollout(fd);
            }

            // Error/hangup: notify pending connects, reads, and writes (L2 fix)
            if (ev & (EPOLLERR | EPOLLHUP)) {
                dispatched += complete_connects(fd);
                dispatched += error_pending_reads(fd);
                dispatched += error_pending_writes(fd);
            }
        }

        return dispatched;
    }

    bool has_pending() const {
        return !pending_recvs_.empty() || !pending_sends_.empty() ||
               !pending_connects_.empty() || !pending_reads_.empty() ||
               !pending_writes_.empty() || !pending_timers_.empty();
    }

private:
    int drain_recvs(int fd) {
        int completed = 0;

        // Find pending recv ops for this fd (edge-triggered: drain all available)
        for (;;) {
            auto it = find_pending_recv(fd);
            if (it == pending_recvs_.end()) break;

            auto& op = *it;

            struct sockaddr_in src_addr{};
            struct msghdr msg{};
            struct iovec iov{};
            iov.iov_base = op.buf;
            iov.iov_len = op.buf_len;
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_name = &src_addr;
            msg.msg_namelen = sizeof(src_addr);

            ssize_t n = ::recvmsg(fd, &msg, MSG_DONTWAIT);

            completion c{};
            c.user_data = op.user_data;
            c.type = op_type::recv_from;

            if (n >= 0) {
                c.bytes_transferred = n;
                c.error = 0;
                c.remote = endpoint::from_sockaddr(src_addr);
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // No more data — stop draining
                break;
            } else {
                c.bytes_transferred = -1;
                c.error = errno;
            }

            auto cb = op.cb;
            pending_recvs_.erase(it);
            cb(c);
            ++completed;
        }

        return completed;
    }

    int flush_sends_for_fd(int fd) {
        int completed = 0;
        auto it = pending_sends_.begin();
        while (it != pending_sends_.end()) {
            if (it->fd != fd) { ++it; continue; }

            auto& op = *it;
            auto sa = op.dest.to_sockaddr();

            struct msghdr msg{};
            struct iovec iov{};
            iov.iov_base = op.buf;
            iov.iov_len = op.buf_len;
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_name = &sa;
            msg.msg_namelen = sizeof(sa);

            ssize_t n = ::sendmsg(op.fd, &msg, MSG_DONTWAIT);

            completion c{};
            c.user_data = op.user_data;
            c.type = op_type::send_to;
            c.remote = op.dest;

            if (n >= 0) {
                c.bytes_transferred = n;
                c.error = 0;
                op.cb(c);
                it = pending_sends_.erase(it);
                ++completed;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;  // Socket buffer full, try again later
            } else {
                c.bytes_transferred = -1;
                c.error = errno;
                op.cb(c);
                it = pending_sends_.erase(it);
                ++completed;
            }
        }
        return completed;
    }

    std::vector<pending_op>::iterator find_pending_recv(int fd) {
        for (auto it = pending_recvs_.begin(); it != pending_recvs_.end(); ++it) {
            if (it->fd == fd) return it;
        }
        return pending_recvs_.end();
    }

    // --- TCP connect completion ---
    int complete_connects(int fd) {
        int completed = 0;
        auto it = pending_connects_.begin();
        while (it != pending_connects_.end()) {
            if (it->fd != fd) { ++it; continue; }

            int err = get_socket_error(fd);

            completion c{};
            c.user_data = it->user_data;
            c.type = op_type::connect;
            if (err == 0) {
                c.bytes_transferred = 0;
                c.error = 0;
            } else {
                c.bytes_transferred = -1;
                c.error = err;
            }

            auto cb = it->cb;
            it = pending_connects_.erase(it);
            cb(c);
            ++completed;
        }
        return completed;
    }

    // --- TCP read (stream recv) ---
    int drain_tcp_reads(int fd) {
        int completed = 0;
        auto it = pending_reads_.begin();
        while (it != pending_reads_.end()) {
            if (it->fd != fd) { ++it; continue; }

            auto& op = *it;
            ssize_t n = ::recv(op.fd, op.buf, op.buf_len, MSG_DONTWAIT);

            completion c{};
            c.user_data = op.user_data;
            c.type = op_type::read;

            if (n > 0) {
                c.bytes_transferred = n;
                c.error = 0;
            } else if (n == 0) {
                // EOF — connection closed by peer
                c.bytes_transferred = 0;
                c.error = 0;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                ++it;
                continue;
            } else {
                c.bytes_transferred = -1;
                c.error = errno;
            }

            auto cb = op.cb;
            it = pending_reads_.erase(it);
            cb(c);
            ++completed;
        }
        return completed;
    }

    // --- TCP write (stream send with partial write tracking) ---
    int flush_tcp_writes() {
        int completed = 0;
        auto it = pending_writes_.begin();
        while (it != pending_writes_.end()) {
            auto& op = *it;
            auto* ptr = static_cast<const uint8_t*>(op.buf) + op.bytes_written;
            std::size_t remaining = op.buf_len - op.bytes_written;

            ssize_t n = ::send(op.fd, ptr, remaining, MSG_DONTWAIT | MSG_NOSIGNAL);

            if (n > 0) {
                op.bytes_written += static_cast<std::size_t>(n);
                if (op.bytes_written >= op.buf_len) {
                    // All bytes sent
                    completion c{};
                    c.user_data = op.user_data;
                    c.type = op_type::write;
                    c.bytes_transferred = static_cast<ssize_t>(op.buf_len);
                    c.error = 0;
                    auto cb = op.cb;
                    it = pending_writes_.erase(it);
                    cb(c);
                    ++completed;
                } else {
                    // Partial send — keep in queue
                    ++it;
                }
            } else if (n == 0 || errno == EAGAIN || errno == EWOULDBLOCK) {
                ++it;
            } else {
                completion c{};
                c.user_data = op.user_data;
                c.type = op_type::write;
                c.bytes_transferred = -1;
                c.error = errno;
                auto cb = op.cb;
                it = pending_writes_.erase(it);
                cb(c);
                ++completed;
            }
        }
        return completed;
    }

    int flush_tcp_writes_for_fd(int fd) {
        int completed = 0;
        auto it = pending_writes_.begin();
        while (it != pending_writes_.end()) {
            if (it->fd != fd) { ++it; continue; }

            auto& op = *it;
            auto* ptr = static_cast<const uint8_t*>(op.buf) + op.bytes_written;
            std::size_t remaining = op.buf_len - op.bytes_written;

            ssize_t n = ::send(op.fd, ptr, remaining, MSG_DONTWAIT | MSG_NOSIGNAL);

            if (n > 0) {
                op.bytes_written += static_cast<std::size_t>(n);
                if (op.bytes_written >= op.buf_len) {
                    completion c{};
                    c.user_data = op.user_data;
                    c.type = op_type::write;
                    c.bytes_transferred = static_cast<ssize_t>(op.buf_len);
                    c.error = 0;
                    auto cb = op.cb;
                    it = pending_writes_.erase(it);
                    cb(c);
                    ++completed;
                } else {
                    ++it;
                }
            } else if (n == 0 || errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            } else {
                completion c{};
                c.user_data = op.user_data;
                c.type = op_type::write;
                c.bytes_transferred = -1;
                c.error = errno;
                auto cb = op.cb;
                it = pending_writes_.erase(it);
                cb(c);
                ++completed;
            }
        }
        return completed;
    }

    // --- Timer drain (timerfd readable) ---
    int drain_timers(int fd) {
        int completed = 0;
        auto it = pending_timers_.begin();
        while (it != pending_timers_.end()) {
            if (it->fd != fd) { ++it; continue; }

            // Read the timerfd to acknowledge the expiration
            uint64_t expirations = 0;
            ssize_t n = ::read(fd, &expirations, sizeof(expirations));

            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                ++it;
                continue;
            }

            completion c{};
            c.user_data = it->user_data;
            c.type = op_type::timer;
            c.bytes_transferred = (n > 0) ? static_cast<ssize_t>(expirations) : 0;
            c.error = (n < 0) ? errno : 0;

            auto cb = it->cb;
            it = pending_timers_.erase(it);
            cb(c);
            ++completed;
        }
        return completed;
    }

    // --- EPOLLOUT management (M5 fix) ---

    void ensure_epollout(int fd) {
        struct epoll_event ev{};
        ev.events = EPOLLIN | EPOLLOUT;
        ev.data.fd = fd;
        ::epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd, &ev);
    }

    void maybe_clear_epollout(int fd) {
        // Only clear EPOLLOUT if no more pending connects/writes/sends for this fd
        for (auto& op : pending_connects_) if (op.fd == fd) return;
        for (auto& op : pending_writes_)   if (op.fd == fd) return;
        for (auto& op : pending_sends_)    if (op.fd == fd) return;
        struct epoll_event ev{};
        ev.events = EPOLLIN;
        ev.data.fd = fd;
        ::epoll_ctl(epoll_fd_, EPOLL_CTL_MOD, fd, &ev);
    }

    // --- Error propagation to pending reads/writes (L2 fix) ---

    int error_pending_reads(int fd) {
        int completed = 0;
        int err = get_socket_error(fd);
        if (err == 0) err = EIO;

        auto it = pending_reads_.begin();
        while (it != pending_reads_.end()) {
            if (it->fd != fd) { ++it; continue; }
            completion c{};
            c.user_data = it->user_data;
            c.type = op_type::read;
            c.bytes_transferred = -1;
            c.error = err;
            auto cb = it->cb;
            it = pending_reads_.erase(it);
            cb(c);
            ++completed;
        }
        return completed;
    }

    int error_pending_writes(int fd) {
        int completed = 0;
        int err = get_socket_error(fd);
        if (err == 0) err = EIO;

        auto it = pending_writes_.begin();
        while (it != pending_writes_.end()) {
            if (it->fd != fd) { ++it; continue; }
            completion c{};
            c.user_data = it->user_data;
            c.type = op_type::write;
            c.bytes_transferred = -1;
            c.error = err;
            auto cb = it->cb;
            it = pending_writes_.erase(it);
            cb(c);
            ++completed;
        }
        return completed;
    }

    int epoll_fd_{-1};
    int max_events_;
    std::vector<struct epoll_event> events_;
    std::vector<pending_op> pending_recvs_;
    std::vector<pending_op> pending_sends_;
    std::vector<pending_op> pending_connects_;
    std::vector<pending_op> pending_reads_;
    std::vector<pending_op> pending_writes_;
    std::vector<pending_op> pending_timers_;
};

} // namespace thetis::net::detail
