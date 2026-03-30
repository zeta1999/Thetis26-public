#pragma once

/// @file event_loop.hpp
/// @brief Completion-based event loop for async UDP I/O.
///
/// Single-threaded: callbacks are invoked on the event loop thread.
/// The user submits async_recv_from / async_send_to operations, then
/// calls run_once() or run() to drive the loop.

#include "backend.hpp"
#include "completion.hpp"
#include "tcp_socket.hpp"
#include "timer.hpp"
#include "udp_socket.hpp"

#include <atomic>
#include <cstdint>

#if defined(THETIS_NET_BACKEND_DPDK)
#  include "detail/dpdk_backend.hpp"
#elif defined(THETIS_NET_BACKEND_XDP)
#  include "detail/xdp_backend.hpp"
#elif defined(THETIS_NET_BACKEND_EPOLL)
#  include "detail/epoll_backend.hpp"
#elif defined(THETIS_NET_BACKEND_KQUEUE)
#  include "detail/kqueue_backend.hpp"
#elif defined(THETIS_NET_BACKEND_IOURING)
#  include "detail/iouring_backend.hpp"
#elif defined(THETIS_NET_BACKEND_LWIP)
#  include "detail/lwip_backend.hpp"
#endif

namespace thetis::net {

class event_loop {
public:
    explicit event_loop(int max_events = 256)
        : backend_(max_events)
    {}

    bool valid() const { return backend_.valid(); }

    /// Register a socket with the event loop.
    bool add(udp_socket& sock) {
        return backend_.add_fd(sock.fd());
    }

    /// Deregister a socket from the event loop.
    bool remove(udp_socket& sock) {
        return backend_.remove_fd(sock.fd());
    }

    /// Queue an async receive. When data arrives on sock, copy into
    /// buf[0..buf_len) and invoke cb with bytes_transferred + source endpoint.
    void async_recv_from(udp_socket& sock,
                         void* buf, std::size_t buf_len,
                         completion_cb cb, void* user_data = nullptr) {
        backend_.submit_recv(sock.fd(), buf, buf_len, cb, user_data);
    }

    /// Queue an async send. Send buf[0..len) to dest, invoke cb when done.
    void async_send_to(udp_socket& sock,
                       const void* buf, std::size_t len,
                       const endpoint& dest,
                       completion_cb cb, void* user_data = nullptr) {
        backend_.submit_send(sock.fd(), buf, len, dest, cb, user_data);
    }

    // --- TCP socket support ---

    /// Register a TCP socket with the event loop.
    bool add(tcp_socket& sock) {
        // For TCP sockets that will use async_connect, the fd is NOT
        // registered here — async_connect handles kqueue registration
        // at the right time. See submit_connect / complete_connects.
        // Returning true means "socket tracked" even though not yet in kqueue.
        (void)sock;
        return true;
    }

    /// Deregister a TCP socket from the event loop.
    bool remove(tcp_socket& sock) {
        return backend_.remove_fd(sock.fd());
    }

    /// Queue an async connect. The tcp_socket must have already called
    /// connect() returning -EINPROGRESS, or this submits the connect
    /// via io_uring. Callback fires when connected or on error.
    void async_connect(tcp_socket& sock, const endpoint& dest,
                       completion_cb cb, void* user_data = nullptr) {
#if defined(THETIS_NET_BACKEND_IOURING)
        auto sa = dest.to_sockaddr();
        backend_.submit_connect(sock.fd(), sa, cb, user_data);
#else
        // For epoll/kqueue: initiate non-blocking connect, then wait
        sock.set_nonblocking();
        auto sa = dest.to_sockaddr();
        int ret = detail::tcp_connect(sock.fd(), sa);
        if (ret == 0) {
            // Connected immediately (common on FreeBSD loopback).
            // Register EVFILT_READ so subsequent async_read works.
            backend_.post_connect_rearm(sock.fd());
            completion c{};
            c.user_data = user_data;
            c.type = op_type::connect;
            c.bytes_transferred = 0;
            c.error = 0;
            cb(c);
        } else if (ret == -EINPROGRESS) {
            backend_.submit_connect(sock.fd(), cb, user_data);
        } else {
            completion c{};
            c.user_data = user_data;
            c.type = op_type::connect;
            c.bytes_transferred = -1;
            c.error = -ret;
            cb(c);
        }
#endif
    }

    /// Queue an async TCP read.
    void async_read(tcp_socket& sock, void* buf, std::size_t len,
                    completion_cb cb, void* user_data = nullptr) {
        backend_.submit_read(sock.fd(), buf, len, cb, user_data);
    }

    /// Queue an async TCP write. Completes when all bytes are sent
    /// (backends handle partial writes internally).
    void async_write(tcp_socket& sock, const void* buf, std::size_t len,
                     completion_cb cb, void* user_data = nullptr) {
        backend_.submit_write(sock.fd(), buf, len, cb, user_data);
    }

    // --- Timer support ---

    /// Register a timer with the event loop. Arm the timer before calling add().
    bool add(timer& t) {
#if defined(__linux__)
        return backend_.add_fd(t.fd());
#else
        // kqueue: register EVFILT_TIMER with the timer's unique ident.
        return backend_.add_timer(t.fd(), t.initial_ms(), t.interval_ms());
#endif
    }

    bool remove(timer& t) {
#if defined(__linux__)
        return backend_.remove_fd(t.fd());
#else
        return backend_.remove_timer(t.fd());
#endif
    }

    /// Wait for timer expiration. The callback fires once when the timer
    /// triggers. For repeating timers, re-submit after callback.
    void async_wait(timer& t, completion_cb cb, void* user_data = nullptr) {
        backend_.submit_timer(t.fd(), cb, user_data);
    }

    /// Try to complete pending sends immediately (non-blocking).
    void flush() {
        backend_.flush_sends();
    }

    /// Flush + wait for completions + dispatch callbacks.
    /// Returns number of completions dispatched.
    /// timeout_ms: -1 = block until event, 0 = poll, >0 = timeout.
    int run_once(int timeout_ms = -1) {
        backend_.flush_sends();
        return backend_.poll(timeout_ms);
    }

    /// Loop run_once() until stop() is called.
    void run() {
        running_.store(true, std::memory_order_relaxed);
        while (running_.load(std::memory_order_relaxed)) {
            run_once(100);  // 100ms timeout to check stop flag
        }
    }

    /// Stop the run() loop (safe to call from a callback or another thread).
    void stop() {
        running_.store(false, std::memory_order_relaxed);
    }

    bool has_pending() const { return backend_.has_pending(); }

#if defined(THETIS_NET_BACKEND_IOURING)
    /// Enable multishot recv mode (io_uring only).
    /// Uses provided buffer ring + one persistent SQE per fd.
    /// Must be called before add() to take effect for a socket.
    void enable_multishot_recv(bool enable = true) {
        backend_.enable_multishot_recv(enable);
    }

    bool multishot_recv_enabled() const {
        return backend_.multishot_recv_enabled();
    }

    /// Enable zero-copy send mode (io_uring only).
    /// Uses IORING_OP_SENDMSG_ZC — avoids kernel copy for large payloads.
    /// Buffer must remain valid until callback fires (deferred to notification).
    void enable_zerocopy_send(bool enable = true) {
        backend_.enable_zerocopy_send(enable);
    }

    bool zerocopy_send_enabled() const {
        return backend_.zerocopy_send_enabled();
    }
#endif

    uint64_t total_recv()   const { return recv_count_.load(std::memory_order_relaxed); }
    uint64_t total_send()   const { return send_count_.load(std::memory_order_relaxed); }
    uint64_t total_errors() const { return error_count_.load(std::memory_order_relaxed); }

private:
#if defined(THETIS_NET_BACKEND_DPDK)
    detail::dpdk_backend backend_;
#elif defined(THETIS_NET_BACKEND_XDP)
    detail::xdp_backend backend_;
#elif defined(THETIS_NET_BACKEND_EPOLL)
    detail::epoll_backend backend_;
#elif defined(THETIS_NET_BACKEND_KQUEUE)
    detail::kqueue_backend backend_;
#elif defined(THETIS_NET_BACKEND_IOURING)
    detail::iouring_backend backend_;
#elif defined(THETIS_NET_BACKEND_LWIP)
    detail::lwip_backend backend_;
#endif

    std::atomic<bool>     running_{false};
    std::atomic<uint64_t> recv_count_{0};
    std::atomic<uint64_t> send_count_{0};
    std::atomic<uint64_t> error_count_{0};
};

} // namespace thetis::net
