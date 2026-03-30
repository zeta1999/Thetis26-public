#pragma once

/// @file ws_client.hpp
/// @brief WebSocket client — full lifecycle: DNS→TCP→TLS→HTTP upgrade→WS.
///
/// Manages connection state, ping/pong, reconnection.
/// Uses event_loop for async I/O, tls_stream for encryption.

#include "completion.hpp"
#include "dns.hpp"
#include "event_loop.hpp"
#include "http_client.hpp"
#include "tcp_socket.hpp"
#include "timer.hpp"
#include "tls_context.hpp"
#include "tls_stream.hpp"
#include "url.hpp"
#include "ws_frame.hpp"

#include <mbedtls/ctr_drbg.h>

#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <climits>

namespace thetis::net {

/// WebSocket connection state.
enum class ws_state : uint8_t {
    disconnected,
    connecting,
    upgrading,
    connected,
    closing,
    error,
};

/// WebSocket message received by the application.
struct ws_message {
    ws_opcode opcode;
    const uint8_t* data;
    std::size_t len;
};

/// Callback types for ws_client.
using ws_message_handler = void(*)(const ws_message&, void* user_data);
using ws_state_handler   = void(*)(ws_state, void* user_data);

class ws_client {
public:
    static constexpr std::size_t MAX_PAYLOAD    = 1 * 1024 * 1024;  // 1 MB
    static constexpr std::size_t FRAGMENT_SIZE  = 32 * 1024;       // 32 KB per fragment
    static constexpr uint64_t DEFAULT_PING_INTERVAL_MS = 30000;  // 30s
    static constexpr uint64_t DEFAULT_PONG_TIMEOUT_MS  = 10000;  // 10s
    static constexpr uint64_t RECONNECT_INITIAL_MS     = 1000;   // 1s
    static constexpr uint64_t RECONNECT_MAX_MS         = 30000;  // 30s

    ws_client(event_loop& loop, tls_context& tls_ctx)
        : loop_(loop), tls_ctx_(tls_ctx)
    {}

    ~ws_client() {
        // Disarm timers before releasing sockets
        if (ping_timer_) { ping_timer_->disarm(); loop_.remove(*ping_timer_); }
        if (pong_timer_) { pong_timer_->disarm(); loop_.remove(*pong_timer_); }
        if (reconnect_timer_) { reconnect_timer_->disarm(); loop_.remove(*reconnect_timer_); }
        tls_.reset();
        sock_.reset();
        state_ = ws_state::disconnected;
    }

    ws_client(const ws_client&) = delete;
    ws_client& operator=(const ws_client&) = delete;

    /// Set message handler (called for each received text/binary message).
    void on_message(ws_message_handler handler, void* user_data = nullptr) {
        msg_handler_ = handler;
        msg_user_data_ = user_data;
    }

    /// Set state change handler (called on connect/disconnect/error).
    void on_state_change(ws_state_handler handler, void* user_data = nullptr) {
        state_handler_ = handler;
        state_user_data_ = user_data;
    }

    /// Enable auto-reconnect with exponential backoff.
    void set_auto_reconnect(bool enable) { reconnect_enabled_ = enable; }

    /// Set ping keepalive interval (0 = disabled).
    void set_ping_interval(uint64_t ms) { ping_interval_ms_ = ms; }

    /// Set pong timeout (connection considered dead if no pong within this).
    void set_pong_timeout(uint64_t ms) { pong_timeout_ms_ = ms; }

    /// Connect to a WebSocket URL (wss:// or ws://).
    void connect(const char* url) {
        url_str_ = url;
        reconnect_delay_ms_ = RECONNECT_INITIAL_MS;
        do_connect(url);
    }

    /// Send a text or binary message. Messages larger than FRAGMENT_SIZE
    /// are automatically split into continuation frames (RFC 6455 §5.4).
    void send(const void* data, std::size_t len, bool binary = false) {
        if (state_ != ws_state::connected || send_pending_) return;
        if (len > MAX_PAYLOAD) return;

        auto opcode = binary ? ws_opcode::binary : ws_opcode::text;

        if (len <= FRAGMENT_SIZE) {
            // Single frame — no fragmentation needed
            send_single_frame(opcode, data, len);
        } else {
            // Fragmented send: store payload, send first fragment
            frag_send_data_ = static_cast<const uint8_t*>(data);
            frag_send_total_ = len;
            frag_send_offset_ = 0;
            frag_send_opcode_ = opcode;
            send_next_fragment();
        }
    }

    /// Send a text message (convenience).
    void send_text(const char* text) {
        send(text, std::strlen(text), false);
    }

    /// Close the WebSocket connection with optional close frame.
    /// Disables auto-reconnect for this close (explicit user close).
    void close(uint16_t code = 1000) {
        reconnect_enabled_ = false;  // User-initiated close: don't reconnect
        if (state_ == ws_state::connected && !send_pending_) {
            set_state(ws_state::closing);

            uint8_t close_payload[2] = {
                static_cast<uint8_t>(code >> 8),
                static_cast<uint8_t>(code & 0xFF)
            };
            uint8_t mask[4];
            generate_random(mask, 4);

            std::size_t n = ws_encode_frame(send_buf_, sizeof(send_buf_),
                                             ws_opcode::close,
                                             close_payload, 2, true, mask);
            if (n > 0) {
                send_pending_ = true;
                if (tls_) {
                    tls_->async_write(send_buf_, n, on_close_sent, this);
                } else {
                    loop_.async_write(*sock_, send_buf_, n, on_close_sent, this);
                }
            }
        }
    }

    ws_state state() const { return state_; }

private:
    void do_connect(const char* url) {
        url_ = parse_url(url);
        if (url_.scheme.empty()) {
            set_state(ws_state::error);
            return;
        }

        set_state(ws_state::connecting);

        // DNS resolve (synchronous — acceptable for startup/reconnect)
        auto ep = resolve(url_.host.c_str(), url_.effective_port());
        if (ep.ip == 0) {
            set_state(ws_state::error);
            return;
        }

        // Create TCP socket
        sock_ = std::make_unique<tcp_socket>();
        if (!sock_->valid()) {
            set_state(ws_state::error);
            return;
        }
        sock_->set_nonblocking();
        sock_->set_nodelay();
        loop_.add(*sock_);

        // Async TCP connect
        loop_.async_connect(*sock_, ep, on_tcp_connected, this);
    }

    // ─── TCP connect callback ────────────────────────────────────

    static void on_tcp_connected(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        if (c.error != 0) {
            self->set_state(ws_state::error);
            return;
        }

        if (self->url_.tls) {
            // Start TLS handshake
            self->tls_ = std::make_unique<tls_stream>(
                self->loop_, *self->sock_, self->tls_ctx_);
            if (!self->tls_->valid()) {
                self->set_state(ws_state::error);
                return;
            }
            self->tls_->set_hostname(self->url_.host.c_str());
            self->tls_->async_handshake(on_tls_handshake, self);
        } else {
            // No TLS — go straight to HTTP upgrade
            self->start_ws_upgrade();
        }
    }

    // ─── TLS handshake callback ──────────────────────────────────

    static void on_tls_handshake(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        if (c.error != 0) {
            self->set_state(ws_state::error);
            return;
        }
        self->start_ws_upgrade();
    }

    // ─── WebSocket HTTP upgrade ──────────────────────────────────

    void start_ws_upgrade() {
        set_state(ws_state::upgrading);

        // Generate random key
        uint8_t random_key[16];
        generate_random(random_key, 16);

        std::string host_header = url_.host;
        if (url_.port != 0) {
            host_header += ":" + std::to_string(url_.port);
        }

        auto [req, key] = build_ws_upgrade_request(
            host_header.c_str(), url_.path.c_str(), random_key);
        ws_key_ = key;

        // Copy request to persistent buffer
        upgrade_req_len_ = req.size();
        if (upgrade_req_len_ > sizeof(send_buf_)) {
            set_state(ws_state::error);
            return;
        }
        std::memcpy(send_buf_, req.c_str(), upgrade_req_len_);

        if (tls_) {
            tls_->async_write(send_buf_, upgrade_req_len_,
                              on_upgrade_sent, this);
        } else {
            loop_.async_write(*sock_, send_buf_, upgrade_req_len_,
                              on_upgrade_sent, this);
        }
    }

    static void on_upgrade_sent(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        if (c.error != 0) {
            self->set_state(ws_state::error);
            return;
        }
        // Read upgrade response
        self->recv_offset_ = 0;
        self->start_recv_upgrade_response();
    }

    void start_recv_upgrade_response() {
        if (tls_) {
            tls_->async_read(recv_buf_ + recv_offset_,
                             sizeof(recv_buf_) - recv_offset_,
                             on_upgrade_response, this);
        } else {
            loop_.async_read(*sock_,
                             recv_buf_ + recv_offset_,
                             sizeof(recv_buf_) - recv_offset_,
                             on_upgrade_response, this);
        }
    }

    static void on_upgrade_response(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        if (c.error != 0 || c.bytes_transferred <= 0) {
            self->set_state(ws_state::error);
            return;
        }

        self->recv_offset_ += static_cast<std::size_t>(c.bytes_transferred);

        // Check if we have complete headers
        if (!has_complete_headers(
                reinterpret_cast<char*>(self->recv_buf_),
                self->recv_offset_)) {
            // Need more data
            self->start_recv_upgrade_response();
            return;
        }

        // Validate the upgrade response
        auto result = validate_ws_upgrade_response(
            reinterpret_cast<char*>(self->recv_buf_),
            self->recv_offset_, self->ws_key_);

        if (!result.success) {
            self->set_state(ws_state::error);
            return;
        }

        // WebSocket connected!
        self->set_state(ws_state::connected);

        // Preserve any trailing data after the HTTP upgrade headers
        // (may contain the first WS frame from the server)
        std::size_t headers_end = result.headers_len;
        if (headers_end < self->recv_offset_) {
            std::size_t trailing = self->recv_offset_ - headers_end;
            std::memmove(self->recv_buf_, self->recv_buf_ + headers_end, trailing);
            self->recv_offset_ = trailing;
        } else {
            self->recv_offset_ = 0;
        }

        // Process any trailing WS data, then continue receiving
        if (self->recv_offset_ > 0) {
            self->process_recv_buffer();
        } else {
            self->start_recv_frame();
        }
    }

    // ─── WebSocket frame receive ─────────────────────────────────

    void start_recv_frame() {
        if (state_ != ws_state::connected) return;

        if (tls_) {
            tls_->async_read(recv_buf_ + recv_offset_,
                             sizeof(recv_buf_) - recv_offset_,
                             on_frame_data, this);
        } else {
            loop_.async_read(*sock_,
                             recv_buf_ + recv_offset_,
                             sizeof(recv_buf_) - recv_offset_,
                             on_frame_data, this);
        }
    }

    static void on_frame_data(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        if (c.error != 0) {
            self->cleanup_connection();
            self->set_state(ws_state::error);
            return;
        }
        if (c.bytes_transferred <= 0) {
            // EOF — server closed connection
            self->cleanup_connection();
            self->set_state(ws_state::disconnected);
            return;
        }

        self->recv_offset_ += static_cast<std::size_t>(c.bytes_transferred);
        self->process_recv_buffer();
    }

    void process_recv_buffer() {
        // Try to parse frames from the buffer
        while (recv_offset_ > 0) {
            ws_frame_header hdr;
            std::size_t header_len = ws_parse_header(recv_buf_, recv_offset_, hdr);
            if (header_len == 0) break;  // Incomplete header

            // H3: Reject oversized payloads
            if (hdr.payload_len > MAX_PAYLOAD) {
                set_state(ws_state::error);
                return;
            }

            // H2: Check for overflow before addition
            if (hdr.payload_len > SIZE_MAX - header_len) {
                set_state(ws_state::error);
                return;
            }

            std::size_t frame_len = header_len + static_cast<std::size_t>(hdr.payload_len);
            if (recv_offset_ < frame_len) break;  // Incomplete payload

            // Extract payload
            uint8_t* payload = recv_buf_ + header_len;
            if (hdr.masked) {
                ws_mask_payload(payload,
                                static_cast<std::size_t>(hdr.payload_len),
                                hdr.mask_key);
            }

            handle_frame(hdr, payload,
                         static_cast<std::size_t>(hdr.payload_len));

            // Shift remaining data
            std::size_t consumed = frame_len;
            if (recv_offset_ > consumed) {
                std::memmove(recv_buf_, recv_buf_ + consumed,
                             recv_offset_ - consumed);
            }
            recv_offset_ -= consumed;
        }

        // Continue receiving
        start_recv_frame();
    }

    void handle_frame(const ws_frame_header& hdr, const uint8_t* payload,
                      std::size_t len) {
        switch (hdr.opcode) {
        case ws_opcode::text:
        case ws_opcode::binary:
            if (hdr.fin) {
                // Complete single-frame message
                if (msg_handler_) {
                    ws_message msg{hdr.opcode, payload, len};
                    msg_handler_(msg, msg_user_data_);
                }
            } else {
                // First fragment of a multi-frame message
                frag_recv_opcode_ = hdr.opcode;
                frag_recv_buf_.assign(payload, payload + len);
            }
            break;

        case ws_opcode::continuation:
            // Continuation fragment
            if (frag_recv_buf_.size() + len > MAX_PAYLOAD) {
                set_state(ws_state::error);
                return;
            }
            frag_recv_buf_.insert(frag_recv_buf_.end(), payload, payload + len);
            if (hdr.fin) {
                // Final fragment — deliver complete message
                if (msg_handler_) {
                    ws_message msg{frag_recv_opcode_,
                                  frag_recv_buf_.data(),
                                  frag_recv_buf_.size()};
                    msg_handler_(msg, msg_user_data_);
                }
                frag_recv_buf_.clear();
            }
            break;

        case ws_opcode::ping:
            // Send pong with same payload
            send_pong(payload, len);
            break;

        case ws_opcode::pong:
            // Pong received — cancel pong timeout
            awaiting_pong_ = false;
            if (pong_timer_) pong_timer_->disarm();
            break;

        case ws_opcode::close:
            set_state(ws_state::disconnected);
            break;

        default:
            break;
        }
    }

    void send_pong(const uint8_t* payload, std::size_t len) {
        if (pong_pending_) return;  // Drop pong if one already in-flight

        uint8_t mask[4];
        generate_random(mask, 4);

        std::size_t n = ws_encode_frame(pong_buf_, sizeof(pong_buf_),
                                         ws_opcode::pong, payload, len,
                                         true, mask);
        if (n > 0) {
            pong_pending_ = true;
            if (tls_) {
                tls_->async_write(pong_buf_, n, on_pong_complete, this);
            } else {
                loop_.async_write(*sock_, pong_buf_, n,
                                  on_pong_complete, this);
            }
        }
    }

    // ─── Send helpers ─────────────────────────────────────────────

    void send_single_frame(ws_opcode opcode, const void* data, std::size_t len) {
        uint8_t mask[4];
        generate_random(mask, 4);

        std::size_t frame_size = ws_frame_size(len, true);
        if (frame_size > sizeof(send_buf_)) return;

        std::size_t n = ws_encode_frame(send_buf_, sizeof(send_buf_),
                                         opcode, data, len, true, mask);
        if (n == 0) return;

        send_pending_ = true;
        if (tls_) {
            tls_->async_write(send_buf_, n, on_send_complete, this);
        } else {
            loop_.async_write(*sock_, send_buf_, n, on_send_complete, this);
        }
    }

    void send_next_fragment() {
        std::size_t remaining = frag_send_total_ - frag_send_offset_;
        std::size_t chunk = (remaining > FRAGMENT_SIZE) ? FRAGMENT_SIZE : remaining;
        bool is_first = (frag_send_offset_ == 0);
        bool is_last = (frag_send_offset_ + chunk >= frag_send_total_);

        ws_opcode op = is_first ? frag_send_opcode_ : ws_opcode::continuation;

        uint8_t mask[4];
        generate_random(mask, 4);

        std::size_t n = ws_encode_frame(send_buf_, sizeof(send_buf_),
                                         op, frag_send_data_ + frag_send_offset_,
                                         chunk, true, mask, is_last);
        if (n == 0) return;

        frag_send_offset_ += chunk;
        send_pending_ = true;

        if (tls_) {
            tls_->async_write(send_buf_, n, on_send_complete, this);
        } else {
            loop_.async_write(*sock_, send_buf_, n, on_send_complete, this);
        }
    }

    // ─── Send/close callbacks ────────────────────────────────────

    static void on_send_complete(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        // Check if more fragments to send
        if (self->frag_send_offset_ > 0 &&
            self->frag_send_offset_ < self->frag_send_total_) {
            self->send_pending_ = false;
            self->send_next_fragment();
        } else {
            self->frag_send_offset_ = 0;
            self->frag_send_total_ = 0;
            self->frag_send_data_ = nullptr;
            self->send_pending_ = false;
        }
    }

    static void on_pong_complete(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        self->pong_pending_ = false;
    }

    static void on_close_sent(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        self->send_pending_ = false;
        // Send TLS close_notify before disconnecting
        if (self->tls_) {
            self->tls_->async_shutdown(on_tls_shutdown_done, self);
        } else {
            self->do_disconnect();
        }
    }

    static void on_tls_shutdown_done(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        self->do_disconnect();
    }

    // ─── State management ────────────────────────────────────────

    void set_state(ws_state new_state) {
        ws_state old_state = state_;
        state_ = new_state;

        if (new_state == ws_state::connected && old_state != ws_state::connected) {
            reconnect_delay_ms_ = RECONNECT_INITIAL_MS;
            start_ping_timer();
        }

        if (new_state != ws_state::connected) {
            stop_ping_timer();
        }

        if (state_handler_) {
            state_handler_(new_state, state_user_data_);
        }

        // Auto-reconnect on unexpected disconnect/error
        if (reconnect_enabled_ &&
            (new_state == ws_state::disconnected || new_state == ws_state::error) &&
            !url_str_.empty()) {
            schedule_reconnect();
        }
    }

    void do_disconnect() {
        set_state(ws_state::disconnected);
    }

    // ─── Ping keepalive ───────────────────────────────────────────

    void start_ping_timer() {
        if (ping_interval_ms_ == 0) return;

        if (!ping_timer_) {
            ping_timer_ = std::make_unique<timer>();
            if (!ping_timer_->valid()) { ping_timer_.reset(); return; }
        }
        // arm BEFORE add — on macOS, add() reads initial_ms from the timer
        // to configure kqueue EVFILT_TIMER. Must be set before registration.
        ping_timer_->arm(ping_interval_ms_, ping_interval_ms_);
        loop_.add(*ping_timer_);
        loop_.async_wait(*ping_timer_, on_ping_timer, this);
    }

    void stop_ping_timer() {
        if (ping_timer_) ping_timer_->disarm();
        if (pong_timer_) pong_timer_->disarm();
        awaiting_pong_ = false;
    }

    static void on_ping_timer(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        if (self->state_ != ws_state::connected) return;

        // Send ping frame
        uint8_t mask[4];
        self->generate_random(mask, 4);

        uint8_t ping_buf[6 + 4];  // opcode+len+mask (no payload)
        std::size_t n = ws_encode_frame(ping_buf, sizeof(ping_buf),
                                         ws_opcode::ping, nullptr, 0,
                                         true, mask);
        if (n > 0 && !self->send_pending_) {
            // Use send_buf_ for the tiny ping frame
            std::memcpy(self->send_buf_, ping_buf, n);
            self->send_pending_ = true;
            if (self->tls_) {
                self->tls_->async_write(self->send_buf_, n,
                                        on_ping_sent, self);
            } else {
                self->loop_.async_write(*self->sock_, self->send_buf_, n,
                                        on_ping_sent, self);
            }
        }

        // Arm pong timeout
        self->awaiting_pong_ = true;
        self->arm_pong_timeout();

        // Re-register for next ping (repeating timer needs re-submit)
        self->loop_.async_wait(*self->ping_timer_, on_ping_timer, self);
    }

    static void on_ping_sent(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        self->send_pending_ = false;
    }

    void arm_pong_timeout() {
        if (pong_timeout_ms_ == 0) return;

        if (!pong_timer_) {
            pong_timer_ = std::make_unique<timer>();
            if (!pong_timer_->valid()) { pong_timer_.reset(); return; }
            loop_.add(*pong_timer_);
        }
        pong_timer_->arm(pong_timeout_ms_);
        loop_.async_wait(*pong_timer_, on_pong_timeout, this);
    }

    static void on_pong_timeout(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        if (!self->awaiting_pong_) return;  // Pong arrived in time
        // Connection is dead — tear down
        self->cleanup_connection();
        self->set_state(ws_state::error);
    }

    // ─── Auto-reconnect ─────────────────────────────────────────

    void schedule_reconnect() {
        if (!reconnect_timer_) {
            reconnect_timer_ = std::make_unique<timer>();
            if (!reconnect_timer_->valid()) { reconnect_timer_.reset(); return; }
            loop_.add(*reconnect_timer_);
        }
        reconnect_timer_->arm(reconnect_delay_ms_);
        loop_.async_wait(*reconnect_timer_, on_reconnect_timer, this);

        // Exponential backoff: 1s → 2s → 4s → ... → 30s
        reconnect_delay_ms_ = (reconnect_delay_ms_ * 2 > RECONNECT_MAX_MS)
                              ? RECONNECT_MAX_MS : reconnect_delay_ms_ * 2;
    }

    static void on_reconnect_timer(completion& c) {
        auto* self = static_cast<ws_client*>(c.user_data);
        if (self->state_ == ws_state::connected ||
            self->state_ == ws_state::connecting ||
            self->state_ == ws_state::upgrading) {
            return;  // Already connecting/connected
        }
        self->cleanup_connection();
        self->do_connect(self->url_str_.c_str());
    }

    void cleanup_connection() {
        stop_ping_timer();
        send_pending_ = false;
        pong_pending_ = false;
        recv_offset_ = 0;
        frag_send_data_ = nullptr;
        frag_send_total_ = 0;
        frag_send_offset_ = 0;
        frag_recv_buf_.clear();
        tls_.reset();
        sock_.reset();
    }

    // ─── Random number generation ────────────────────────────────

    void generate_random(uint8_t* buf, std::size_t len) {
        // Use mbedTLS CTR-DRBG for cryptographically random mask keys
        // (RFC 6455 requires unpredictable masking to prevent cache poisoning)
        int ret = mbedtls_ctr_drbg_random(tls_ctx_.drbg(), buf, len);
        if (ret != 0) {
            // Fallback: zero mask (still valid WS, just not masked well)
            std::memset(buf, 0, len);
        }
    }

    // ─── Members ─────────────────────────────────────────────────

    event_loop& loop_;
    tls_context& tls_ctx_;
    parsed_url url_;
    ws_state state_{ws_state::disconnected};

    std::unique_ptr<tcp_socket> sock_;
    std::unique_ptr<tls_stream> tls_;

    // Handlers
    ws_message_handler msg_handler_{nullptr};
    void* msg_user_data_{nullptr};
    ws_state_handler state_handler_{nullptr};
    void* state_user_data_{nullptr};

    // WebSocket key for handshake validation
    std::string ws_key_;

    // Buffers
    uint8_t send_buf_[65536]{};
    uint8_t pong_buf_[256]{};   // Separate buffer for pong (avoids C1 corruption)
    uint8_t recv_buf_[65536]{};
    std::size_t recv_offset_{0};
    std::size_t upgrade_req_len_{0};
    bool send_pending_{false};
    bool pong_pending_{false};

    // Fragmented send state
    const uint8_t* frag_send_data_{nullptr};
    std::size_t frag_send_total_{0};
    std::size_t frag_send_offset_{0};
    ws_opcode frag_send_opcode_{ws_opcode::text};

    // Fragmented receive reassembly
    std::vector<uint8_t> frag_recv_buf_;
    ws_opcode frag_recv_opcode_{ws_opcode::text};

    // Ping keepalive
    std::unique_ptr<timer> ping_timer_;
    std::unique_ptr<timer> pong_timer_;
    uint64_t ping_interval_ms_{DEFAULT_PING_INTERVAL_MS};
    uint64_t pong_timeout_ms_{DEFAULT_PONG_TIMEOUT_MS};
    bool awaiting_pong_{false};

    // Auto-reconnect
    std::unique_ptr<timer> reconnect_timer_;
    std::string url_str_;
    uint64_t reconnect_delay_ms_{RECONNECT_INITIAL_MS};
    bool reconnect_enabled_{false};
};

} // namespace thetis::net
