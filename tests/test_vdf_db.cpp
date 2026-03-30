#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "vdh.hpp"
#include "state_store.hpp"
#include "tx_pool.hpp"
#include "executor.hpp"
#include "node.hpp"

#include <thread>
#include <vector>

using namespace vdfdb;

// ── VDH chain ───────────────────────────────────────────────────────────────

TEST_CASE("vdf_db: VDH tick is deterministic") {
    Hash32 genesis{};
    Hash32 h1 = vdh_tick(genesis, 0);
    Hash32 h2 = vdh_tick(genesis, 0);
    CHECK(h1 == h2);

    // Different tick index → different hash
    Hash32 h3 = vdh_tick(genesis, 1);
    CHECK(h1 != h3);
}

TEST_CASE("vdf_db: VDH chain is sequential") {
    Hash32 h{};
    Hash32 h_direct = vdh_advance(h, 0, 10);

    // Manual computation must match
    Hash32 h_manual = h;
    for (uint64_t i = 0; i < 10; ++i)
        h_manual = vdh_tick(h_manual, i);
    CHECK(h_direct == h_manual);
}

// ── State store ─────────────────────────────────────────────────────────────

TEST_CASE("vdf_db: state_store create and balance") {
    state_store state;
    CHECK(state.create_account(1, 1000));
    CHECK(state.create_account(2, 2000));
    CHECK_FALSE(state.create_account(1, 999)); // duplicate

    CHECK(state.balance(1) == 1000);
    CHECK(state.balance(2) == 2000);
    CHECK(state.balance(99) == 0); // non-existent
}

TEST_CASE("vdf_db: state_store atomic transfer") {
    state_store state;
    state.create_account(1, 1000);
    state.create_account(2, 500);

    // Successful transfer
    CHECK(state.transfer(1, 2, 300));
    CHECK(state.balance(1) == 700);
    CHECK(state.balance(2) == 800);

    // Insufficient funds
    CHECK_FALSE(state.transfer(1, 2, 9999));
    CHECK(state.balance(1) == 700); // unchanged

    // Non-existent account
    CHECK_FALSE(state.transfer(1, 99, 100));
}

TEST_CASE("vdf_db: state_store total supply conserved under concurrency") {
    state_store state;
    constexpr int kAccounts = 10;
    constexpr int64_t kInitBal = 10000;
    constexpr int64_t kExpectedTotal = kAccounts * kInitBal;

    for (int i = 0; i < kAccounts; ++i)
        state.create_account(i, kInitBal);

    // 4 threads doing random transfers
    constexpr int kThreads = 4;
    constexpr int kOps = 200;

    std::vector<std::thread> threads;
    threads.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&, t] {
            std::mt19937 rng(static_cast<unsigned>(t + 1));
            std::uniform_int_distribution<int> acct(0, kAccounts - 1);
            std::uniform_int_distribution<int64_t> amt(1, 50);
            for (int i = 0; i < kOps; ++i) {
                int from = acct(rng);
                int to = acct(rng);
                if (from != to)
                    state.transfer(from, to, amt(rng));
            }
        });
    }
    for (auto& t : threads) t.join();

    // Total supply must be conserved
    int64_t total = 0;
    for (int i = 0; i < kAccounts; ++i)
        total += state.balance(i);
    CHECK(total == kExpectedTotal);
}

// ── Transaction pool ────────────────────────────────────────────────────────

TEST_CASE("vdf_db: tx_pool submit and drain") {
    tx_pool pool;

    pool.submit({0, 1, 2, 100});
    pool.submit({0, 3, 4, 200});
    pool.submit({0, 5, 6, 300});

    auto txs = pool.drain(2);
    CHECK(txs.size() == 2);

    auto rest = pool.drain(10);
    CHECK(rest.size() == 1);

    auto empty = pool.drain(10);
    CHECK(empty.empty());
}

// ── Executor ────────────────────────────────────────────────────────────────

TEST_CASE("vdf_db: execute_block processes transactions") {
    state_store state;
    state.create_account(1, 1000);
    state.create_account(2, 1000);

    std::vector<Transaction> txs = {
        {0, 1, 2, 300},
        {1, 2, 1, 200},
        {2, 1, 2, 9999},  // should fail: insufficient
    };

    Hash32 genesis{};
    auto result = execute_block(state, txs, genesis, 0);

    CHECK(result.tx_ok == 2);
    CHECK(result.tx_fail == 1);
    CHECK(state.balance(1) == 900);  // -300 +200
    CHECK(state.balance(2) == 1100); // +300 -200
}

// ── Node integration ────────────────────────────────────────────────────────

TEST_CASE("vdf_db: node produces blocks with conserved supply") {
    node_config cfg{};
    cfg.num_accounts = 5;
    cfg.initial_balance = 5000;
    cfg.slot_interval_ms = 0;

    node n(cfg);
    n.init();

    // Submit transactions
    for (int i = 0; i < 20; ++i) {
        n.submit(i % 5, (i + 1) % 5, 10 + i);
    }

    // Produce blocks
    for (int s = 0; s < 3; ++s) {
        n.produce_block();
    }

    // Verify supply conservation
    int64_t total = 0;
    for (int i = 0; i < 5; ++i)
        total += n.balance(i);
    CHECK(total == 25000); // 5 * 5000

    CHECK(n.blocks() == 3);
    CHECK(n.tx_ok() + n.tx_fail() > 0);
}
