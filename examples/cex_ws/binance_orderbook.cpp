/// @file binance_orderbook.cpp
/// @brief Minimal Binance order book viewer — connects to WSS, prints BBO.
///
/// Usage: ./binance_orderbook [symbol]
///   Default symbol: BTCUSDT
///
/// Requires: internet access, system CA certificates.

#include "thetis/cex/binance.hpp"
#include "thetis/net/event_loop.hpp"
#include "thetis/net/tls_context.hpp"

#include <cinttypes>
#include <cstdio>
#include <csignal>
#include <cstring>

using namespace thetis;

static net::event_loop* g_loop = nullptr;

static void signal_handler(int) {
    if (g_loop) g_loop->stop();
}

static void on_order_book(const cex::order_book_update& ob, void*) {
    std::printf("[%s] %s  bid: %.2f x %.4f  ask: %.2f x %.4f  (id=%" PRIu64 ")\n",
                ob.exchange, ob.symbol,
                ob.best_bid, ob.best_bid_qty,
                ob.best_ask, ob.best_ask_qty,
                ob.update_id);
    std::fflush(stdout);
}


int main(int argc, char* argv[]) {
    const char* symbol = (argc > 1) ? argv[1] : "BTCUSDT";

    std::printf("Connecting to Binance for %s order book...\n", symbol);

    net::event_loop loop;
    if (!loop.valid()) {
        std::fprintf(stderr, "Failed to create event loop\n");
        return 1;
    }
    g_loop = &loop;

    net::tls_context tls_ctx;
    if (!tls_ctx.valid()) {
        std::fprintf(stderr, "Failed to create TLS context\n");
        return 1;
    }

    if (!tls_ctx.load_system_cas()) {
        std::fprintf(stderr, "Warning: could not load system CA certificates\n");
        tls_ctx.set_authmode(MBEDTLS_SSL_VERIFY_OPTIONAL);
    }

    cex::binance exchange(loop, tls_ctx);
    exchange.on_order_book(on_order_book, nullptr);
    exchange.subscribe_depth(symbol);

    exchange.connect();

    // Handle Ctrl+C
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    std::printf("Running event loop (Ctrl+C to stop)...\n");
    loop.run();

    exchange.disconnect();
    std::printf("Disconnected.\n");

    return 0;
}
