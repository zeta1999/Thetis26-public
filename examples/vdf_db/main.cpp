/// @file main.cpp
/// @brief VDF-DB demo — showcases Thetis26's STM composability.
///
/// Usage:
///   vdf_db                  Run with defaults (10 accounts, random transfers)
///   vdf_db --accounts 20    Custom number of accounts
///   vdf_db --txs 100        Number of random transactions to generate
///   vdf_db --slots 10       Number of slots (blocks) to produce
///   vdf_db --verbose        Print per-slot details

#include "node.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>

static std::string get_arg(int argc, char** argv,
                            const std::string& flag,
                            const std::string& default_val) {
    for (int i = 1; i < argc - 1; ++i) {
        if (flag == argv[i]) return argv[i + 1];
    }
    return default_val;
}

static bool has_flag(int argc, char** argv, const std::string& flag) {
    for (int i = 1; i < argc; ++i) {
        if (flag == argv[i]) return true;
    }
    return false;
}

int main(int argc, char** argv) {
    if (has_flag(argc, argv, "--help") || has_flag(argc, argv, "-h")) {
        std::printf(
            "VDF-DB demo — STM composability showcase\n\n"
            "Usage: vdf_db [options]\n"
            "  --accounts N   Number of accounts (default: 10)\n"
            "  --txs N        Number of random transactions (default: 50)\n"
            "  --slots N      Number of blocks to produce (default: 5)\n"
            "  --threads N    Submitter threads (default: 4)\n"
            "  --verbose      Print per-slot details\n"
        );
        return 0;
    }

    int num_accounts = std::atoi(get_arg(argc, argv, "--accounts", "10").c_str());
    int num_txs      = std::atoi(get_arg(argc, argv, "--txs", "50").c_str());
    int num_slots    = std::atoi(get_arg(argc, argv, "--slots", "5").c_str());
    int num_threads  = std::atoi(get_arg(argc, argv, "--threads", "4").c_str());
    bool verbose     = has_flag(argc, argv, "--verbose");

    // ── Setup ────────────────────────────────────────────────────

    vdfdb::node_config cfg{};
    cfg.num_accounts    = num_accounts;
    cfg.initial_balance = 10000;
    cfg.max_txs_per_block = 32;
    cfg.slot_interval_ms  = 0;  // no delay — run as fast as possible
    cfg.verbose           = verbose;

    vdfdb::node node(cfg);
    node.init();

    std::printf("=== VDF-DB Demo ===\n");
    std::printf("Accounts: %d, Transactions: %d, Slots: %d, Threads: %d\n\n",
                num_accounts, num_txs, num_slots, num_threads);

    // ── Submit transactions from multiple threads ────────────────

    auto t0 = std::chrono::steady_clock::now();

    std::vector<std::thread> submitters;
    submitters.reserve(static_cast<std::size_t>(num_threads));
    int txs_per_thread = num_txs / num_threads;

    for (int t = 0; t < num_threads; ++t) {
        submitters.emplace_back([&, t] {
            std::mt19937 rng(static_cast<unsigned>(42 + t));
            std::uniform_int_distribution<int> acct(0, num_accounts - 1);
            std::uniform_int_distribution<int64_t> amt(1, 100);

            for (int i = 0; i < txs_per_thread; ++i) {
                int from = acct(rng);
                int to   = acct(rng);
                while (to == from) to = acct(rng);
                node.submit(from, to, amt(rng));
            }
        });
    }

    for (auto& t : submitters) t.join();

    auto t1 = std::chrono::steady_clock::now();
    auto submit_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    std::printf("Submitted %d txs in %lldms (%d threads)\n", num_txs,
                static_cast<long long>(submit_ms), num_threads);

    // ── Produce blocks ───────────────────────────────────────────

    auto t2 = std::chrono::steady_clock::now();

    for (int s = 0; s < num_slots; ++s) {
        node.produce_block();
    }

    auto t3 = std::chrono::steady_clock::now();
    auto exec_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t3 - t2).count();

    // ── Results ──────────────────────────────────────────────────

    std::printf("\n--- Results ---\n");
    node.print_stats();
    std::printf("Execution: %lldms for %d blocks\n",
                static_cast<long long>(exec_ms), num_slots);

    std::printf("\nAccount balances:\n");
    node.print_balances();

    // VDH chain hash
    std::printf("\nVDH chain hash: ");
    for (int i = 0; i < 32; ++i)
        std::printf("%02x", node.current_hash()[static_cast<std::size_t>(i)]);
    std::printf("\n");

    return 0;
}
