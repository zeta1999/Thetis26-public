#pragma once

/// @file iouring_backend.hpp
/// @brief Linux io_uring completion-based backend.
///
/// Direct proactor: io_uring SQEs map 1:1 to our async operations.
/// No readiness→completion adapter needed — io_uring IS completion-based.
///
/// Two recv modes:
/// - Single-shot (default): one SQE per recv, user buffer used directly.
/// - Multishot (opt-in via enable_multishot_recv): one SQE per fd produces
///   many CQEs. Kernel picks buffers from a provided buffer ring, data is
///   copied to user buffers in the completion handler. Reduces SQE overhead
///   for high-throughput recv workloads.
///
/// Requires: Linux 5.1+, liburing (liburing-dev on Ubuntu/Debian).
/// Multishot requires: Linux 6.0+, liburing 2.3+.

#include "../completion.hpp"
#include "../endpoint.hpp"

#include <cerrno>
#include <cstring>
#include <liburing.h>
#include <sys/socket.h>
#include <vector>

namespace thetis::net::detail {

/// Per-operation context stored alongside each SQE.
/// Allocated from a pool to avoid dynamic allocation on the hot path.
struct uring_op {
    completion_cb   cb;
    void*           user_data;
    op_type         type;
    int             fd;
    bool            multishot{false};  // true if this is a multishot recv SQE

    // msghdr + iovec + sockaddr for recvmsg/sendmsg
    struct msghdr   msg;
    struct iovec    iov;
    struct sockaddr_in addr;

    // For send: store destination so we can fill the completion
    endpoint        dest;

    // TCP write: track partial writes (short sends)
    const void*     write_buf{nullptr};
    std::size_t     write_total{0};
    std::size_t     bytes_written{0};

    // Zero-copy send: two CQEs per SQE.
    // 1st CQE (F_MORE): result stored here, callback deferred.
    // 2nd CQE (F_NOTIF): callback fires with stored result, op freed.
    bool            zc_pending_notif{false};
    ssize_t         zc_result{0};
    int             zc_error{0};

    // Timer read buffer (timerfd returns uint64_t expiration count)
    uint64_t        timer_buf{0};

    uring_op*       next{nullptr};  // free-list link
};

class iouring_backend {
public:
    explicit iouring_backend(int max_events)
        : max_events_(max_events)
    {
        struct io_uring_params params{};
        // Use default flags; SQPOLL could be added later for lower latency
        int ret = io_uring_queue_init_params(
            static_cast<unsigned>(max_events * 2), &ring_, &params);
        valid_ = (ret == 0);

        // Pre-allocate op pool
        if (valid_) {
            ops_.resize(static_cast<std::size_t>(max_events * 2));
            for (std::size_t i = 0; i < ops_.size(); ++i) {
                ops_[i].next = free_ops_;
                free_ops_ = &ops_[i];
            }
        }

        // NAPI busy polling (kernel 6.3+, liburing with napi support).
        // Reduces interrupt-to-handler latency on real NICs by ~40-90 us.
        // No effect on loopback. Silently skipped if unsupported.
#ifdef IORING_REGISTER_NAPI
        if (valid_) {
            struct io_uring_napi napi{};
            napi.busy_poll_to = 100;  // microseconds
            io_uring_register_napi(&ring_, &napi);
        }
#endif

        // Set up provided buffer ring (required for multishot recv).
        // Buffer ring is allocated even if multishot is not yet enabled,
        // so enable_multishot_recv() can be called later without re-init.
        if (valid_) {
            // 4x max_events: ensures enough buffers remain available
            // when the buffer queue holds data from a full batch.
            setup_buf_ring(max_events * 4);
        }
    }

    ~iouring_backend() {
        if (buf_ring_) {
            io_uring_free_buf_ring(&ring_, buf_ring_,
                                   static_cast<unsigned>(buf_count_),
                                   kBufGroupId);
        }
        if (valid_) io_uring_queue_exit(&ring_);
    }

    iouring_backend(const iouring_backend&) = delete;
    iouring_backend& operator=(const iouring_backend&) = delete;

    bool valid() const { return valid_; }

    /// Enable or disable multishot recv mode.
    /// Requires buffer ring to be set up successfully (automatic in constructor).
    /// When enabled, submit_recv uses a single persistent SQE per fd.
    void enable_multishot_recv(bool enable = true) {
        multishot_enabled_ = enable && buf_ring_;
    }

    bool multishot_recv_enabled() const { return multishot_enabled_; }

    /// Enable or disable zero-copy send mode.
    /// Uses IORING_OP_SENDMSG_ZC — avoids kernel copy for large payloads.
    /// Produces two CQEs per send: result + notification (buffer release).
    /// Callback fires on notification CQE so buffer is guaranteed free.
    /// Beneficial for payloads >10KB; kernel may copy anyway for small sends.
    /// Requires: Linux 6.0+.
    void enable_zerocopy_send(bool enable = true) {
        zerocopy_send_enabled_ = enable;
    }

    bool zerocopy_send_enabled() const { return zerocopy_send_enabled_; }

    bool add_fd(int fd) {
        // io_uring doesn't need fd registration for basic ops.
        if (multishot_enabled_) {
            alloc_recv_queue(fd);
        }
        return true;
    }

    bool remove_fd(int fd) {
        if (multishot_enabled_) {
            auto* rq = find_recv_queue(fd);
            if (rq) {
                // Drain pending callbacks with ECANCELED
                recv_entry e;
                while (rq->pop(e)) {
                    completion c{};
                    c.user_data = e.user_data;
                    c.type = op_type::recv_from;
                    c.bytes_transferred = -1;
                    c.error = ECANCELED;
                    e.cb(c);
                }
                // Return any buffered (unrequested) data
                buffered_recv br;
                while (rq->pop_buffered(br)) {
                    return_buffer(br.bid);
                }
                rq->multishot_active = false;
                rq->fd = -1;
            }
        }
        return true;
    }

    void submit_recv(int fd, void* buf, std::size_t buf_len,
                     completion_cb cb, void* user_data) {
        if (multishot_enabled_) {
            submit_recv_multishot(fd, buf, buf_len, cb, user_data);
            return;
        }
        submit_recv_singleshot(fd, buf, buf_len, cb, user_data);
    }

    // --- TCP operations ---

    void post_connect_rearm(int /*fd*/) {} // io_uring manages fds internally

    void submit_connect(int fd, const struct sockaddr_in& addr,
                        completion_cb cb, void* user_data) {
        uring_op* op = alloc_op();
        if (!op) {
            completion c{};
            c.user_data = user_data;
            c.type = op_type::connect;
            c.bytes_transferred = -1;
            c.error = ENOMEM;
            cb(c);
            return;
        }

        op->cb = cb;
        op->user_data = user_data;
        op->type = op_type::connect;
        op->fd = fd;
        op->multishot = false;
        op->zc_pending_notif = false;
        op->addr = addr;

        struct io_uring_sqe* sqe = io_uring_get_sqe(&ring_);
        if (!sqe) {
            io_uring_submit(&ring_);
            sqe = io_uring_get_sqe(&ring_);
        }
        if (!sqe) {
            free_op(op);
            completion c{};
            c.user_data = user_data;
            c.type = op_type::connect;
            c.bytes_transferred = -1;
            c.error = EAGAIN;
            cb(c);
            return;
        }

        io_uring_prep_connect(sqe, fd,
                              reinterpret_cast<struct sockaddr*>(&op->addr),
                              sizeof(op->addr));
        io_uring_sqe_set_data(sqe, op);
        ++pending_;
    }

    void submit_read(int fd, void* buf, std::size_t len,
                     completion_cb cb, void* user_data) {
        uring_op* op = alloc_op();
        if (!op) {
            completion c{};
            c.user_data = user_data;
            c.type = op_type::read;
            c.bytes_transferred = -1;
            c.error = ENOMEM;
            cb(c);
            return;
        }

        op->cb = cb;
        op->user_data = user_data;
        op->type = op_type::read;
        op->fd = fd;
        op->multishot = false;
        op->zc_pending_notif = false;

        struct io_uring_sqe* sqe = io_uring_get_sqe(&ring_);
        if (!sqe) {
            io_uring_submit(&ring_);
            sqe = io_uring_get_sqe(&ring_);
        }
        if (!sqe) {
            free_op(op);
            completion c{};
            c.user_data = user_data;
            c.type = op_type::read;
            c.bytes_transferred = -1;
            c.error = EAGAIN;
            cb(c);
            return;
        }

        io_uring_prep_recv(sqe, fd, buf, static_cast<unsigned>(len), 0);
        io_uring_sqe_set_data(sqe, op);
        ++pending_;
    }

    void submit_write(int fd, const void* buf, std::size_t len,
                      completion_cb cb, void* user_data) {
        uring_op* op = alloc_op();
        if (!op) {
            completion c{};
            c.user_data = user_data;
            c.type = op_type::write;
            c.bytes_transferred = -1;
            c.error = ENOMEM;
            cb(c);
            return;
        }

        op->cb = cb;
        op->user_data = user_data;
        op->type = op_type::write;
        op->fd = fd;
        op->multishot = false;
        op->zc_pending_notif = false;
        op->write_buf = buf;
        op->write_total = len;
        op->bytes_written = 0;

        struct io_uring_sqe* sqe = io_uring_get_sqe(&ring_);
        if (!sqe) {
            io_uring_submit(&ring_);
            sqe = io_uring_get_sqe(&ring_);
        }
        if (!sqe) {
            free_op(op);
            completion c{};
            c.user_data = user_data;
            c.type = op_type::write;
            c.bytes_transferred = -1;
            c.error = EAGAIN;
            cb(c);
            return;
        }

        io_uring_prep_send(sqe, fd, buf, static_cast<unsigned>(len), MSG_NOSIGNAL);
        io_uring_sqe_set_data(sqe, op);
        ++pending_;
    }

    void submit_timer(int fd, completion_cb cb, void* user_data) {
        // timerfd on Linux: just a read — when the timer fires,
        // the fd becomes readable and we read a uint64_t.
        uring_op* op = alloc_op();
        if (!op) {
            completion c{};
            c.user_data = user_data;
            c.type = op_type::timer;
            c.bytes_transferred = -1;
            c.error = ENOMEM;
            cb(c);
            return;
        }

        op->cb = cb;
        op->user_data = user_data;
        op->type = op_type::timer;
        op->fd = fd;
        op->multishot = false;
        op->zc_pending_notif = false;

        struct io_uring_sqe* sqe = io_uring_get_sqe(&ring_);
        if (!sqe) {
            io_uring_submit(&ring_);
            sqe = io_uring_get_sqe(&ring_);
        }
        if (!sqe) {
            free_op(op);
            completion c{};
            c.user_data = user_data;
            c.type = op_type::timer;
            c.bytes_transferred = -1;
            c.error = EAGAIN;
            cb(c);
            return;
        }

        // Read timerfd expiration count (uint64_t) into timer_buf
        op->timer_buf = 0;
        io_uring_prep_read(sqe, fd, &op->timer_buf, sizeof(uint64_t), 0);
        io_uring_sqe_set_data(sqe, op);
        ++pending_;
    }

    void submit_send(int fd, const void* buf, std::size_t len,
                     const endpoint& dest, completion_cb cb, void* user_data) {
        uring_op* op = alloc_op();
        if (!op) {
            completion c{};
            c.user_data = user_data;
            c.type = op_type::send_to;
            c.bytes_transferred = -1;
            c.error = ENOMEM;
            cb(c);
            return;
        }

        op->cb = cb;
        op->user_data = user_data;
        op->type = op_type::send_to;
        op->fd = fd;
        op->dest = dest;
        op->multishot = false;
        op->zc_pending_notif = false;

        op->addr = dest.to_sockaddr();
        op->iov.iov_base = const_cast<void*>(buf);
        op->iov.iov_len = len;

        std::memset(&op->msg, 0, sizeof(op->msg));
        op->msg.msg_iov = &op->iov;
        op->msg.msg_iovlen = 1;
        op->msg.msg_name = &op->addr;
        op->msg.msg_namelen = sizeof(op->addr);

        struct io_uring_sqe* sqe = io_uring_get_sqe(&ring_);
        if (!sqe) {
            io_uring_submit(&ring_);
            sqe = io_uring_get_sqe(&ring_);
        }
        if (!sqe) {
            free_op(op);
            completion c{};
            c.user_data = user_data;
            c.type = op_type::send_to;
            c.bytes_transferred = -1;
            c.error = EAGAIN;
            cb(c);
            return;
        }

        if (zerocopy_send_enabled_) {
            io_uring_prep_sendmsg_zc(sqe, fd, &op->msg, 0);
        } else {
            io_uring_prep_sendmsg(sqe, fd, &op->msg, 0);
        }
        io_uring_sqe_set_data(sqe, op);
        ++pending_;
    }

    int flush_sends() {
        if (pending_ > 0) {
            io_uring_submit(&ring_);
        }
        return 0;
    }

    int poll(int timeout_ms) {
        struct __kernel_timespec ts{};
        struct __kernel_timespec* ts_ptr = nullptr;

        if (timeout_ms >= 0) {
            ts.tv_sec = timeout_ms / 1000;
            ts.tv_nsec = (timeout_ms % 1000) * 1000000L;
            ts_ptr = &ts;
        }

        // Submit + wait
        io_uring_submit(&ring_);

        int ret;
        if (timeout_ms == 0) {
            ret = 0;
        } else {
            struct io_uring_cqe* cqe = nullptr;
            ret = io_uring_wait_cqe_timeout(&ring_, &cqe, ts_ptr);
            if (ret < 0 && ret != -ETIME && ret != -EINTR) {
                return -1;
            }
        }

        // Drain all available CQEs
        int dispatched = 0;
        struct io_uring_cqe* cqe;
        unsigned head;

        io_uring_for_each_cqe(&ring_, head, cqe) {
            auto* op = static_cast<uring_op*>(io_uring_cqe_get_data(cqe));
            if (!op) { ++dispatched; continue; }

            if (cqe->flags & IORING_CQE_F_NOTIF) {
                handle_zc_notification(op);
            } else if (op->multishot) {
                handle_multishot_cqe(op, cqe);
            } else {
                handle_singleshot_cqe(op, cqe);
            }
            ++dispatched;
        }

        io_uring_cq_advance(&ring_, static_cast<unsigned>(dispatched));

        (void)ret;
        return dispatched;
    }

    bool has_pending() const { return pending_ > 0; }

private:
    // ─── Per-fd recv queue (must be defined before methods that use it) ──

    struct recv_entry {
        void*           buf;
        std::size_t     buf_len;
        completion_cb   cb;
        void*           user_data;
    };

    // Data received by multishot but not yet consumed by a recv request.
    // The provided buffer stays allocated (not returned to ring) until
    // a submit_recv call dequeues this entry.
    struct buffered_recv {
        int             bid;            // provided buffer ID
        endpoint        remote;         // parsed source endpoint
        uint8_t*        payload;        // pointer into provided buffer
        unsigned int    payload_len;    // payload length
    };

    struct recv_queue {
        int         fd{-1};
        bool        multishot_active{false};
        uring_op*   ms_op{nullptr};

        // Pending recv requests from the user (waiting for data)
        static constexpr int kCap = 512;
        recv_entry  entries[kCap];
        int         head{0};
        int         tail{0};
        int         count{0};

        // Buffered received data (data arrived before recv was submitted).
        // Must be >= typical batch size to avoid drops during send-then-recv patterns.
        static constexpr int kBufQCap = 512;
        buffered_recv buf_q[kBufQCap];
        int         bq_head{0};
        int         bq_tail{0};
        int         bq_count{0};

        bool push(const recv_entry& e) {
            if (count >= kCap) return false;
            entries[tail] = e;
            tail = (tail + 1) % kCap;
            ++count;
            return true;
        }

        bool pop(recv_entry& e) {
            if (count == 0) return false;
            e = entries[head];
            head = (head + 1) % kCap;
            --count;
            return true;
        }

        bool push_buffered(const buffered_recv& b) {
            if (bq_count >= kBufQCap) return false;
            buf_q[bq_tail] = b;
            bq_tail = (bq_tail + 1) % kBufQCap;
            ++bq_count;
            return true;
        }

        bool pop_buffered(buffered_recv& b) {
            if (bq_count == 0) return false;
            b = buf_q[bq_head];
            bq_head = (bq_head + 1) % kBufQCap;
            --bq_count;
            return true;
        }
    };

    static constexpr int kMaxRecvQueues = 8;
    static constexpr int kBufGroupId = 0;
    static constexpr std::size_t kBufSize = 2048;  // header + MTU payload

    // ─── Single-shot recv (default path) ─────────────────────────────

    void submit_recv_singleshot(int fd, void* buf, std::size_t buf_len,
                                completion_cb cb, void* user_data) {
        uring_op* op = alloc_op();
        if (!op) {
            completion c{};
            c.user_data = user_data;
            c.type = op_type::recv_from;
            c.bytes_transferred = -1;
            c.error = ENOMEM;
            cb(c);
            return;
        }

        op->cb = cb;
        op->user_data = user_data;
        op->type = op_type::recv_from;
        op->fd = fd;
        op->multishot = false;

        std::memset(&op->addr, 0, sizeof(op->addr));
        op->iov.iov_base = buf;
        op->iov.iov_len = buf_len;

        std::memset(&op->msg, 0, sizeof(op->msg));
        op->msg.msg_iov = &op->iov;
        op->msg.msg_iovlen = 1;
        op->msg.msg_name = &op->addr;
        op->msg.msg_namelen = sizeof(op->addr);

        struct io_uring_sqe* sqe = io_uring_get_sqe(&ring_);
        if (!sqe) {
            io_uring_submit(&ring_);
            sqe = io_uring_get_sqe(&ring_);
        }
        if (!sqe) {
            free_op(op);
            completion c{};
            c.user_data = user_data;
            c.type = op_type::recv_from;
            c.bytes_transferred = -1;
            c.error = EAGAIN;
            cb(c);
            return;
        }

        io_uring_prep_recvmsg(sqe, fd, &op->msg, 0);
        io_uring_sqe_set_data(sqe, op);
        ++pending_;
    }

    void handle_singleshot_cqe(uring_op* op, struct io_uring_cqe* cqe) {
        // Zero-copy send: first CQE has the result, F_MORE means notification
        // is coming. Store result and defer callback until notification CQE.
        if (zerocopy_send_enabled_ &&
            op->type == op_type::send_to &&
            (cqe->flags & IORING_CQE_F_MORE)) {
            // Store result for notification handler
            op->zc_pending_notif = true;
            if (cqe->res >= 0) {
                op->zc_result = cqe->res;
                op->zc_error = 0;
            } else {
                op->zc_result = -1;
                op->zc_error = -cqe->res;
            }
            // Don't free op or fire callback — wait for F_NOTIF
            return;
        }

        // Handle partial TCP writes: if send returned less than requested,
        // resubmit the remainder rather than reporting a short write.
        if (op->type == op_type::write && cqe->res > 0) {
            op->bytes_written += static_cast<std::size_t>(cqe->res);
            if (op->bytes_written < op->write_total) {
                // Partial write — resubmit remainder
                const auto* p = static_cast<const uint8_t*>(op->write_buf);
                std::size_t remaining = op->write_total - op->bytes_written;
                struct io_uring_sqe* sqe = io_uring_get_sqe(&ring_);
                if (!sqe) {
                    io_uring_submit(&ring_);
                    sqe = io_uring_get_sqe(&ring_);
                }
                if (sqe) {
                    io_uring_prep_send(sqe, op->fd,
                                       p + op->bytes_written,
                                       static_cast<unsigned>(remaining),
                                       MSG_NOSIGNAL);
                    io_uring_sqe_set_data(sqe, op);
                    // Don't free op or decrement pending — reusing
                    return;
                }
                // Couldn't get SQE — report what we wrote so far
            }
        }

        completion c{};
        c.user_data = op->user_data;
        c.type = op->type;

        if (cqe->res >= 0) {
            if (op->type == op_type::write) {
                // Report total bytes written (including prior partial writes)
                c.bytes_transferred = static_cast<ssize_t>(op->bytes_written > 0
                    ? op->bytes_written : static_cast<std::size_t>(cqe->res));
            } else {
                c.bytes_transferred = cqe->res;
            }
            c.error = 0;
            if (op->type == op_type::recv_from) {
                c.remote = endpoint::from_sockaddr(op->addr);
            } else {
                c.remote = op->dest;
            }
        } else {
            c.bytes_transferred = -1;
            c.error = -cqe->res;
        }

        auto cb = op->cb;
        free_op(op);
        --pending_;
        cb(c);
    }

    /// Handle zero-copy send notification CQE.
    /// Buffer is now released by kernel — fire the deferred callback.
    void handle_zc_notification(uring_op* op) {
        completion c{};
        c.user_data = op->user_data;
        c.type = op->type;
        c.bytes_transferred = op->zc_result;
        c.error = op->zc_error;
        if (c.error == 0) {
            c.remote = op->dest;
        }

        auto cb = op->cb;
        free_op(op);
        --pending_;
        cb(c);
    }

    // ─── Multishot recv + provided buffers ───────────────────────────

    void submit_recv_multishot(int fd, void* buf, std::size_t buf_len,
                               completion_cb cb, void* user_data) {
        auto* rq = find_recv_queue(fd);
        if (!rq) {
            // No recv queue allocated — fall back to single-shot
            submit_recv_singleshot(fd, buf, buf_len, cb, user_data);
            return;
        }

        // Check if there's already buffered data to deliver immediately.
        // This handles the case where multishot CQEs arrived before
        // the user submitted recv requests (common in batch send→recv patterns).
        buffered_recv br;
        if (rq->pop_buffered(br)) {
            std::size_t copy_len = (br.payload_len < buf_len)
                                 ? br.payload_len : buf_len;
            std::memcpy(buf, br.payload, copy_len);

            completion c{};
            c.user_data = user_data;
            c.type = op_type::recv_from;
            c.bytes_transferred = static_cast<ssize_t>(copy_len);
            c.error = 0;
            c.remote = br.remote;

            return_buffer(br.bid);
            cb(c);
            return;
        }

        // Enqueue the pending recv request
        recv_entry entry{buf, buf_len, cb, user_data};
        if (!rq->push(entry)) {
            completion c{};
            c.user_data = user_data;
            c.type = op_type::recv_from;
            c.bytes_transferred = -1;
            c.error = ENOMEM;
            cb(c);
            return;
        }

        // If no multishot SQE is active for this fd, submit one
        if (!rq->multishot_active) {
            arm_multishot(rq);
        }
    }

    void arm_multishot(recv_queue* rq) {
        uring_op* op = alloc_op();
        if (!op) return;

        op->cb = nullptr;       // callbacks come from the pending queue
        op->user_data = rq;     // store recv_queue* for CQE handler
        op->type = op_type::recv_from;
        op->fd = rq->fd;
        op->multishot = true;

        // Template msghdr: tells kernel we want sockaddr_in in each CQE.
        // No iovec — buffer comes from provided buffer ring.
        std::memset(&op->msg, 0, sizeof(op->msg));
        op->msg.msg_namelen = sizeof(struct sockaddr_in);

        struct io_uring_sqe* sqe = io_uring_get_sqe(&ring_);
        if (!sqe) {
            io_uring_submit(&ring_);
            sqe = io_uring_get_sqe(&ring_);
        }
        if (!sqe) {
            free_op(op);
            return;
        }

        io_uring_prep_recvmsg_multishot(sqe, rq->fd, &op->msg, 0);
        sqe->flags |= IOSQE_BUFFER_SELECT;
        sqe->buf_group = kBufGroupId;
        io_uring_sqe_set_data(sqe, op);

        rq->multishot_active = true;
        rq->ms_op = op;
        ++pending_;
    }

    void handle_multishot_cqe(uring_op* op, struct io_uring_cqe* cqe) {
        auto* rq = static_cast<recv_queue*>(op->user_data);
        bool more = (cqe->flags & IORING_CQE_F_MORE) != 0;
        bool has_buf = (cqe->flags & IORING_CQE_F_BUFFER) != 0;

        if (cqe->res < 0) {
            // Error — check if multishot terminated
            if (!more) {
                rq->multishot_active = false;
                rq->ms_op = nullptr;
                free_op(op);
                --pending_;
                // Re-arm if there are still pending recvs
                if (rq->count > 0) {
                    arm_multishot(rq);
                }
            }
            return;
        }

        if (!has_buf) {
            // No buffer selected — shouldn't happen for successful multishot
            if (!more) {
                rq->multishot_active = false;
                rq->ms_op = nullptr;
                free_op(op);
                --pending_;
            }
            return;
        }

        // Extract buffer ID and get pointer to kernel-selected buffer
        int bid = static_cast<int>(cqe->flags >> IORING_CQE_BUFFER_SHIFT);
        uint8_t* kbuf = buf_base_ +
                        static_cast<std::size_t>(bid) * kBufSize;
        int kbuf_len = cqe->res;

        // Parse the io_uring_recvmsg_out header from the provided buffer.
        // Layout: [recvmsg_out header][sockaddr][payload]
        auto* out = io_uring_recvmsg_validate(kbuf, kbuf_len, &op->msg);

        if (!out) {
            // Invalid buffer — return it
            return_buffer(bid);
        } else {
            auto* name = static_cast<struct sockaddr_in*>(
                io_uring_recvmsg_name(out));
            auto* payload = static_cast<uint8_t*>(
                io_uring_recvmsg_payload(out, &op->msg));
            unsigned int payload_len = io_uring_recvmsg_payload_length(
                out, kbuf_len, &op->msg);
            endpoint remote = endpoint::from_sockaddr(*name);

            recv_entry e;
            if (rq->pop(e)) {
                // Pending recv available — deliver immediately
                std::size_t copy_len = (payload_len < e.buf_len)
                                     ? payload_len : e.buf_len;
                std::memcpy(e.buf, payload, copy_len);

                completion c{};
                c.user_data = e.user_data;
                c.type = op_type::recv_from;
                c.bytes_transferred = static_cast<ssize_t>(copy_len);
                c.error = 0;
                c.remote = remote;

                // Return buffer before callback
                return_buffer(bid);
                e.cb(c);
            } else {
                // No pending recv — buffer the data for later delivery.
                // The provided buffer stays allocated (not returned to ring)
                // until submit_recv dequeues it.
                buffered_recv br{bid, remote, payload, payload_len};
                if (!rq->push_buffered(br)) {
                    // Buffer queue full — drop packet, return buffer
                    return_buffer(bid);
                }
            }
        }

        // If multishot terminated, free op and re-arm if needed
        if (!more) {
            rq->multishot_active = false;
            rq->ms_op = nullptr;
            free_op(op);
            --pending_;
            if (rq->count > 0) {
                arm_multishot(rq);
            }
        }
    }

    // ─── Buffer ring management ──────────────────────────────────────

    void setup_buf_ring(int count) {
        // Round up to power of 2 (required by io_uring)
        int n = 1;
        while (n < count) n <<= 1;
        buf_count_ = n;
        buf_mask_ = n - 1;

        int ret = 0;
        buf_ring_ = io_uring_setup_buf_ring(
            &ring_, static_cast<unsigned>(buf_count_),
            kBufGroupId, 0, &ret);
        if (!buf_ring_ || ret != 0) {
            buf_ring_ = nullptr;
            return;
        }

        // Contiguous buffer pool
        buf_pool_.resize(static_cast<std::size_t>(buf_count_) * kBufSize);
        buf_base_ = buf_pool_.data();

        // Fill the ring with all buffers
        for (int i = 0; i < buf_count_; ++i) {
            io_uring_buf_ring_add(
                buf_ring_,
                buf_base_ + static_cast<std::size_t>(i) * kBufSize,
                static_cast<unsigned>(kBufSize),
                static_cast<unsigned short>(i),
                buf_mask_, i);
        }
        io_uring_buf_ring_advance(buf_ring_, buf_count_);
    }

    void return_buffer(int bid) {
        io_uring_buf_ring_add(
            buf_ring_,
            buf_base_ + static_cast<std::size_t>(bid) * kBufSize,
            static_cast<unsigned>(kBufSize),
            static_cast<unsigned short>(bid),
            buf_mask_, 0);
        io_uring_buf_ring_advance(buf_ring_, 1);
    }

    // ─── Per-fd recv queue lookup ───────────────────────────────────

    recv_queue* find_recv_queue(int fd) {
        for (int i = 0; i < kMaxRecvQueues; ++i) {
            if (recv_queues_[i].fd == fd) return &recv_queues_[i];
        }
        return nullptr;
    }

    recv_queue* alloc_recv_queue(int fd) {
        auto* existing = find_recv_queue(fd);
        if (existing) return existing;
        for (int i = 0; i < kMaxRecvQueues; ++i) {
            if (recv_queues_[i].fd == -1) {
                recv_queues_[i].fd = fd;
                return &recv_queues_[i];
            }
        }
        return nullptr;
    }

    // ─── Op pool ─────────────────────────────────────────────────────

    uring_op* alloc_op() {
        if (!free_ops_) return nullptr;
        uring_op* op = free_ops_;
        free_ops_ = op->next;
        op->next = nullptr;
        return op;
    }

    void free_op(uring_op* op) {
        op->next = free_ops_;
        free_ops_ = op;
    }

    // ─── Members ─────────────────────────────────────────────────────

    struct io_uring ring_{};
    int max_events_;
    bool valid_{false};
    int pending_{0};

    std::vector<uring_op> ops_;
    uring_op* free_ops_{nullptr};

    // Provided buffer ring (allocated in constructor, used when multishot)
    struct io_uring_buf_ring* buf_ring_{nullptr};
    std::vector<uint8_t> buf_pool_;
    uint8_t* buf_base_{nullptr};
    int buf_count_{0};
    int buf_mask_{0};
    bool multishot_enabled_{false};
    bool zerocopy_send_enabled_{false};

    // Per-fd recv queues (used when multishot enabled)
    recv_queue recv_queues_[kMaxRecvQueues]{};
};

} // namespace thetis::net::detail
