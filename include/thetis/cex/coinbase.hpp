#pragma once

/// @file coinbase.hpp
/// @brief Coinbase Advanced Trade WebSocket connector.
///
/// Connects to wss://advanced-trade-ws.coinbase.com
/// Auth: HMAC-SHA-256 (API key + secret + timestamp).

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

class coinbase : public exchange {
public:
    coinbase(thetis::net::event_loop& loop, thetis::net::tls_context& tls_ctx)
        : loop_(loop), tls_ctx_(tls_ctx)
        , ws_(loop, tls_ctx)
    {
        (void)loop_; (void)tls_ctx_;  // stored for future reconnection use
        ws_.on_message(on_ws_message, this);
        ws_.on_state_change(on_ws_state, this);
        ws_.set_auto_reconnect(true);
    }

    const char* name() const override { return "coinbase"; }

    void subscribe_depth(const char* symbol) override {
        symbols_.push_back(symbol);
        channels_.push_back("level2");
    }

    void subscribe_trades(const char* symbol) override {
        symbols_.push_back(symbol);
        channels_.push_back("market_trades");
    }

    void connect() override {
        ws_.connect("wss://advanced-trade-ws.coinbase.com");
    }

    void disconnect() override {
        ws_.close();
    }

    /// Set API credentials for authenticated channels.
    void set_credentials(const char* api_key, const char* secret) {
        api_key_ = api_key;
        secret_ = secret;
    }

private:
    static void on_ws_message(const thetis::net::ws_message& msg, void* ud) {
        auto* self = static_cast<coinbase*>(ud);
        self->handle_message(msg.data, msg.len);
    }

    static void on_ws_state(thetis::net::ws_state state, void* ud) {
        auto* self = static_cast<coinbase*>(ud);
        if (state == thetis::net::ws_state::connected) {
            self->send_subscriptions();
        }
    }

    void send_subscriptions() {
        // Build subscription message
        yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);

        yyjson_mut_obj_add_str(doc, root, "type", "subscribe");

        yyjson_mut_val* product_ids = yyjson_mut_arr(doc);
        for (auto& s : symbols_) {
            yyjson_mut_arr_add_str(doc, product_ids, s.c_str());
        }
        yyjson_mut_obj_add_val(doc, root, "product_ids", product_ids);

        yyjson_mut_val* channel_arr = yyjson_mut_arr(doc);
        for (auto& c : channels_) {
            yyjson_mut_arr_add_str(doc, channel_arr, c.c_str());
        }
        yyjson_mut_obj_add_val(doc, root, "channel", channel_arr);

        const char* json = yyjson_mut_write(doc, 0, nullptr);
        if (json) {
            ws_.send_text(json);
            free(const_cast<char*>(json));
        }
        yyjson_mut_doc_free(doc);
    }

    void handle_message(const uint8_t* data, std::size_t len) {
        yyjson_doc* doc = yyjson_read(
            reinterpret_cast<const char*>(data), len, 0);
        if (!doc) return;

        yyjson_val* root = yyjson_doc_get_root(doc);
        yyjson_val* channel = yyjson_obj_get(root, "channel");

        if (channel) {
            const char* ch = yyjson_get_str(channel);
            if (ch && std::strcmp(ch, "l2_data") == 0) {
                parse_l2(root);
            } else if (ch && std::strcmp(ch, "market_trades") == 0) {
                parse_trades(root);
            }
        }

        yyjson_doc_free(doc);
    }

    void parse_l2(yyjson_val* root) {
        yyjson_val* events = yyjson_obj_get(root, "events");
        if (!events || !yyjson_is_arr(events)) return;

        std::size_t idx, max;
        yyjson_val* event;
        yyjson_arr_foreach(events, idx, max, event) {
            yyjson_val* updates = yyjson_obj_get(event, "updates");
            if (!updates) continue;

            order_book_update ob{};
            ob.set_exchange("coinbase");

            yyjson_val* product_id = yyjson_obj_get(root, "product_id");
            const char* pid = product_id ? yyjson_get_str(product_id) : nullptr;
            if (pid) ob.set_symbol(pid);

            // Parse updates...
            ob.local_ts_ns = now_ns();
            emit_order_book(ob);
        }
    }

    void parse_trades(yyjson_val* root) {
        yyjson_val* trades = yyjson_obj_get(root, "trades");
        if (!trades || !yyjson_is_arr(trades)) return;

        std::size_t idx, max;
        yyjson_val* t_val;
        yyjson_arr_foreach(trades, idx, max, t_val) {
            trade t{};
            t.set_exchange("coinbase");

            yyjson_val* product_id = yyjson_obj_get(t_val, "product_id");
            yyjson_val* price = yyjson_obj_get(t_val, "price");
            yyjson_val* size = yyjson_obj_get(t_val, "size");

            const char* pid_s = product_id ? yyjson_get_str(product_id) : nullptr;
            const char* price_s = price ? yyjson_get_str(price) : nullptr;
            const char* size_s = size ? yyjson_get_str(size) : nullptr;
            if (pid_s) t.set_symbol(pid_s);
            if (price_s) t.price = std::atof(price_s);
            if (size_s) t.qty = std::atof(size_s);

            emit_trade(t);
        }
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
    std::vector<std::string> symbols_;
    std::vector<std::string> channels_;
    std::string api_key_;
    std::string secret_;
};

} // namespace thetis::cex
