#pragma once

/// @file okx.hpp
/// @brief OKX WebSocket v5 connector.
///
/// Connects to wss://ws.okx.com:8443/ws/v5/public
/// Auth: HMAC-SHA-256 + passphrase for private channels.

#include "exchange.hpp"
#include "thetis/crypto/sha256.hpp"
#include "thetis/crypto/base64.hpp"
#include "thetis/net/ws_client.hpp"

#include <yyjson.h>

#include <chrono>
#include <cstring>
#include <string>
#include <vector>

namespace thetis::cex {

class okx : public exchange {
public:
    okx(thetis::net::event_loop& loop, thetis::net::tls_context& tls_ctx)
        : loop_(loop), tls_ctx_(tls_ctx)
        , ws_(loop, tls_ctx)
    {
        (void)loop_; (void)tls_ctx_;  // stored for future reconnection use
        ws_.on_message(on_ws_message, this);
        ws_.on_state_change(on_ws_state, this);
        ws_.set_auto_reconnect(true);
    }

    const char* name() const override { return "okx"; }

    void subscribe_depth(const char* symbol) override {
        depth_inst_ids_.push_back(symbol);
    }

    void subscribe_trades(const char* symbol) override {
        trade_inst_ids_.push_back(symbol);
    }

    void connect() override {
        ws_.connect("wss://ws.okx.com:8443/ws/v5/public");
    }

    void disconnect() override {
        ws_.close();
    }

    void set_credentials(const char* api_key, const char* secret,
                         const char* passphrase) {
        api_key_ = api_key;
        secret_ = secret;
        passphrase_ = passphrase;
    }

private:
    static void on_ws_message(const thetis::net::ws_message& msg, void* ud) {
        auto* self = static_cast<okx*>(ud);
        self->handle_message(msg.data, msg.len);
    }

    static void on_ws_state(thetis::net::ws_state state, void* ud) {
        auto* self = static_cast<okx*>(ud);
        if (state == thetis::net::ws_state::connected) {
            self->send_subscriptions();
        }
    }

    void send_subscriptions() {
        auto send_sub = [this](const char* channel,
                               const std::vector<std::string>& inst_ids) {
            if (inst_ids.empty()) return;

            yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
            yyjson_mut_val* root = yyjson_mut_obj(doc);
            yyjson_mut_doc_set_root(doc, root);

            yyjson_mut_obj_add_str(doc, root, "op", "subscribe");
            yyjson_mut_val* args = yyjson_mut_arr(doc);

            for (auto& inst : inst_ids) {
                yyjson_mut_val* arg = yyjson_mut_obj(doc);
                yyjson_mut_obj_add_str(doc, arg, "channel", channel);
                yyjson_mut_obj_add_str(doc, arg, "instId", inst.c_str());
                yyjson_mut_arr_add_val(args, arg);
            }
            yyjson_mut_obj_add_val(doc, root, "args", args);

            const char* json = yyjson_mut_write(doc, 0, nullptr);
            if (json) {
                ws_.send_text(json);
                free(const_cast<char*>(json));
            }
            yyjson_mut_doc_free(doc);
        };

        send_sub("books5", depth_inst_ids_);
        send_sub("trades", trade_inst_ids_);
    }

    void handle_message(const uint8_t* data, std::size_t len) {
        yyjson_doc* doc = yyjson_read(
            reinterpret_cast<const char*>(data), len, 0);
        if (!doc) return;

        yyjson_val* root = yyjson_doc_get_root(doc);
        yyjson_val* arg = yyjson_obj_get(root, "arg");

        if (arg) {
            yyjson_val* channel = yyjson_obj_get(arg, "channel");
            if (channel) {
                const char* ch = yyjson_get_str(channel);
                if (ch && std::strncmp(ch, "books", 5) == 0) {
                    parse_books(root);
                } else if (ch && std::strcmp(ch, "trades") == 0) {
                    parse_trades(root);
                }
            }
        }

        yyjson_doc_free(doc);
    }

    void parse_books(yyjson_val* root) {
        yyjson_val* data_arr = yyjson_obj_get(root, "data");
        if (!data_arr || !yyjson_is_arr(data_arr)) return;

        yyjson_val* data = yyjson_arr_get_first(data_arr);
        if (!data) return;

        order_book_update ob{};
        ob.set_exchange("okx");

        yyjson_val* arg = yyjson_obj_get(root, "arg");
        if (arg) {
            yyjson_val* inst_id = yyjson_obj_get(arg, "instId");
            const char* iid_s = inst_id ? yyjson_get_str(inst_id) : nullptr;
            if (iid_s) ob.set_symbol(iid_s);
        }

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

    void parse_trades(yyjson_val* root) {
        yyjson_val* data_arr = yyjson_obj_get(root, "data");
        if (!data_arr || !yyjson_is_arr(data_arr)) return;

        std::size_t idx, max;
        yyjson_val* t_val;
        yyjson_arr_foreach(data_arr, idx, max, t_val) {
            trade t{};
            t.set_exchange("okx");

            yyjson_val* inst_id = yyjson_obj_get(t_val, "instId");
            yyjson_val* px = yyjson_obj_get(t_val, "px");
            yyjson_val* sz = yyjson_obj_get(t_val, "sz");
            yyjson_val* side = yyjson_obj_get(t_val, "side");

            const char* iid_s = inst_id ? yyjson_get_str(inst_id) : nullptr;
            const char* px_s = px ? yyjson_get_str(px) : nullptr;
            const char* sz_s = sz ? yyjson_get_str(sz) : nullptr;
            const char* side_s = side ? yyjson_get_str(side) : nullptr;
            if (iid_s) t.set_symbol(iid_s);
            if (px_s) t.price = std::atof(px_s);
            if (sz_s) t.qty = std::atof(sz_s);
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
    std::vector<std::string> depth_inst_ids_;
    std::vector<std::string> trade_inst_ids_;
    std::string api_key_;
    std::string secret_;
    std::string passphrase_;
};

} // namespace thetis::cex
