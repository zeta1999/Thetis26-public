#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "thetis/stm.hpp"

#include <atomic>
#include <thread>
#include <vector>

using namespace thetis::stm;

// ── Single-thread basics ────────────────────────────────────────────────────

TEST_CASE("stm: single-thread read and write") {
    tmtype<int64_t> x{42};

    auto val = read_tx<int64_t>([&] { return x.pload(); });
    CHECK(val == 42);

    update_tx([&] { x.pstore(100); });

    val = read_tx<int64_t>([&] { return x.pload(); });
    CHECK(val == 100);
}

TEST_CASE("stm: read-after-write within transaction") {
    tmtype<int64_t> x{0};

    auto val = update_tx<int64_t>([&] {
        x.pstore(77);
        return x.pload();  // should see our own write
    });
    CHECK(val == 77);
}

TEST_CASE("stm: multiple variables in one transaction") {
    tmtype<int64_t> a{100};
    tmtype<int64_t> b{200};
    tmtype<int64_t> c{300};

    update_tx([&] {
        int64_t sum = a.pload() + b.pload() + c.pload();
        a.pstore(sum);
        b.pstore(0);
        c.pstore(0);
    });

    auto total = read_tx<int64_t>([&] {
        return a.pload() + b.pload() + c.pload();
    });
    CHECK(total == 600);
}

TEST_CASE("stm: transaction return value") {
    tmtype<int64_t> x{42};

    auto result = update_tx<int64_t>([&] {
        auto v = x.pload();
        x.pstore(v * 2);
        return v;
    });
    CHECK(result == 42);
    CHECK(read_tx<int64_t>([&] { return x.pload(); }) == 84);
}

// ── Bank transfer (invariant preservation) ──────────────────────────────────

TEST_CASE("stm: bank transfer preserves total") {
    tmtype<int64_t> account_a{1000};
    tmtype<int64_t> account_b{2000};

    constexpr int kTransfers = 100;

    for (int i = 0; i < kTransfers; ++i) {
        update_tx([&] {
            int64_t a = account_a.pload();
            int64_t b = account_b.pload();
            account_a.pstore(a - 10);
            account_b.pstore(b + 10);
        });
    }

    auto total = read_tx<int64_t>([&] {
        return account_a.pload() + account_b.pload();
    });
    CHECK(total == 3000);
    CHECK(read_tx<int64_t>([&] { return account_a.pload(); }) == 0);
    CHECK(read_tx<int64_t>([&] { return account_b.pload(); }) == 3000);
}

// ── Pointer types ───────────────────────────────────────────────────────────

TEST_CASE("stm: tmtype with pointers") {
    int values[] = {10, 20, 30};
    tmtype<int*> ptr{&values[0]};

    update_tx([&] { ptr.pstore(&values[2]); });

    auto* result = read_tx<int*>([&] { return ptr.pload(); });
    CHECK(*result == 30);
}

// ── Multi-threaded correctness ──────────────────────────────────────────────

TEST_CASE("stm: concurrent counter increment") {
    tmtype<int64_t> counter{0};

    constexpr int kThreads = 4;
    constexpr int kOpsPerThread = 500;

    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < kOpsPerThread; ++i) {
                update_tx([&] {
                    int64_t v = counter.pload();
                    counter.pstore(v + 1);
                });
            }
        });
    }

    for (auto& th : threads) th.join();

    auto final_val = read_tx<int64_t>([&] { return counter.pload(); });
    CHECK(final_val == kThreads * kOpsPerThread);
}

TEST_CASE("stm: concurrent bank transfer") {
    tmtype<int64_t> a{10000};
    tmtype<int64_t> b{10000};

    constexpr int kThreads = 4;
    constexpr int kTransfers = 200;

    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < kTransfers; ++i) {
                if (t % 2 == 0) {
                    // Transfer A → B
                    update_tx([&] {
                        int64_t va = a.pload();
                        int64_t vb = b.pload();
                        a.pstore(va - 1);
                        b.pstore(vb + 1);
                    });
                } else {
                    // Transfer B → A
                    update_tx([&] {
                        int64_t va = a.pload();
                        int64_t vb = b.pload();
                        a.pstore(va + 1);
                        b.pstore(vb - 1);
                    });
                }
            }
        });
    }

    for (auto& th : threads) th.join();

    auto total = read_tx<int64_t>([&] {
        return a.pload() + b.pload();
    });
    CHECK(total == 20000);
}

TEST_CASE("stm: concurrent consistent snapshot") {
    // Multiple variables that should always sum to a constant
    constexpr int kVars = 4;
    tmtype<int64_t> vars[kVars];
    for (int i = 0; i < kVars; ++i) vars[i].isolated_store(static_cast<int64_t>(250));
    // Total = 1000

    constexpr int kThreads = 4;
    constexpr int kOps = 200;
    std::atomic<bool> invariant_violated{false};

    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < kOps; ++i) {
                if (t < 2) {
                    // Writers: move value from one var to another
                    int src = (t * 2 + i) % kVars;
                    int dst = (src + 1) % kVars;
                    update_tx([&, src, dst] {
                        int64_t sv = vars[src].pload();
                        int64_t dv = vars[dst].pload();
                        vars[src].pstore(sv - 1);
                        vars[dst].pstore(dv + 1);
                    });
                } else {
                    // Readers: verify sum invariant
                    auto sum = read_tx<int64_t>([&] {
                        int64_t s = 0;
                        for (int j = 0; j < kVars; ++j)
                            s += vars[j].pload();
                        return s;
                    });
                    if (sum != 1000) invariant_violated.store(true);
                }
            }
        });
    }

    for (auto& th : threads) th.join();
    CHECK_FALSE(invariant_violated.load());
}

// ── Nested transaction (flat nesting) ───────────────────────────────────────

TEST_CASE("stm: nested transaction executes directly") {
    tmtype<int64_t> x{0};

    update_tx([&] {
        x.pstore(1);
        // Nested call — should execute directly (flat nesting)
        update_tx([&] {
            int64_t v = x.pload();
            x.pstore(v + 10);
        });
    });

    auto val = read_tx<int64_t>([&] { return x.pload(); });
    CHECK(val == 11);
}

// ── Stress test ─────────────────────────────────────────────────────────────

TEST_CASE("stm: stress test 8 threads") {
    tmtype<int64_t> counter{0};
    tmtype<int64_t> shadow{0};  // should always equal counter

    constexpr int kThreads = 8;
    constexpr int kOps = 200;

    std::vector<std::thread> threads;
    threads.reserve(kThreads);

    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < kOps; ++i) {
                update_tx([&] {
                    int64_t c = counter.pload();
                    int64_t s = shadow.pload();
                    counter.pstore(c + 1);
                    shadow.pstore(s + 1);
                });
            }
        });
    }

    for (auto& th : threads) th.join();

    auto c = read_tx<int64_t>([&] { return counter.pload(); });
    auto s = read_tx<int64_t>([&] { return shadow.pload(); });
    CHECK(c == kThreads * kOps);
    CHECK(s == kThreads * kOps);
    CHECK(c == s);
}
