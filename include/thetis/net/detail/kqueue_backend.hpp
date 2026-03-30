#pragma once

/// @file kqueue_backend.hpp
/// @brief macOS/BSD kqueue readiness->completion adapter.
///
/// Same strategy as the epoll backend: kqueue tells us "socket is
/// readable/writable", we call recvmsg/sendmsg, then invoke the
/// completion callback. Uses level-triggered filters (the default)
/// to match epoll LT behavior.

#include "../completion.hpp"
#include "../endpoint.hpp"
#include "socket_ops.hpp"

#include <cerrno>
#include <cstring>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

namespace thetis::net::detail {

// pending_op is shared with epoll_backend.hpp but may not be included
// on Darwin — redefine if needed.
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

class kqueue_backend {
public:
    explicit kqueue_backend(int max_events)
        : max_events_(max_events)
        , events_(static_cast<std::size_t>(max_events))
    {
        kq_ = ::kqueue();
    }

    ~kqueue_backend() {
        if (kq_ >= 0) ::close(kq_);
    }

    kqueue_backend(const kqueue_backend&) = delete;
    kqueue_backend& operator=(const kqueue_backend&) = delete;

    bool valid() const { return kq_ >= 0; }

    bool add_fd(int fd) {
        // Register EVFILT_READ only. EVFILT_WRITE is added on demand by
        // enable_write() — level-triggered EVFILT_WRITE fires continuously
        // on writable sockets, starving EVFILT_READ on macOS/FreeBSD kqueue.
        struct kevent change;
        EV_SET(&change, static_cast<uintptr_t>(fd), EVFILT_READ,
               EV_ADD | EV_ENABLE, 0, 0, nullptr);
        return ::kevent(kq_, &change, 1, nullptr, 0, nullptr) == 0;
    }

    /// Add a TCP socket — only registers EVFILT_WRITE initially.
    /// EVFILT_READ is added after connect completes (macOS kqueue bug:
    /// registering EVFILT_READ on a pre-connect socket permanently
    /// misses READ events after connection).
    bool add_tcp_fd(int fd) {
        struct kevent change;
        EV_SET(&change, static_cast<uintptr_t>(fd), EVFILT_WRITE,
               EV_ADD | EV_ENABLE, 0, 0, nullptr);
        return ::kevent(kq_, &change, 1, nullptr, 0, nullptr) == 0;
    }

    /// After TCP connect completes: enable EVFILT_READ, disable EVFILT_WRITE.
    /// macOS kqueue: level-triggered EVFILT_WRITE starves EVFILT_READ on the
    /// same fd. EVFILT_WRITE is re-enabled on demand when TCP writes are pending.
    void post_connect_rearm(int fd) {
        struct kevent changes[2];
        EV_SET(&changes[0], static_cast<uintptr_t>(fd), EVFILT_READ,
               EV_ADD | EV_ENABLE, 0, 0, nullptr);
        EV_SET(&changes[1], static_cast<uintptr_t>(fd), EVFILT_WRITE,
               EV_DISABLE, 0, 0, nullptr);
        ::kevent(kq_, changes, 2, nullptr, 0, nullptr);
    }

    /// Temporarily re-enable EVFILT_WRITE for a TCP fd (for pending writes).
    void enable_write(int fd) {
        struct kevent change;
        EV_SET(&change, static_cast<uintptr_t>(fd), EVFILT_WRITE,
               EV_ENABLE, 0, 0, nullptr);
        ::kevent(kq_, &change, 1, nullptr, 0, nullptr);
    }

    void disable_write(int fd) {
        struct kevent change;
        EV_SET(&change, static_cast<uintptr_t>(fd), EVFILT_WRITE,
               EV_DISABLE, 0, 0, nullptr);
        ::kevent(kq_, &change, 1, nullptr, 0, nullptr);
    }

    bool remove_fd(int fd) {
        struct kevent changes[2];
        EV_SET(&changes[0], static_cast<uintptr_t>(fd), EVFILT_READ,
               EV_DELETE, 0, 0, nullptr);
        EV_SET(&changes[1], static_cast<uintptr_t>(fd), EVFILT_WRITE,
               EV_DELETE, 0, 0, nullptr);
        // Ignore errors — fd may already be closed
        ::kevent(kq_, changes, 2, nullptr, 0, nullptr);
        return true;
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

    void submit_connect(int fd, completion_cb cb, void* user_data) {
        // Register EVFILT_WRITE for connect completion notification.
        // EVFILT_READ is NOT registered here — it's added AFTER connect
        // completes (macOS kqueue: pre-connect EVFILT_READ is permanently
        // lost after connection, so we defer registration).
        struct kevent change;
        EV_SET(&change, static_cast<uintptr_t>(fd), EVFILT_WRITE,
               EV_ADD | EV_ENABLE, 0, 0, nullptr);
        ::kevent(kq_, &change, 1, nullptr, 0, nullptr);

        pending_connects_.push_back({fd, nullptr, 0, {}, cb, user_data,
                                     op_type::connect, 0});
    }

    void submit_read(int fd, void* buf, std::size_t len,
                     completion_cb cb, void* user_data) {
        pending_reads_.push_back({fd, buf, len, {}, cb, user_data,
                                  op_type::read, 0});
    }

    void submit_write(int fd, const void* buf, std::size_t len,
                      completion_cb cb, void* user_data) {
        pending_writes_.push_back({fd, const_cast<void*>(buf), len, {},
                                   cb, user_data, op_type::write, 0});
    }

    /// Register a kqueue EVFILT_TIMER. ident is a unique timer ID (not an fd).
    /// initial_ms: first expiration delay. interval_ms: repeat interval (0 = one-shot).
    bool add_timer(int ident, uint64_t initial_ms, uint64_t interval_ms) {
        struct kevent change{};
        uint16_t flags = EV_ADD | EV_ENABLE;
        if (interval_ms == 0) flags |= EV_ONESHOT;
        EV_SET(&change, static_cast<uintptr_t>(ident), EVFILT_TIMER,
               flags, NOTE_USECONDS,
               static_cast<intptr_t>(initial_ms * 1000), nullptr);
        return ::kevent(kq_, &change, 1, nullptr, 0, nullptr) == 0;
    }

    /// Deregister a kqueue EVFILT_TIMER.
    bool remove_timer(int ident) {
        struct kevent change{};
        EV_SET(&change, static_cast<uintptr_t>(ident), EVFILT_TIMER,
               EV_DELETE, 0, 0, nullptr);
        ::kevent(kq_, &change, 1, nullptr, 0, nullptr);
        return true;
    }

    void submit_timer(int ident, completion_cb cb, void* user_data) {
        pending_timers_.push_back({ident, nullptr, 0, {}, cb, user_data,
                                   op_type::timer, 0});
    }

    /// Try to complete pending sends immediately (non-blocking).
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

            ssize_t n = ::sendmsg(op.fd, &msg, 0);  // no MSG_DONTWAIT on macOS, use non-blocking fd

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

        // Flush TCP writes proactively — with edge-triggered EVFILT_WRITE,
        // we can't rely on poll() to flush writes submitted during callbacks.
        completed += flush_tcp_writes();

        return completed;
    }

    /// Wait for events and dispatch completions.
    int poll(int timeout_ms) {
        int dispatched = 0;

        struct timespec ts;
        struct timespec* ts_ptr = nullptr;
        if (timeout_ms >= 0) {
            ts.tv_sec = timeout_ms / 1000;
            ts.tv_nsec = (timeout_ms % 1000) * 1000000L;
            ts_ptr = &ts;
        }

        int nev = ::kevent(kq_, nullptr, 0, events_.data(), max_events_, ts_ptr);
        if (nev < 0) {
            if (errno == EINTR) return 0;
            return -1;
        }

        for (int i = 0; i < nev; ++i) {
            auto& ev = events_[static_cast<std::size_t>(i)];
            int fd = static_cast<int>(ev.ident);

            if (ev.filter == EVFILT_TIMER) {
                // EVFILT_TIMER: ident is the timer ID, not a real fd.
                dispatched += drain_timers(fd);
            } else if (ev.filter == EVFILT_READ) {
                dispatched += drain_recvs(fd);
                dispatched += drain_tcp_reads(fd);
                dispatched += drain_timers(fd);  // Linux timerfd fallback
            } else if (ev.filter == EVFILT_WRITE) {
                dispatched += complete_connects(fd);
                dispatched += flush_sends_for_fd(fd);
                dispatched += flush_tcp_writes_for_fd(fd);
            }

            if (ev.flags & EV_EOF) {
                dispatched += complete_connects(fd);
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

            ssize_t n = ::recvmsg(fd, &msg, 0);

            completion c{};
            c.user_data = op.user_data;
            c.type = op_type::recv_from;

            if (n >= 0) {
                c.bytes_transferred = n;
                c.error = 0;
                c.remote = endpoint::from_sockaddr(src_addr);
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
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

            ssize_t n = ::sendmsg(op.fd, &msg, 0);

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
                break;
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

            // Enable READ, disable WRITE (macOS kqueue: WRITE starves READ).
            if (err == 0) post_connect_rearm(fd);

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
            ssize_t n = ::recv(op.fd, op.buf, op.buf_len, 0);

            completion c{};
            c.user_data = op.user_data;
            c.type = op_type::read;

            if (n > 0) {
                c.bytes_transferred = n;
                c.error = 0;
            } else if (n == 0) {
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

            ssize_t n = ::send(op.fd, ptr, remaining, 0);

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

            ssize_t n = ::send(op.fd, ptr, remaining, 0);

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

    // --- Timer drain ---
    int drain_timers(int fd) {
        // Collect matching timers first, THEN fire callbacks.
        // Callbacks may push_back to pending_timers_ (e.g., re-arm),
        // which can reallocate and invalidate iterators.
        static thread_local std::vector<std::pair<completion_cb, void*>> ready;
        ready.clear();

        auto it = pending_timers_.begin();
        while (it != pending_timers_.end()) {
            if (it->fd != fd) { ++it; continue; }
            ready.push_back({it->cb, it->user_data});
            it = pending_timers_.erase(it);
        }

        for (auto& [cb, ud] : ready) {
            completion c{};
            c.user_data = ud;
            c.type = op_type::timer;
            c.bytes_transferred = 1;
            c.error = 0;
            cb(c);
        }
        return static_cast<int>(ready.size());
    }

    int kq_{-1};
    int max_events_;
    std::vector<struct kevent> events_;
    std::vector<pending_op> pending_recvs_;
    std::vector<pending_op> pending_sends_;
    std::vector<pending_op> pending_connects_;
    std::vector<pending_op> pending_reads_;
    std::vector<pending_op> pending_writes_;
    std::vector<pending_op> pending_timers_;
};

} // namespace thetis::net::detail
