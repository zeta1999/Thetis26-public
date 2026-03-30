#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "thetis/stm.hpp"

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

using namespace thetis::stm;

// ── retry() basics ──────────────────────────────────────────────────────────

TEST_CASE("stm retry: blocking_tx completes when condition met") {
    tmtype<int64_t> x{42};

    auto val = blocking_tx<int64_t>([&] {
        auto v = x.pload();
        if (v < 100) return v;  // condition met immediately
        retry();
    });
    CHECK(val == 42);
}

TEST_CASE("stm retry: blocking_tx waits then succeeds") {
    tmtype<int64_t> flag{0};
    tmtype<int64_t> payload{0};

    std::atomic<bool> consumer_done{false};

    // Consumer: block until flag is set
    std::thread consumer([&] {
        auto val = blocking_tx<int64_t>([&] {
            if (flag.pload() == 0) retry();
            return payload.pload();
        });
        CHECK(val == 999);
        consumer_done.store(true);
    });

    // Give consumer time to block
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_FALSE(consumer_done.load());

    // Producer: set flag + payload atomically
    update_tx([&] {
        flag.pstore(1);
        payload.pstore(999);
    });

    consumer.join();
    CHECK(consumer_done.load());
}

TEST_CASE("stm retry: retry discards writes before retry point") {
    tmtype<int64_t> a{100};
    tmtype<int64_t> b{0};
    tmtype<int64_t> trigger{0};

    std::atomic<bool> done{false};

    // This transaction writes to b, then retries if trigger==0.
    // The write to b should be discarded on retry.
    std::thread t([&] {
        blocking_tx_void([&] {
            b.pstore(42);  // This write should be discarded if we retry
            if (trigger.pload() == 0) retry();
            a.pstore(200);
        });
        done.store(true);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    // b should still be 0 (retry discards writes)
    auto bval = read_tx<int64_t>([&] { return b.pload(); });
    CHECK(bval == 0);

    // Unblock
    update_tx([&] { trigger.pstore(1); });
    t.join();

    // Now a should be 200, and b should be 42 (from the successful attempt)
    auto aval = read_tx<int64_t>([&] { return a.pload(); });
    bval = read_tx<int64_t>([&] { return b.pload(); });
    CHECK(aval == 200);
    CHECK(bval == 42);
}

// ── Blocking queue ──────────────────────────────────────────────────────────

TEST_CASE("stm retry: blocking queue") {
    // Simple 1-element queue using retry
    tmtype<int64_t> queue_val{0};
    tmtype<int64_t> queue_full{0};

    constexpr int kItems = 10;

    std::thread consumer([&] {
        for (int i = 0; i < kItems; ++i) {
            auto val = blocking_tx<int64_t>([&] {
                if (queue_full.pload() == 0) retry();
                auto v = queue_val.pload();
                queue_full.pstore(0);
                return v;
            });
            CHECK(val == i + 1);
        }
    });

    std::thread producer([&] {
        for (int i = 0; i < kItems; ++i) {
            blocking_tx_void([&] {
                if (queue_full.pload() != 0) retry();
                queue_val.pstore(i + 1);
                queue_full.pstore(1);
            });
        }
    });

    producer.join();
    consumer.join();
}

// ── or_else ─────────────────────────────────────────────────────────────────

TEST_CASE("stm or_else: first alternative succeeds") {
    tmtype<int64_t> a{42};
    tmtype<int64_t> b{99};

    auto val = or_else_tx<int64_t>(
        [&] { return a.pload(); },  // succeeds immediately
        [&] { return b.pload(); }
    );
    CHECK(val == 42);
}

TEST_CASE("stm or_else: first retries, second succeeds") {
    tmtype<int64_t> a{0};
    tmtype<int64_t> b{77};

    auto val = or_else_tx<int64_t>(
        [&] {
            if (a.pload() == 0) retry();
            return a.pload();
        },
        [&] { return b.pload(); }  // fallback
    );
    CHECK(val == 77);
}

TEST_CASE("stm or_else: both retry then first succeeds") {
    tmtype<int64_t> a{0};
    tmtype<int64_t> b{0};

    std::atomic<bool> done{false};

    std::thread t([&] {
        auto val = or_else_tx<int64_t>(
            [&] {
                auto v = a.pload();
                if (v == 0) retry();
                return v;
            },
            [&] {
                auto v = b.pload();
                if (v == 0) retry();
                return v;
            }
        );
        CHECK(val == 42);
        done.store(true);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_FALSE(done.load());

    // Unblock via first alternative
    update_tx([&] { a.pstore(42); });
    t.join();
    CHECK(done.load());
}

TEST_CASE("stm or_else: first retries, second writes, consistent") {
    tmtype<int64_t> cond{0};
    tmtype<int64_t> result_var{0};

    // First alternative retries, second writes to result_var
    or_else_tx<int64_t>(
        [&]() -> int64_t {
            if (cond.pload() == 0) retry();
            return 0;
        },
        [&]() -> int64_t {
            result_var.pstore(123);
            return 123;
        }
    );

    auto val = read_tx<int64_t>([&] { return result_var.pload(); });
    CHECK(val == 123);
}

// ── Composability ───────────────────────────────────────────────────────────

TEST_CASE("stm retry: composable multi-variable transfer") {
    // Two account pairs. Transfer from whichever pair has funds.
    tmtype<int64_t> a1{100};
    tmtype<int64_t> b1{0};
    tmtype<int64_t> a2{0};
    tmtype<int64_t> b2{0};

    // Transfer 50 from a1→b1 (should succeed: a1 has funds)
    or_else_tx<int64_t>(
        [&]() -> int64_t {
            auto va = a1.pload();
            if (va < 50) retry();
            a1.pstore(va - 50);
            b1.pstore(b1.pload() + 50);
            return 1;
        },
        [&]() -> int64_t {
            auto va = a2.pload();
            if (va < 50) retry();
            a2.pstore(va - 50);
            b2.pstore(b2.pload() + 50);
            return 2;
        }
    );

    CHECK(read_tx<int64_t>([&] { return a1.pload(); }) == 50);
    CHECK(read_tx<int64_t>([&] { return b1.pload(); }) == 50);

    // Transfer 50 again — a1 still has funds
    or_else_tx<int64_t>(
        [&]() -> int64_t {
            auto va = a1.pload();
            if (va < 50) retry();
            a1.pstore(va - 50);
            b1.pstore(b1.pload() + 50);
            return 1;
        },
        [&]() -> int64_t {
            auto va = a2.pload();
            if (va < 50) retry();
            a2.pstore(va - 50);
            b2.pstore(b2.pload() + 50);
            return 2;
        }
    );

    CHECK(read_tx<int64_t>([&] { return a1.pload(); }) == 0);
    CHECK(read_tx<int64_t>([&] { return b1.pload(); }) == 100);
}

// ── Concurrent retry ────────────────────────────────────────────────────────

TEST_CASE("stm retry: producer-consumer with blocking_tx") {
    // Simple 1-at-a-time producer/consumer pattern
    tmtype<int64_t> slot{0};
    tmtype<int64_t> has_data{0};  // 0 = empty, 1 = full

    constexpr int kItems = 20;
    int64_t consumed_sum = 0;

    std::thread consumer([&] {
        for (int i = 0; i < kItems; ++i) {
            auto val = blocking_tx<int64_t>([&] {
                if (has_data.pload() == 0) retry();
                auto v = slot.pload();
                has_data.pstore(0);
                return v;
            });
            consumed_sum += val;
        }
    });

    std::thread producer([&] {
        for (int i = 1; i <= kItems; ++i) {
            blocking_tx_void([&, i] {
                if (has_data.pload() != 0) retry();
                slot.pstore(i);
                has_data.pstore(1);
            });
        }
    });

    producer.join();
    consumer.join();

    // Sum of 1..kItems
    int64_t expected = kItems * (kItems + 1) / 2;
    CHECK(consumed_sum == expected);
}
