/// @file arb_demo.cpp
/// @brief Arbitrage demo — live CEX feeds + central arbitrage detector.
///
/// Architecture:
///   Binance WSS ──→ Feed Node ──UDP multicast──→ Central Node
///   Kraken  WSS ──→ Feed Node ──UDP multicast──→ (detects arb)
///
/// Usage:
///   ./arb_demo all                    # All-in-one (recommended)
///   ./arb_demo all ETHUSDT            # Custom symbol
///   ./arb_demo central               # Run central node only
///   ./arb_demo feed binance [symbol]  # Run single feed node

#include "thetis/cex/binance.hpp"
#include "thetis/cex/kraken.hpp"
#include "thetis/cex/types.hpp"
#include "thetis/net/event_loop.hpp"
#include "thetis/net/tls_context.hpp"
#include "thetis/net/udp_socket.hpp"
#include "thetis/net/endpoint.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <csignal>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <thread>

using namespace thetis;

static std::atomic<bool> g_stop{false};

static void signal_handler(int) {
    g_stop.store(true, std::memory_order_relaxed);
}

// Multicast group for order book distribution
static constexpr const char* MCAST_GROUP = "239.1.1.1";
static constexpr uint16_t MCAST_PORT = 30001;

// ─── Central node: receive order book updates, detect arbitrage ─────

struct exchange_bbo {
    double best_bid{0.0};
    double best_ask{0.0};
};

static std::map<std::string, exchange_bbo> bbo_cache;

static void check_arbitrage(const char* symbol) {
    std::vector<std::pair<std::string, exchange_bbo>> entries;
    for (auto& [key, bbo] : bbo_cache) {
        auto colon = key.find(':');
        if (colon != std::string::npos && key.substr(colon + 1) == symbol) {
            entries.push_back({key.substr(0, colon), bbo});
        }
    }

    for (std::size_t i = 0; i < entries.size(); ++i) {
        for (std::size_t j = i + 1; j < entries.size(); ++j) {
            auto& [ex1, bbo1] = entries[i];
            auto& [ex2, bbo2] = entries[j];

            if (bbo1.best_ask > 0 && bbo2.best_bid > bbo1.best_ask) {
                double spread = bbo2.best_bid - bbo1.best_ask;
                double pct = (spread / bbo1.best_ask) * 100.0;
                std::printf("*** ARB: Buy %s on %s @ %.2f, Sell on %s @ %.2f "
                            "(spread: $%.2f / %.4f%%)\n",
                            symbol, ex1.c_str(), bbo1.best_ask,
                            ex2.c_str(), bbo2.best_bid, spread, pct);
            }
            if (bbo2.best_ask > 0 && bbo1.best_bid > bbo2.best_ask) {
                double spread = bbo1.best_bid - bbo2.best_ask;
                double pct = (spread / bbo2.best_ask) * 100.0;
                std::printf("*** ARB: Buy %s on %s @ %.2f, Sell on %s @ %.2f "
                            "(spread: $%.2f / %.4f%%)\n",
                            symbol, ex2.c_str(), bbo2.best_ask,
                            ex1.c_str(), bbo1.best_bid, spread, pct);
            }
        }
    }
}

static void run_central() {
    std::printf("[central] Listening on %s:%u for order book updates...\n",
                MCAST_GROUP, MCAST_PORT);

    net::event_loop loop;
    net::udp_socket sock;
    sock.set_nonblocking();
    sock.set_reuse_addr();
    sock.set_reuse_port();
    sock.bind(net::endpoint::any(MCAST_PORT));
    auto mcast = net::endpoint::multicast(MCAST_GROUP, MCAST_PORT);
    sock.join_multicast(mcast);
    loop.add(sock);

    static cex::order_book_update recv_ob;
    struct ctx { net::event_loop* loop; net::udp_socket* sock; } c{&loop, &sock};

    static void (*on_recv)(net::completion&) = nullptr;
    on_recv = [](net::completion& comp) {
        auto* x = static_cast<ctx*>(comp.user_data);
        if (comp.error == 0 && comp.bytes_transferred == sizeof(cex::order_book_update)) {
            auto& ob = recv_ob;
            std::printf("[%s] %s  bid: %.2f x %.4f  ask: %.2f x %.4f\n",
                        ob.exchange, ob.symbol,
                        ob.best_bid, ob.best_bid_qty,
                        ob.best_ask, ob.best_ask_qty);
            std::string key = std::string(ob.exchange) + ":" + ob.symbol;
            bbo_cache[key] = {ob.best_bid, ob.best_ask};
            check_arbitrage(ob.symbol);
        }
        x->loop->async_recv_from(*x->sock, &recv_ob, sizeof(recv_ob), on_recv, x);
    };
    loop.async_recv_from(sock, &recv_ob, sizeof(recv_ob), on_recv, &c);

    while (!g_stop.load(std::memory_order_relaxed))
        loop.run_once(100);

    sock.leave_multicast(mcast);
    std::printf("[central] Stopped.\n");
}

// ─── Feed node: live CEX WebSocket → UDP multicast ──────────────────

static void run_feed(const char* exchange_name, const char* symbol) {
    std::printf("[%s] Connecting to live feed for %s...\n", exchange_name, symbol);

    net::event_loop loop;
    net::tls_context tls;
    tls.load_system_cas();

    // Create exchange connector
    std::unique_ptr<cex::exchange> ex;
    if (std::strcmp(exchange_name, "binance") == 0) {
        ex = std::make_unique<cex::binance>(loop, tls);
    } else if (std::strcmp(exchange_name, "kraken") == 0) {
        ex = std::make_unique<cex::kraken>(loop, tls);
    } else {
        std::fprintf(stderr, "Unknown exchange: %s\n", exchange_name);
        return;
    }

    // UDP multicast sender
    net::udp_socket mcast_sock;
    mcast_sock.set_nonblocking();
    mcast_sock.set_multicast_ttl(1);
    mcast_sock.set_multicast_loop(true);
    loop.add(mcast_sock);
    auto dest = net::endpoint::multicast(MCAST_GROUP, MCAST_PORT);

    // On order book update: copy + forward via UDP multicast
    struct feed_ctx {
        net::event_loop* loop;
        net::udp_socket* sock;
        net::endpoint dest;
        int count;
        cex::order_book_update send_buf;  // persistent copy for async send
    } ctx{&loop, &mcast_sock, dest, 0, {}};

    ex->on_order_book([](const cex::order_book_update& ob, void* ud) {
        auto* fc = static_cast<feed_ctx*>(ud);
        // Copy into persistent buffer (ob is a stack temporary)
        fc->send_buf = ob;
        // Normalize symbol: remove '/' for cross-exchange matching
        // (Kraken: "BTC/USDT" → "BTCUSDT")
        char* s = fc->send_buf.symbol;
        char* d = s;
        while (*s) { if (*s != '/') *d++ = *s; s++; }
        *d = '\0';
        fc->loop->async_send_to(*fc->sock, &fc->send_buf, sizeof(fc->send_buf),
                                 fc->dest, [](net::completion&) {}, nullptr);
        fc->loop->flush();
        if (++fc->count % 50 == 1) {
            std::printf("[%s] %s  bid: %.2f  ask: %.2f  (%d updates)\n",
                        ob.exchange, ob.symbol,
                        ob.best_bid, ob.best_ask, fc->count);
        }
    }, &ctx);

    // Map symbol to exchange format
    // Binance: BTCUSDT, Kraken: BTC/USDT
    std::string ex_symbol = symbol;
    if (std::strcmp(exchange_name, "kraken") == 0) {
        // Convert BTCUSDT → BTC/USDT
        std::string s = symbol;
        if (s.size() > 4 && s.substr(s.size() - 4) == "USDT") {
            ex_symbol = s.substr(0, s.size() - 4) + "/USDT";
        } else if (s.size() > 3 && s.substr(s.size() - 3) == "USD") {
            ex_symbol = s.substr(0, s.size() - 3) + "/USD";
        }
    }
    ex->subscribe_depth(ex_symbol.c_str());
    ex->connect();

    while (!g_stop.load(std::memory_order_relaxed))
        loop.run_once(100);

    ex->disconnect();
    std::printf("[%s] Stopped after %d updates.\n", exchange_name, ctx.count);
}

// ─── All-in-one: central + live feeds in threads ─────────────────────

static void run_all(const char* symbol) {
    std::printf("=== Arbitrage Demo — Live Feeds ===\n");
    std::printf("Symbol: %s  |  Exchanges: Binance + Kraken\n", symbol);
    std::printf("Multicast: %s:%u  |  Ctrl+C to stop\n\n", MCAST_GROUP, MCAST_PORT);

    std::thread central(run_central);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    std::thread binance([symbol] { run_feed("binance", symbol); });
    std::thread kraken([symbol] { run_feed("kraken", symbol); });

    // Wait for Ctrl+C
    while (!g_stop.load(std::memory_order_relaxed))
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

    binance.join();
    kraken.join();
    central.join();

    std::printf("\n=== Demo complete ===\n");
}

// ─── Main ───────────────────────────────────────────────────────────

int main(int argc, char* argv[]) {
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    if (argc < 2) {
        std::printf("Usage:\n");
        std::printf("  %s all [symbol]          # Live feeds: Binance + Kraken (default: BTCUSDT)\n", argv[0]);
        std::printf("  %s central               # Run central arbitrage node only\n", argv[0]);
        std::printf("  %s feed <exchange> [sym]  # Run single live feed node\n", argv[0]);
        std::printf("\nExchanges: binance, kraken\n");
        return 1;
    }

    const char* default_symbol = "BTCUSDT";

    if (std::strcmp(argv[1], "all") == 0) {
        const char* sym = argc > 2 ? argv[2] : default_symbol;
        run_all(sym);
    } else if (std::strcmp(argv[1], "central") == 0) {
        run_central();
    } else if (std::strcmp(argv[1], "feed") == 0) {
        if (argc < 3) {
            std::fprintf(stderr, "Feed mode requires exchange name\n");
            return 1;
        }
        const char* sym = argc > 3 ? argv[3] : default_symbol;
        run_feed(argv[2], sym);
    } else {
        std::fprintf(stderr, "Unknown mode: %s\n", argv[1]);
        return 1;
    }

    return 0;
}
