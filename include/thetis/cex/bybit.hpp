#pragma once

/// @file bybit.hpp
/// @brief Bybit v5 WebSocket connector.
///
/// Connects to wss://stream.bybit.com/v5/public/spot
/// Auth: HMAC-SHA-256 for private streams.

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

class bybit : public exchange {
public:
    bybit(thetis::net::event_loop& loop, thetis::net::tls_context& tls_ctx)
        : loop_(loop), tls_ctx_(tls_ctx)
        , ws_(loop, tls_ctx)
    {
        (void)loop_; (void)tls_ctx_;  // stored for future reconnection use
        ws_.on_message(on_ws_message, this);
        ws_.on_state_change(on_ws_state, this);
        ws_.set_auto_reconnect(true);
    }

    const char* name() const override { return "bybit"; }

    void subscribe_depth(const char* symbol) override {
        subscriptions_.push_back("orderbook.25." + std::string(symbol));
    }

    void subscribe_trades(const char* symbol) override {
        subscriptions_.push_back("publicTrade." + std::string(symbol));
    }

    void connect() override {
        ws_.connect("wss://stream.bybit.com/v5/public/spot");
    }

    void disconnect() override {
        ws_.close();
    }

private:
    static void on_ws_message(const thetis::net::ws_message& msg, void* ud) {
        auto* self = static_cast<bybit*>(ud);
        self->handle_message(msg.data, msg.len);
    }

    static void on_ws_state(thetis::net::ws_state state, void* ud) {
        auto* self = static_cast<bybit*>(ud);
        if (state == thetis::net::ws_state::connected) {
            self->send_subscriptions();
        }
    }

    void send_subscriptions() {
        yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);

        yyjson_mut_obj_add_str(doc, root, "op", "subscribe");
        yyjson_mut_val* args = yyjson_mut_arr(doc);
        for (auto& s : subscriptions_) {
            yyjson_mut_arr_add_str(doc, args, s.c_str());
        }
        yyjson_mut_obj_add_val(doc, root, "args", args);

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
        yyjson_val* topic = yyjson_obj_get(root, "topic");

        if (topic) {
            const char* t = yyjson_get_str(topic);
            if (t) {
                if (std::strncmp(t, "orderbook.", 10) == 0) {
                    parse_orderbook(root);
                } else if (std::strncmp(t, "publicTrade.", 12) == 0) {
                    parse_trades(root);
                }
            }
        }

        yyjson_doc_free(doc);
    }

    void parse_orderbook(yyjson_val* root) {
        yyjson_val* data = yyjson_obj_get(root, "data");
        if (!data) return;

        order_book_update ob{};
        ob.set_exchange("bybit");

        yyjson_val* symbol = yyjson_obj_get(data, "s");
        const char* sym_s = symbol ? yyjson_get_str(symbol) : nullptr;
        if (sym_s) ob.set_symbol(sym_s);

        yyjson_val* seq = yyjson_obj_get(data, "seq");
        if (seq) ob.update_id = yyjson_get_uint(seq);

        auto parse_levels = [](yyjson_val* arr, price_level* levels, int& count) {
            if (!arr || !yyjson_is_arr(arr)) return;
            std::size_t idx, max;
            yyjson_val* level;
            yyjson_arr_foreach(arr, idx, max, level) {
                if (count >= order_book_update::MAX_DEPTH) break;
                if (yyjson_is_arr(level) && yyjson_arr_size(level) >= 2) {
                    const char* p = yyjson_get_str(yyjson_arr_get(level, 0));
                    const char* q = yyjson_get_str(yyjson_arr_get(level, 1));
                    if (p && q) {
                        levels[count].price = std::atof(p);
                        levels[count].qty = std::atof(q);
                        count++;
                    }
                }
            }
        };

        parse_levels(yyjson_obj_get(data, "b"), ob.bids, ob.bid_count);
        parse_levels(yyjson_obj_get(data, "a"), ob.asks, ob.ask_count);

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

    void parse_trades(yyjson_val* root) {
        yyjson_val* data_arr = yyjson_obj_get(root, "data");
        if (!data_arr || !yyjson_is_arr(data_arr)) return;

        std::size_t idx, max;
        yyjson_val* t_val;
        yyjson_arr_foreach(data_arr, idx, max, t_val) {
            trade t{};
            t.set_exchange("bybit");

            yyjson_val* symbol = yyjson_obj_get(t_val, "s");
            yyjson_val* price = yyjson_obj_get(t_val, "p");
            yyjson_val* qty = yyjson_obj_get(t_val, "v");
            yyjson_val* side = yyjson_obj_get(t_val, "S");

            const char* sym_s = symbol ? yyjson_get_str(symbol) : nullptr;
            const char* price_s = price ? yyjson_get_str(price) : nullptr;
            const char* qty_s = qty ? yyjson_get_str(qty) : nullptr;
            const char* side_s = side ? yyjson_get_str(side) : nullptr;
            if (sym_s) t.set_symbol(sym_s);
            if (price_s) t.price = std::atof(price_s);
            if (qty_s) t.qty = std::atof(qty_s);
            if (side_s) t.is_buyer_maker = (std::strcmp(side_s, "Sell") == 0);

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
    std::vector<std::string> subscriptions_;
};

} // namespace thetis::cex
