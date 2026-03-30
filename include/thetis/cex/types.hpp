#pragma once

/// @file types.hpp
/// @brief Market data types for CEX connectors.

#include <cstdint>
#include <cstring>

namespace thetis::cex {

/// Price level in the order book (price + quantity).
struct price_level {
    double price{0.0};
    double qty{0.0};
};

/// Order book snapshot/update.
struct order_book_update {
    char symbol[32]{};          // e.g., "BTCUSDT"
    char exchange[16]{};        // e.g., "binance"
    uint64_t timestamp_ms{0};   // exchange timestamp
    uint64_t local_ts_ns{0};    // local receipt timestamp (nanoseconds)
    uint64_t update_id{0};      // exchange sequence number

    // Best bid/offer (BBO)
    double best_bid{0.0};
    double best_bid_qty{0.0};
    double best_ask{0.0};
    double best_ask_qty{0.0};

    // Depth levels (up to 20)
    static constexpr int MAX_DEPTH = 20;
    price_level bids[MAX_DEPTH]{};
    price_level asks[MAX_DEPTH]{};
    int bid_count{0};
    int ask_count{0};

    void set_symbol(const char* s) {
        std::strncpy(symbol, s, sizeof(symbol) - 1);
        symbol[sizeof(symbol) - 1] = '\0';
    }

    void set_exchange(const char* e) {
        std::strncpy(exchange, e, sizeof(exchange) - 1);
        exchange[sizeof(exchange) - 1] = '\0';
    }
};

/// Trade event.
struct trade {
    char symbol[32]{};
    char exchange[16]{};
    uint64_t timestamp_ms{0};
    uint64_t trade_id{0};
    double price{0.0};
    double qty{0.0};
    bool is_buyer_maker{false};

    void set_symbol(const char* s) {
        std::strncpy(symbol, s, sizeof(symbol) - 1);
        symbol[sizeof(symbol) - 1] = '\0';
    }

    void set_exchange(const char* e) {
        std::strncpy(exchange, e, sizeof(exchange) - 1);
        exchange[sizeof(exchange) - 1] = '\0';
    }
};

/// Ticker (24h stats).
struct ticker {
    char symbol[32]{};
    char exchange[16]{};
    double last_price{0.0};
    double bid{0.0};
    double ask{0.0};
    double volume_24h{0.0};
    double high_24h{0.0};
    double low_24h{0.0};
};

/// Callback types for market data.
using order_book_handler = void(*)(const order_book_update&, void* user_data);
using trade_handler      = void(*)(const trade&, void* user_data);
using ticker_handler     = void(*)(const ticker&, void* user_data);

} // namespace thetis::cex
