#pragma once

/// @file kraken.hpp
/// @brief Kraken WebSocket v2 connector.
///
/// Connects to wss://ws.kraken.com/v2
/// Public: book, trade streams. Auth: token-based (REST API first).

#include "exchange.hpp"
#include "thetis/net/ws_client.hpp"

#include <yyjson.h>

#include <chrono>
#include <cstring>
#include <string>
#include <vector>

namespace thetis::cex {

class kraken : public exchange {
public:
    kraken(thetis::net::event_loop& loop, thetis::net::tls_context& tls_ctx)
        : loop_(loop), tls_ctx_(tls_ctx)
        , ws_(loop, tls_ctx)
    {
        (void)loop_; (void)tls_ctx_;  // stored for future reconnection use
        ws_.on_message(on_ws_message, this);
        ws_.on_state_change(on_ws_state, this);
        ws_.set_auto_reconnect(true);
    }

    const char* name() const override { return "kraken"; }

    void subscribe_depth(const char* symbol) override {
        depth_symbols_.push_back(symbol);
    }

    void subscribe_trades(const char* symbol) override {
        trade_symbols_.push_back(symbol);
    }

    void connect() override {
        ws_.connect("wss://ws.kraken.com/v2");
    }

    void disconnect() override {
        ws_.close();
    }

private:
    static void on_ws_message(const thetis::net::ws_message& msg, void* ud) {
        auto* self = static_cast<kraken*>(ud);
        self->handle_message(msg.data, msg.len);
    }

    static void on_ws_state(thetis::net::ws_state state, void* ud) {
        auto* self = static_cast<kraken*>(ud);
        if (state == thetis::net::ws_state::connected) {
            self->send_subscriptions();
        }
    }

    void send_subscriptions() {
        // Subscribe to book channel
        for (auto& sym : depth_symbols_) {
            send_subscribe("book", sym.c_str(), 10);
        }
        for (auto& sym : trade_symbols_) {
            send_subscribe("trade", sym.c_str(), 0);
        }
    }

    void send_subscribe(const char* channel, const char* symbol, int depth) {
        yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
        yyjson_mut_val* root = yyjson_mut_obj(doc);
        yyjson_mut_doc_set_root(doc, root);

        yyjson_mut_obj_add_str(doc, root, "method", "subscribe");

        yyjson_mut_val* params = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_str(doc, params, "channel", channel);
        if (depth > 0) {
            yyjson_mut_obj_add_int(doc, params, "depth", depth);
        }

        yyjson_mut_val* sym_arr = yyjson_mut_arr(doc);
        yyjson_mut_arr_add_str(doc, sym_arr, symbol);
        yyjson_mut_obj_add_val(doc, params, "symbol", sym_arr);

        yyjson_mut_obj_add_val(doc, root, "params", params);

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
            if (ch && std::strcmp(ch, "book") == 0) {
                parse_book(root);
            } else if (ch && std::strcmp(ch, "trade") == 0) {
                parse_trade(root);
            }
        }

        yyjson_doc_free(doc);
    }

    void parse_book(yyjson_val* root) {
        yyjson_val* data_arr = yyjson_obj_get(root, "data");
        if (!data_arr || !yyjson_is_arr(data_arr)) return;

        yyjson_val* data = yyjson_arr_get_first(data_arr);
        if (!data) return;

        order_book_update ob{};
        ob.set_exchange("kraken");

        yyjson_val* symbol = yyjson_obj_get(data, "symbol");
        const char* sym_s = symbol ? yyjson_get_str(symbol) : nullptr;
        if (sym_s) ob.set_symbol(sym_s);

        auto parse_levels = [](yyjson_val* arr, price_level* levels, int& count) {
            if (!arr || !yyjson_is_arr(arr)) return;
            std::size_t idx, max;
            yyjson_val* level;
            yyjson_arr_foreach(arr, idx, max, level) {
                if (count >= order_book_update::MAX_DEPTH) break;
                yyjson_val* price = yyjson_obj_get(level, "price");
                yyjson_val* qty = yyjson_obj_get(level, "qty");
                if (price) levels[count].price = yyjson_get_real(price);
                if (qty) levels[count].qty = yyjson_get_real(qty);
                count++;
            }
        };

        parse_levels(yyjson_obj_get(data, "bids"), ob.bids, ob.bid_count);
        parse_levels(yyjson_obj_get(data, "asks"), ob.asks, ob.ask_count);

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

    void parse_trade(yyjson_val* root) {
        yyjson_val* data_arr = yyjson_obj_get(root, "data");
        if (!data_arr || !yyjson_is_arr(data_arr)) return;

        std::size_t idx, max;
        yyjson_val* t_val;
        yyjson_arr_foreach(data_arr, idx, max, t_val) {
            trade t{};
            t.set_exchange("kraken");

            yyjson_val* symbol = yyjson_obj_get(t_val, "symbol");
            yyjson_val* price = yyjson_obj_get(t_val, "price");
            yyjson_val* qty = yyjson_obj_get(t_val, "qty");
            yyjson_val* side = yyjson_obj_get(t_val, "side");

            const char* sym_s = symbol ? yyjson_get_str(symbol) : nullptr;
            if (sym_s) t.set_symbol(sym_s);
            if (price) t.price = yyjson_get_real(price);
            if (qty) t.qty = yyjson_get_real(qty);
            const char* side_s = side ? yyjson_get_str(side) : nullptr;
            if (side_s) t.is_buyer_maker = (std::strcmp(side_s, "sell") == 0);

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
    std::vector<std::string> depth_symbols_;
    std::vector<std::string> trade_symbols_;
};

} // namespace thetis::cex
