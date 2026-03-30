#pragma once

/// @file binance.hpp
/// @brief Binance WebSocket connector.
///
/// Connects to wss://stream.binance.com:9443/ws/<stream_name>
/// Supports: depth (order book), trade, ticker streams.
/// Auth: HMAC-SHA-256 for private endpoints (listen key).

#include "exchange.hpp"
#include "thetis/crypto/sha256.hpp"
#include "thetis/crypto/hex.hpp"
#include "thetis/net/ws_client.hpp"

#include <yyjson.h>

#include <chrono>
#include <cstring>
#include <string>
#include <vector>

namespace thetis::cex {

class binance : public exchange {
public:
    binance(thetis::net::event_loop& loop, thetis::net::tls_context& tls_ctx)
        : loop_(loop), tls_ctx_(tls_ctx)
        , ws_(loop, tls_ctx)
    {
        (void)loop_; (void)tls_ctx_;  // stored for future reconnection use
        ws_.on_message(on_ws_message, this);
        ws_.on_state_change(on_ws_state, this);
        ws_.set_auto_reconnect(true);
    }

    const char* name() const override { return "binance"; }

    void subscribe_depth(const char* symbol) override {
        std::string lower = to_lower(symbol);
        subscriptions_.push_back(lower + "@depth20@100ms");
    }

    void subscribe_trades(const char* symbol) override {
        std::string lower = to_lower(symbol);
        subscriptions_.push_back(lower + "@trade");
    }

    void connect() override {
        // Build combined stream URL
        // Port 443 (default for wss://) — port 9443 is often firewalled
        std::string url = "wss://stream.binance.com/stream?streams=";
        for (std::size_t i = 0; i < subscriptions_.size(); ++i) {
            if (i > 0) url += "/";
            url += subscriptions_[i];
        }
        ws_.connect(url.c_str());
    }

    void disconnect() override {
        ws_.close();
    }

    /// Sign a request for private API endpoints.
    /// Returns hex-encoded HMAC-SHA-256 signature.
    static std::string sign_request(const char* secret_key,
                                     const char* query_string) {
        auto hmac = crypto::hmac_sha256(
            secret_key, std::strlen(secret_key),
            query_string, std::strlen(query_string));
        return crypto::hex_encode(hmac.data(), hmac.size());
    }

    /// Get current timestamp in milliseconds (for API requests).
    static uint64_t timestamp_ms() {
        auto now = std::chrono::system_clock::now();
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                now.time_since_epoch()).count());
    }

private:
    static void on_ws_message(const thetis::net::ws_message& msg, void* ud) {
        auto* self = static_cast<binance*>(ud);
        self->handle_message(msg.data, msg.len);
    }

    static void on_ws_state(thetis::net::ws_state state, void*) {
        const char* names[] = {"disconnected", "connecting", "upgrading",
                                "connected", "closing", "error"};
        auto idx = static_cast<int>(state);
        if (idx >= 0 && idx < 6)
            std::fprintf(stderr, "[binance] ws: %s\n", names[idx]);
    }

    void handle_message(const uint8_t* data, std::size_t len) {
        yyjson_doc* doc = yyjson_read(
            reinterpret_cast<const char*>(data), len, 0);
        if (!doc) return;

        yyjson_val* root = yyjson_doc_get_root(doc);

        // Combined stream format: {"stream":"btcusdt@depth20@100ms","data":{...}}
        yyjson_val* stream_val = yyjson_obj_get(root, "stream");
        yyjson_val* data_val = yyjson_obj_get(root, "data");

        if (stream_val && data_val) {
            const char* stream = yyjson_get_str(stream_val);
            if (stream) {
                if (std::strstr(stream, "@depth")) {
                    parse_depth(data_val, stream);
                } else if (std::strstr(stream, "@trade")) {
                    parse_trade(data_val, stream);
                }
            }
        } else {
            // Single stream format (direct connection)
            yyjson_val* event = yyjson_obj_get(root, "e");
            if (event) {
                const char* e = yyjson_get_str(event);
                if (e && std::strcmp(e, "depthUpdate") == 0) {
                    parse_depth_update(root);
                } else if (e && std::strcmp(e, "trade") == 0) {
                    parse_trade_event(root);
                }
            }
        }

        yyjson_doc_free(doc);
    }

    void parse_depth(yyjson_val* data, const char* stream) {
        order_book_update ob{};
        ob.set_exchange("binance");

        // Extract symbol from stream name (e.g., "btcusdt@depth20@100ms")
        std::string s(stream);
        auto at = s.find('@');
        if (at != std::string::npos) {
            std::string sym = s.substr(0, at);
            // Convert to uppercase
            for (auto& c : sym) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            ob.set_symbol(sym.c_str());
        }

        yyjson_val* last_update = yyjson_obj_get(data, "lastUpdateId");
        if (last_update) ob.update_id = yyjson_get_uint(last_update);

        // Parse bids array
        yyjson_val* bids = yyjson_obj_get(data, "bids");
        if (bids && yyjson_is_arr(bids)) {
            std::size_t idx, max;
            yyjson_val* level;
            yyjson_arr_foreach(bids, idx, max, level) {
                if (ob.bid_count >= order_book_update::MAX_DEPTH) break;
                if (yyjson_is_arr(level) && yyjson_arr_size(level) >= 2) {
                    const char* price_str = yyjson_get_str(yyjson_arr_get(level, 0));
                    const char* qty_str = yyjson_get_str(yyjson_arr_get(level, 1));
                    if (price_str && qty_str) {
                        ob.bids[ob.bid_count].price = std::atof(price_str);
                        ob.bids[ob.bid_count].qty = std::atof(qty_str);
                        ob.bid_count++;
                    }
                }
            }
        }

        // Parse asks array
        yyjson_val* asks = yyjson_obj_get(data, "asks");
        if (asks && yyjson_is_arr(asks)) {
            std::size_t idx, max;
            yyjson_val* level;
            yyjson_arr_foreach(asks, idx, max, level) {
                if (ob.ask_count >= order_book_update::MAX_DEPTH) break;
                if (yyjson_is_arr(level) && yyjson_arr_size(level) >= 2) {
                    const char* price_str = yyjson_get_str(yyjson_arr_get(level, 0));
                    const char* qty_str = yyjson_get_str(yyjson_arr_get(level, 1));
                    if (price_str && qty_str) {
                        ob.asks[ob.ask_count].price = std::atof(price_str);
                        ob.asks[ob.ask_count].qty = std::atof(qty_str);
                        ob.ask_count++;
                    }
                }
            }
        }

        // Set BBO
        if (ob.bid_count > 0) {
            ob.best_bid = ob.bids[0].price;
            ob.best_bid_qty = ob.bids[0].qty;
        }
        if (ob.ask_count > 0) {
            ob.best_ask = ob.asks[0].price;
            ob.best_ask_qty = ob.asks[0].qty;
        }

        ob.local_ts_ns = now_ns();
        emit_order_book(ob);
    }

    void parse_depth_update(yyjson_val*) {
        // Incremental depth update — similar to parse_depth
    }

    void parse_trade(yyjson_val* data, const char* stream) {
        trade t{};
        t.set_exchange("binance");

        std::string s(stream);
        auto at = s.find('@');
        if (at != std::string::npos) {
            std::string sym = s.substr(0, at);
            for (auto& c : sym) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            t.set_symbol(sym.c_str());
        }

        yyjson_val* price_val = yyjson_obj_get(data, "p");
        yyjson_val* qty_val = yyjson_obj_get(data, "q");
        yyjson_val* time_val = yyjson_obj_get(data, "T");
        yyjson_val* id_val = yyjson_obj_get(data, "t");
        yyjson_val* buyer_maker = yyjson_obj_get(data, "m");

        const char* ps = price_val ? yyjson_get_str(price_val) : nullptr;
        const char* qs = qty_val ? yyjson_get_str(qty_val) : nullptr;
        if (ps) t.price = std::atof(ps);
        if (qs) t.qty = std::atof(qs);
        if (time_val) t.timestamp_ms = yyjson_get_uint(time_val);
        if (id_val) t.trade_id = yyjson_get_uint(id_val);
        if (buyer_maker) t.is_buyer_maker = yyjson_get_bool(buyer_maker);

        emit_trade(t);
    }

    void parse_trade_event(yyjson_val*) {
        // Single stream trade event
    }

    static std::string to_lower(const char* s) {
        std::string out(s);
        for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return out;
    }

    static uint64_t now_ns() {
        auto now = std::chrono::steady_clock::now();
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                now.time_since_epoch()).count());
    }

    thetis::net::event_loop& loop_;
    thetis::net::tls_context& tls_ctx_;
    thetis::net::ws_client ws_;
    std::vector<std::string> subscriptions_;
};

} // namespace thetis::cex
