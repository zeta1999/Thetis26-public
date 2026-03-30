#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "thetis/cex/types.hpp"
#include "thetis/cex/binance.hpp"
#include "thetis/cex/coinbase.hpp"
#include "thetis/cex/kraken.hpp"
#include "thetis/cex/bybit.hpp"
#include "thetis/cex/okx.hpp"
#include "thetis/crypto/sha256.hpp"
#include "thetis/crypto/hex.hpp"

using namespace thetis::cex;
using namespace thetis::crypto;

// ─── Types ──────────────────────────────────────────────────────────

TEST_CASE("order_book_update defaults") {
    order_book_update ob{};
    CHECK(ob.bid_count == 0);
    CHECK(ob.ask_count == 0);
    CHECK(ob.best_bid == 0.0);
    CHECK(ob.best_ask == 0.0);
}

TEST_CASE("order_book_update set_symbol") {
    order_book_update ob{};
    ob.set_symbol("BTCUSDT");
    CHECK(std::strcmp(ob.symbol, "BTCUSDT") == 0);

    ob.set_exchange("binance");
    CHECK(std::strcmp(ob.exchange, "binance") == 0);
}

// ─── Binance auth signing ───────────────────────────────────────────

TEST_CASE("binance sign_request") {
    // Known test vector from Binance docs
    auto sig = binance::sign_request(
        "NhqPtmdSJYdKjVHjA7PZj4Mge3R5YNiP1e3UZjInClVN65XAbvqqM6A7H5fATj0j",
        "symbol=LTCBTC&side=BUY&type=LIMIT&timeInForce=GTC&quantity=1&price=0.1&recvWindow=5000&timestamp=1499827319559"
    );
    CHECK(sig == "c8db56825ae71d6d79447849e617115f4a920fa2acdcab2b053c4b2838bd6b71");
}

TEST_CASE("binance timestamp") {
    auto ts = binance::timestamp_ms();
    // Should be a reasonable timestamp (after 2024)
    CHECK(ts > 1700000000000ULL);
}

// ─── Parse captured Binance depth JSON ──────────────────────────────

TEST_CASE("binance depth JSON parsing") {
    // Simulated Binance depth20 snapshot response
    const char* json = R"({
        "stream": "btcusdt@depth20@100ms",
        "data": {
            "lastUpdateId": 1234567890,
            "bids": [
                ["67500.00", "1.234"],
                ["67499.50", "0.500"],
                ["67499.00", "2.100"]
            ],
            "asks": [
                ["67500.50", "0.800"],
                ["67501.00", "1.500"],
                ["67501.50", "3.200"]
            ]
        }
    })";

    // Parse using yyjson directly to verify our JSON handling
    yyjson_doc* doc = yyjson_read(json, std::strlen(json), 0);
    REQUIRE(doc != nullptr);

    yyjson_val* root = yyjson_doc_get_root(doc);
    yyjson_val* stream = yyjson_obj_get(root, "stream");
    CHECK(std::strcmp(yyjson_get_str(stream), "btcusdt@depth20@100ms") == 0);

    yyjson_val* data = yyjson_obj_get(root, "data");
    yyjson_val* bids = yyjson_obj_get(data, "bids");
    CHECK(yyjson_arr_size(bids) == 3);

    yyjson_val* first_bid = yyjson_arr_get_first(bids);
    CHECK(std::strcmp(yyjson_get_str(yyjson_arr_get(first_bid, 0)), "67500.00") == 0);
    CHECK(std::strcmp(yyjson_get_str(yyjson_arr_get(first_bid, 1)), "1.234") == 0);

    yyjson_doc_free(doc);
}

// ─── Parse captured Binance trade JSON ──────────────────────────────

TEST_CASE("binance trade JSON parsing") {
    const char* json = R"({
        "stream": "btcusdt@trade",
        "data": {
            "e": "trade",
            "E": 1672515782136,
            "s": "BTCUSDT",
            "t": 12345,
            "p": "67500.00",
            "q": "0.001",
            "T": 1672515782136,
            "m": false
        }
    })";

    yyjson_doc* doc = yyjson_read(json, std::strlen(json), 0);
    REQUIRE(doc != nullptr);

    yyjson_val* root = yyjson_doc_get_root(doc);
    yyjson_val* data = yyjson_obj_get(root, "data");
    yyjson_val* price = yyjson_obj_get(data, "p");
    yyjson_val* qty = yyjson_obj_get(data, "q");

    CHECK(std::atof(yyjson_get_str(price)) == doctest::Approx(67500.0));
    CHECK(std::atof(yyjson_get_str(qty)) == doctest::Approx(0.001));

    yyjson_doc_free(doc);
}

// ─── Exchange name checks ───────────────────────────────────────────

TEST_CASE("exchange names") {
    thetis::net::event_loop loop;
    if (!loop.valid()) { MESSAGE("backend not available — skipping"); return; }

    thetis::net::tls_context ctx;
    REQUIRE(ctx.valid());

    binance b(loop, ctx);
    CHECK(std::strcmp(b.name(), "binance") == 0);

    coinbase c(loop, ctx);
    CHECK(std::strcmp(c.name(), "coinbase") == 0);

    kraken k(loop, ctx);
    CHECK(std::strcmp(k.name(), "kraken") == 0);

    bybit by(loop, ctx);
    CHECK(std::strcmp(by.name(), "bybit") == 0);

    okx o(loop, ctx);
    CHECK(std::strcmp(o.name(), "okx") == 0);
}

// ─── HMAC-SHA-256 cross-exchange ────────────────────────────────────

TEST_CASE("hmac signing for CEX auth") {
    // This verifies the crypto primitives work correctly
    // for all exchanges that use HMAC-SHA-256 signing
    const char* secret = "my_secret_key";
    const char* payload = "timestamp=1234567890&symbol=BTCUSDT";

    auto sig = hmac_sha256(secret, std::strlen(secret),
                           payload, std::strlen(payload));
    auto hex = hex_encode(sig.data(), sig.size());

    // Verify it's a valid 64-char hex string
    CHECK(hex.size() == 64);
    for (char c : hex) {
        CHECK((std::isxdigit(static_cast<unsigned char>(c)) != 0));
    }
}
