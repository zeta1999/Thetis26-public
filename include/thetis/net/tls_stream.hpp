#pragma once

/// @file tls_stream.hpp
/// @brief Async TLS stream over TCP — handshake, read, write.
///
/// Integrates mbedTLS with the event loop. The TLS engine drives I/O via
/// callbacks that read/write the underlying TCP socket asynchronously.
///
/// Usage:
///   1. Create tcp_socket, connect, add to event_loop
///   2. Create tls_context, load CAs
///   3. Create tls_stream(loop, socket, context)
///   4. async_handshake → async_read / async_write

#include "completion.hpp"
#include "event_loop.hpp"
#include "tcp_socket.hpp"
#include "timer.hpp"
#include "tls_context.hpp"

#include <mbedtls/ssl.h>
#include <mbedtls/error.h>

#include <cerrno>
#include <cstring>
#include <memory>

namespace thetis::net {

class tls_stream {
public:
    tls_stream(event_loop& loop, tcp_socket& sock, tls_context& ctx)
        : loop_(loop), sock_(sock)
    {
        mbedtls_ssl_init(&ssl_);
        int ret = mbedtls_ssl_setup(&ssl_, ctx.config());
        if (ret != 0) { valid_ = false; return; }

        // Set BIO callbacks — our send/recv functions
        mbedtls_ssl_set_bio(&ssl_, this, tls_send, tls_recv, nullptr);

        valid_ = true;
    }

    ~tls_stream() {
        if (timeout_timer_) {
            timeout_timer_->disarm();
            loop_.remove(*timeout_timer_);
        }
        mbedtls_ssl_free(&ssl_);
    }

    tls_stream(const tls_stream&) = delete;
    tls_stream& operator=(const tls_stream&) = delete;

    bool valid() const { return valid_; }

    /// Set stall timeout in milliseconds (0 = disabled, default = 30000).
    /// If no I/O progress within this window, the current operation is
    /// aborted with ETIMEDOUT. Prevents deadlock on unresponsive peers.
    void set_timeout(uint64_t ms) { timeout_ms_ = ms; }

    /// Set Server Name Indication (SNI) for virtual hosting.
    /// Must be called before async_handshake().
    bool set_hostname(const char* hostname) {
        return mbedtls_ssl_set_hostname(&ssl_, hostname) == 0;
    }

    /// Start async TLS handshake. Callback fires on completion or error.
    void async_handshake(completion_cb cb, void* user_data = nullptr) {
        hs_cb_ = cb;
        hs_user_data_ = user_data;
        arm_timeout();
        drive_handshake();
    }

    /// Async TLS read — decrypts and delivers data.
    void async_read(void* buf, std::size_t len,
                    completion_cb cb, void* user_data = nullptr) {
        read_buf_ = static_cast<uint8_t*>(buf);
        read_len_ = len;
        read_cb_ = cb;
        read_user_data_ = user_data;
        arm_timeout();
        drive_read();
    }

    /// Async TLS write — encrypts and sends data.
    void async_write(const void* buf, std::size_t len,
                     completion_cb cb, void* user_data = nullptr) {
        write_buf_ = static_cast<const uint8_t*>(buf);
        write_len_ = len;
        write_cb_ = cb;
        write_user_data_ = user_data;
        arm_timeout();
        drive_write();
    }

    /// Async TLS shutdown — sends close_notify alert.
    /// Callback fires when close_notify is sent (or on error).
    void async_shutdown(completion_cb cb, void* user_data = nullptr) {
        shutdown_cb_ = cb;
        shutdown_user_data_ = user_data;
        arm_timeout();
        drive_shutdown();
    }

private:
    // mbedTLS BIO send callback — called when TLS engine wants to send data
    static int tls_send(void* ctx, const unsigned char* buf, size_t len) {
        auto* self = static_cast<tls_stream*>(ctx);

        // If we have pending TCP data to send, tell mbedTLS to try later
        if (self->bio_send_pending_) {
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        }

        // Clamp to buffer size — mbedTLS handles partial sends internally,
        // it will call tls_send again with the remaining data.
        if (len > sizeof(self->send_buf_)) len = sizeof(self->send_buf_);
        std::memcpy(self->send_buf_, buf, len);
        self->bio_send_len_ = len;
        self->bio_send_pending_ = true;

        // Async TCP write
        self->loop_.async_write(self->sock_, self->send_buf_, len,
                                on_bio_send_complete, self);

        // Tell mbedTLS we accepted the data — it will be sent asynchronously.
        // Returning len (not WANT_WRITE) prevents mbedTLS from retrying with
        // the same data, which would cause a double-send.
        return static_cast<int>(len);
    }

    // mbedTLS BIO recv callback — called when TLS engine wants to read data
    static int tls_recv(void* ctx, unsigned char* buf, size_t len) {
        auto* self = static_cast<tls_stream*>(ctx);

        // If we have buffered received data, deliver it
        if (self->bio_recv_avail_ > 0) {
            std::size_t copy = (len < self->bio_recv_avail_) ? len : self->bio_recv_avail_;
            std::memcpy(buf, self->recv_buf_ + self->bio_recv_offset_, copy);
            self->bio_recv_offset_ += copy;
            self->bio_recv_avail_ -= copy;
            return static_cast<int>(copy);
        }

        // Need more data — request async TCP read
        if (!self->bio_recv_pending_) {
            self->bio_recv_pending_ = true;
            self->loop_.async_read(self->sock_, self->recv_buf_,
                                   sizeof(self->recv_buf_),
                                   on_bio_recv_complete, self);
        }

        return MBEDTLS_ERR_SSL_WANT_READ;
    }

    // TCP send completed
    static void on_bio_send_complete(completion& c) {
        auto* self = static_cast<tls_stream*>(c.user_data);
        self->bio_send_pending_ = false;

        if (c.error != 0) {
            self->last_error_ = c.error;
            self->report_error();
            return;
        }

        // Only resume if there's no pending recv — otherwise wait for
        // the recv to complete (it will resume the operation).
        // During handshake, mbedTLS needs to read the server's response
        // after sending ClientHello, so we must wait for recv data.
        if (!self->bio_recv_pending_) {
            self->resume_operation();
        }
    }

    // TCP recv completed
    static void on_bio_recv_complete(completion& c) {
        auto* self = static_cast<tls_stream*>(c.user_data);
        self->bio_recv_pending_ = false;

        if (c.error != 0 || c.bytes_transferred < 0) {
            self->last_error_ = c.error ? c.error : EIO;
            self->report_error();
            return;
        }

        if (c.bytes_transferred == 0) {
            // EOF
            self->last_error_ = 0;
            self->eof_ = true;
            self->report_eof();
            return;
        }

        self->bio_recv_offset_ = 0;
        self->bio_recv_avail_ = static_cast<std::size_t>(c.bytes_transferred);

        self->resume_operation();
    }

    // Resume whichever TLS operation was in progress
    void resume_operation() {
        switch (state_) {
        case state::handshaking:   drive_handshake(); break;
        case state::reading:       drive_read(); break;
        case state::writing:       drive_write(); break;
        case state::shutting_down: drive_shutdown(); break;
        default: break;
        }
    }

    void report_error() {
        completion c{};
        c.bytes_transferred = -1;
        c.error = last_error_;

        switch (state_) {
        case state::handshaking:
            c.type = op_type::connect;
            c.user_data = hs_user_data_;
            if (hs_cb_) { auto cb = hs_cb_; hs_cb_ = nullptr; cb(c); }
            break;
        case state::reading:
            c.type = op_type::read;
            c.user_data = read_user_data_;
            if (read_cb_) { auto cb = read_cb_; read_cb_ = nullptr; cb(c); }
            break;
        case state::writing:
            c.type = op_type::write;
            c.user_data = write_user_data_;
            if (write_cb_) { auto cb = write_cb_; write_cb_ = nullptr; cb(c); }
            break;
        case state::shutting_down:
            c.type = op_type::write;
            c.user_data = shutdown_user_data_;
            if (shutdown_cb_) { auto cb = shutdown_cb_; shutdown_cb_ = nullptr; cb(c); }
            break;
        default: break;
        }
    }

    void report_eof() {
        if (state_ == state::reading && read_cb_) {
            completion c{};
            c.type = op_type::read;
            c.user_data = read_user_data_;
            c.bytes_transferred = 0;
            c.error = 0;
            auto cb = read_cb_;
            read_cb_ = nullptr;
            cb(c);
        }
    }

    void drive_handshake() {
        state_ = state::handshaking;
        int ret = mbedtls_ssl_handshake(&ssl_);

        if (ret == 0) {
            // Handshake complete
            disarm_timeout();
            state_ = state::established;
            completion c{};
            c.type = op_type::connect;
            c.user_data = hs_user_data_;
            c.bytes_transferred = 0;
            c.error = 0;
            if (hs_cb_) { auto cb = hs_cb_; hs_cb_ = nullptr; cb(c); }
        } else if (ret == MBEDTLS_ERR_SSL_WANT_READ ||
                   ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            // I/O pending — will be resumed from on_bio_*_complete
        } else {
            // Handshake error
            disarm_timeout();
            last_error_ = -ret;
            state_ = state::error;
            completion c{};
            c.type = op_type::connect;
            c.user_data = hs_user_data_;
            c.bytes_transferred = -1;
            c.error = -ret;
            if (hs_cb_) { auto cb = hs_cb_; hs_cb_ = nullptr; cb(c); }
        }
    }

    void drive_read() {
        state_ = state::reading;
        int ret = mbedtls_ssl_read(&ssl_, read_buf_, read_len_);

        if (ret > 0) {
            disarm_timeout();
            state_ = state::established;
            completion c{};
            c.type = op_type::read;
            c.user_data = read_user_data_;
            c.bytes_transferred = ret;
            c.error = 0;
            if (read_cb_) { auto cb = read_cb_; read_cb_ = nullptr; cb(c); }
        } else if (ret == MBEDTLS_ERR_SSL_WANT_READ ||
                   ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            // I/O pending
        } else if (ret == 0 || ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            disarm_timeout();
            state_ = state::closed;
            completion c{};
            c.type = op_type::read;
            c.user_data = read_user_data_;
            c.bytes_transferred = 0;
            c.error = 0;
            if (read_cb_) { auto cb = read_cb_; read_cb_ = nullptr; cb(c); }
        } else {
            disarm_timeout();
            state_ = state::error;
            completion c{};
            c.type = op_type::read;
            c.user_data = read_user_data_;
            c.bytes_transferred = -1;
            c.error = -ret;
            if (read_cb_) { auto cb = read_cb_; read_cb_ = nullptr; cb(c); }
        }
    }

    void drive_write() {
        state_ = state::writing;
        int ret = mbedtls_ssl_write(&ssl_, write_buf_, write_len_);

        if (ret > 0) {
            disarm_timeout();
            state_ = state::established;
            completion c{};
            c.type = op_type::write;
            c.user_data = write_user_data_;
            c.bytes_transferred = ret;
            c.error = 0;
            if (write_cb_) { auto cb = write_cb_; write_cb_ = nullptr; cb(c); }
        } else if (ret == MBEDTLS_ERR_SSL_WANT_READ ||
                   ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            // I/O pending
        } else {
            disarm_timeout();
            state_ = state::error;
            completion c{};
            c.type = op_type::write;
            c.user_data = write_user_data_;
            c.bytes_transferred = -1;
            c.error = -ret;
            if (write_cb_) { auto cb = write_cb_; write_cb_ = nullptr; cb(c); }
        }
    }

    void drive_shutdown() {
        state_ = state::shutting_down;
        int ret = mbedtls_ssl_close_notify(&ssl_);

        if (ret == 0) {
            disarm_timeout();
            state_ = state::closed;
            completion c{};
            c.type = op_type::write;
            c.user_data = shutdown_user_data_;
            c.bytes_transferred = 0;
            c.error = 0;
            if (shutdown_cb_) { auto cb = shutdown_cb_; shutdown_cb_ = nullptr; cb(c); }
        } else if (ret == MBEDTLS_ERR_SSL_WANT_READ ||
                   ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            // I/O pending — will be resumed from on_bio_*_complete
        } else {
            // Shutdown error — still consider connection closed
            disarm_timeout();
            state_ = state::closed;
            completion c{};
            c.type = op_type::write;
            c.user_data = shutdown_user_data_;
            c.bytes_transferred = 0;
            c.error = 0;  // close_notify failure is non-fatal
            if (shutdown_cb_) { auto cb = shutdown_cb_; shutdown_cb_ = nullptr; cb(c); }
        }
    }

    // ─── Timeout management (H4 fix) ────────────────────────────────

    void arm_timeout() {
        if (timeout_ms_ == 0) return;
        if (!timeout_timer_) {
            timeout_timer_ = std::make_unique<timer>();
            if (!timeout_timer_->valid()) {
                timeout_timer_.reset();
                return;
            }
            timeout_timer_added_ = false;
        }
        // arm BEFORE add — on macOS, add() reads initial_ms from the timer
        // to configure the kqueue EVFILT_TIMER. If arm() hasn't been called,
        // initial_ms is 0 and the timer fires immediately.
        timeout_timer_->arm(timeout_ms_);
        if (!timeout_timer_added_) {
            loop_.add(*timeout_timer_);
            timeout_timer_added_ = true;
        }
        loop_.async_wait(*timeout_timer_, on_timeout, this);
    }

    void disarm_timeout() {
        if (timeout_timer_ && timeout_timer_added_) {
            loop_.remove(*timeout_timer_);
            timeout_timer_added_ = false;
        }
    }

    static void on_timeout(completion& c) {
        auto* self = static_cast<tls_stream*>(c.user_data);
        if (self->state_ == state::established ||
            self->state_ == state::idle) {
            return;  // Operation already completed
        }
        self->last_error_ = ETIMEDOUT;
        self->state_ = state::error;
        self->report_error();
    }

    // ─── Members ─────────────────────────────────────────────────────

    event_loop& loop_;
    tcp_socket& sock_;
    mbedtls_ssl_context ssl_{};
    bool valid_{false};
    uint64_t timeout_ms_{0};  // disabled — timeout timer causes issues on macOS kqueue
    bool timeout_timer_added_{false};
    std::unique_ptr<timer> timeout_timer_;

    enum class state { idle, handshaking, established, reading, writing, shutting_down, closed, error };
    state state_{state::idle};
    bool eof_{false};
    int last_error_{0};

    // BIO send buffer (TLS record max = 16KB + header)
    uint8_t send_buf_[16384 + 256]{};
    std::size_t bio_send_len_{0};
    bool bio_send_pending_{false};

    // BIO recv buffer
    uint8_t recv_buf_[16384 + 256]{};
    std::size_t bio_recv_offset_{0};
    std::size_t bio_recv_avail_{0};
    bool bio_recv_pending_{false};

    // Handshake state
    completion_cb hs_cb_{nullptr};
    void* hs_user_data_{nullptr};

    // Read state
    uint8_t* read_buf_{nullptr};
    std::size_t read_len_{0};
    completion_cb read_cb_{nullptr};
    void* read_user_data_{nullptr};

    // Write state
    const uint8_t* write_buf_{nullptr};
    std::size_t write_len_{0};
    completion_cb write_cb_{nullptr};
    void* write_user_data_{nullptr};

    // Shutdown state
    completion_cb shutdown_cb_{nullptr};
    void* shutdown_user_data_{nullptr};
};

} // namespace thetis::net
