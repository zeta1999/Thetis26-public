#pragma once

/// @file lwip_backend.hpp
/// @brief FreeRTOS/lwIP select()-based readiness->completion adapter.
///
/// ESP32/FreeRTOS has no epoll, kqueue, or io_uring. We use POSIX select()
/// for readiness detection, available through lwIP's BSD socket compatibility
/// layer (ESP-IDF v5.x maps <sys/select.h> to lwIP internally).
///
/// Same adapter pattern as epoll/kqueue backends:
///   1. User submits async ops -> stored in pending queues
///   2. poll() builds fd_set from pending ops, calls select()
///   3. Readable fds -> drain pending recvs via recvfrom()
///   4. Writable fds -> flush pending sends via sendto()
///   5. Invoke completion callbacks
///
/// Uses sendto/recvfrom (not sendmsg/recvmsg) for maximum lwIP portability.
///
/// Performance notes:
///   - select() is O(max_fd), but ESP32 has <= 16 sockets (FD_SETSIZE=64)
///   - WiFi UDP throughput: 30-40 Mbps (WiFi jitter: 10us to 10ms)
///   - Ethernet UDP throughput: ~80 Mbps (4 threads)
///   - The event loop is never the bottleneck on ESP32

#include "../completion.hpp"
#include "../endpoint.hpp"

#include <cerrno>
#include <cstring>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace thetis::net::detail {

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
};
#endif

class lwip_backend {
public:
    explicit lwip_backend(int /*max_events*/) {}

    ~lwip_backend() = default;

    lwip_backend(const lwip_backend&) = delete;
    lwip_backend& operator=(const lwip_backend&) = delete;

    /// select() is always valid (no kernel object to create).
    bool valid() const { return true; }

    bool add_fd(int fd) {
        registered_fds_.push_back(fd);
        return true;
    }

    bool remove_fd(int fd) {
        for (auto it = registered_fds_.begin(); it != registered_fds_.end(); ++it) {
            if (*it == fd) {
                registered_fds_.erase(it);
                return true;
            }
        }
        return false;
    }

    void submit_recv(int fd, void* buf, std::size_t buf_len,
                     completion_cb cb, void* user_data) {
        pending_recvs_.push_back({fd, buf, buf_len, {}, cb, user_data,
                                  op_type::recv_from});
    }

    void submit_send(int fd, const void* buf, std::size_t len,
                     const endpoint& dest, completion_cb cb, void* user_data) {
        pending_sends_.push_back({fd, const_cast<void*>(buf), len, dest,
                                  cb, user_data, op_type::send_to});
    }

    // --- TCP support (connect/read/write via select readiness) ---

    /// Immediate connect success — ensure fd is tracked for reads.
    void post_connect_rearm(int fd) { add_fd(fd); }

    void submit_connect(int fd, completion_cb cb, void* user_data) {
        // Non-blocking connect: wait for writability via select()
        pending_sends_.push_back({fd, nullptr, 0, {}, cb, user_data,
                                  op_type::connect});
    }

    void submit_read(int fd, void* buf, std::size_t len,
                     completion_cb cb, void* user_data) {
        pending_recvs_.push_back({fd, buf, len, {}, cb, user_data,
                                  op_type::read});
    }

    void submit_write(int fd, const void* buf, std::size_t len,
                      completion_cb cb, void* user_data) {
        pending_sends_.push_back({fd, const_cast<void*>(buf), len, {}, cb,
                                  user_data, op_type::write});
    }

    // --- Timer support ---

    bool add_timer(int /*fd*/, int /*initial_ms*/, int /*interval_ms*/) {
        return true;  // No kernel timer object on ESP32
    }

    bool remove_timer(int /*fd*/) {
        return true;
    }

    /// Timer callback via select() timeout.  On ESP32 there is no timerfd;
    /// we store the callback and fire it after select() returns.
    void submit_timer(int /*fd*/, completion_cb cb, void* user_data) {
        pending_timer_cb_ = cb;
        pending_timer_ud_ = user_data;
    }

    /// Try to complete pending sends immediately (non-blocking).
    int flush_sends() {
        int completed = 0;
        auto it = pending_sends_.begin();
        while (it != pending_sends_.end()) {
            auto& op = *it;
            auto sa = op.dest.to_sockaddr();

            ssize_t n = ::sendto(op.fd, op.buf, op.buf_len, 0,
                                 reinterpret_cast<const struct sockaddr*>(&sa),
                                 sizeof(sa));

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
                ++it;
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

    /// Wait for events via select() and dispatch completions.
    int poll(int timeout_ms) {
        fd_set read_fds, write_fds;
        FD_ZERO(&read_fds);
        FD_ZERO(&write_fds);
        int max_fd = -1;

        // Only add fds that have pending operations
        for (const auto& op : pending_recvs_) {
            FD_SET(op.fd, &read_fds);
            if (op.fd > max_fd) max_fd = op.fd;
        }
        for (const auto& op : pending_sends_) {
            FD_SET(op.fd, &write_fds);
            if (op.fd > max_fd) max_fd = op.fd;
        }

        if (max_fd < 0) return 0;  // Nothing to wait for

        struct timeval tv;
        struct timeval* tv_ptr = nullptr;
        if (timeout_ms >= 0) {
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            tv_ptr = &tv;
        }

        int nready = ::select(max_fd + 1, &read_fds, &write_fds, nullptr, tv_ptr);
        if (nready < 0) {
            if (errno == EINTR) return 0;
            return -1;
        }

        int dispatched = 0;

        // Fire pending timer if select() timed out (nready == 0) or on any wakeup.
        if (pending_timer_cb_) {
            completion c{};
            c.user_data = pending_timer_ud_;
            c.type = op_type::timer;
            c.bytes_transferred = 0;
            c.error = 0;
            auto cb = pending_timer_cb_;
            pending_timer_cb_ = nullptr;
            pending_timer_ud_ = nullptr;
            cb(c);
            ++dispatched;
        }

        for (int fd : registered_fds_) {
            if (FD_ISSET(fd, &read_fds)) {
                dispatched += drain_recvs(fd);
            }
            if (FD_ISSET(fd, &write_fds)) {
                dispatched += flush_sends_for_fd(fd);
            }
        }

        return dispatched;
    }

    bool has_pending() const {
        return !pending_recvs_.empty() || !pending_sends_.empty()
            || pending_timer_cb_ != nullptr;
    }

private:
    int drain_recvs(int fd) {
        int completed = 0;

        for (;;) {
            auto it = find_pending_recv(fd);
            if (it == pending_recvs_.end()) break;

            auto& op = *it;

            struct sockaddr_in src_addr{};
            socklen_t addrlen = sizeof(src_addr);

            ssize_t n = ::recvfrom(fd, op.buf, op.buf_len, 0,
                                   reinterpret_cast<struct sockaddr*>(&src_addr),
                                   &addrlen);

            completion c{};
            c.user_data = op.user_data;
            c.type = op.type;  // recv_from or read

            if (n >= 0) {
                c.bytes_transferred = n;
                c.error = 0;
                if (op.type == op_type::recv_from)
                    c.remote = endpoint::from_sockaddr(src_addr);
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;  // No more data available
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
            completion c{};
            c.user_data = op.user_data;
            c.type = op.type;

            if (op.type == op_type::connect) {
                // Writable after non-blocking connect = connected (or error)
                int err = 0;
                socklen_t elen = sizeof(err);
                ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen);
                c.bytes_transferred = 0;
                c.error = err;
                op.cb(c);
                it = pending_sends_.erase(it);
                ++completed;
            } else if (op.type == op_type::write) {
                ssize_t n = ::send(op.fd, op.buf, op.buf_len, 0);
                if (n >= 0) {
                    c.bytes_transferred = n;
                    c.error = 0;
                    op.cb(c);
                    it = pending_sends_.erase(it);
                    ++completed;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else {
                    c.bytes_transferred = -1;
                    c.error = errno;
                    op.cb(c);
                    it = pending_sends_.erase(it);
                    ++completed;
                }
            } else {
                // send_to (UDP)
                auto sa = op.dest.to_sockaddr();
                ssize_t n = ::sendto(op.fd, op.buf, op.buf_len, 0,
                                     reinterpret_cast<const struct sockaddr*>(&sa),
                                     sizeof(sa));
                c.remote = op.dest;
                if (n >= 0) {
                    c.bytes_transferred = n;
                    c.error = 0;
                    op.cb(c);
                    it = pending_sends_.erase(it);
                    ++completed;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else {
                    c.bytes_transferred = -1;
                    c.error = errno;
                    op.cb(c);
                    it = pending_sends_.erase(it);
                    ++completed;
                }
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

    std::vector<int> registered_fds_;
    std::vector<pending_op> pending_recvs_;
    std::vector<pending_op> pending_sends_;
    completion_cb pending_timer_cb_ = nullptr;
    void*         pending_timer_ud_ = nullptr;
};

} // namespace thetis::net::detail
