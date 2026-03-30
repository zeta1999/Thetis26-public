#pragma once

/// @file exchange.hpp
/// @brief Base interface for CEX connectors.
///
/// Each exchange connector implements this interface:
/// subscribe to symbols, receive callbacks for order book/trade/ticker updates.

#include "types.hpp"
#include "thetis/net/ws_client.hpp"

namespace thetis::cex {

class exchange {
public:
    virtual ~exchange() = default;

    /// Subscribe to order book depth updates for a symbol.
    virtual void subscribe_depth(const char* symbol) = 0;

    /// Subscribe to trade stream for a symbol.
    virtual void subscribe_trades(const char* symbol) = 0;

    /// Connect to the exchange WebSocket.
    virtual void connect() = 0;

    /// Disconnect.
    virtual void disconnect() = 0;

    /// Set handlers.
    void on_order_book(order_book_handler h, void* ud = nullptr) {
        ob_handler_ = h;
        ob_user_data_ = ud;
    }

    void on_trade(trade_handler h, void* ud = nullptr) {
        trade_handler_ = h;
        trade_user_data_ = ud;
    }

    void on_ticker(ticker_handler h, void* ud = nullptr) {
        ticker_handler_ = h;
        ticker_user_data_ = ud;
    }

    /// Get exchange name.
    virtual const char* name() const = 0;

protected:
    void emit_order_book(const order_book_update& ob) {
        if (ob_handler_) ob_handler_(ob, ob_user_data_);
    }

    void emit_trade(const trade& t) {
        if (trade_handler_) trade_handler_(t, trade_user_data_);
    }

    void emit_ticker(const ticker& t) {
        if (ticker_handler_) ticker_handler_(t, ticker_user_data_);
    }

    order_book_handler ob_handler_{nullptr};
    void* ob_user_data_{nullptr};
    trade_handler trade_handler_{nullptr};
    void* trade_user_data_{nullptr};
    ticker_handler ticker_handler_{nullptr};
    void* ticker_user_data_{nullptr};
};

} // namespace thetis::cex
