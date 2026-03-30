#pragma once

/// @file node.hpp
/// @brief VDF-DB node — ties together VDH chain, state, tx pool, and executor.

#include "executor.hpp"
#include "state_store.hpp"
#include "tx_pool.hpp"
#include "types.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>

namespace vdfdb {

/// Configuration for a VDF-DB node.
struct node_config {
    int      num_accounts       = 10;
    int64_t  initial_balance    = 10000;
    int      max_txs_per_block  = 16;
    int      slot_interval_ms   = 500;
    bool     verbose            = false;
};

/// A VDF-DB node that produces blocks on a timer.
class node {
    node_config    config_;
    state_store    state_;
    tx_pool        pool_;

    Hash32         current_hash_{};
    std::atomic<uint64_t> current_slot_{0};
    std::atomic<bool>     running_{false};

    // Stats
    std::atomic<uint64_t> total_tx_ok_{0};
    std::atomic<uint64_t> total_tx_fail_{0};
    std::atomic<uint64_t> blocks_produced_{0};

public:
    explicit node(node_config cfg = {}) : config_(cfg) {}

    /// Initialize genesis state: create accounts with initial balances.
    void init() {
        for (int i = 0; i < config_.num_accounts; ++i) {
            state_.create_account(i, config_.initial_balance);
        }
        // Genesis hash = SHA3-256("vdf-db-genesis")
        const char* genesis = "vdf-db-genesis";
        thetis::crypto::hash_sha3_256(
            current_hash_.data(),
            reinterpret_cast<const uint8_t*>(genesis),
            14);

        if (config_.verbose) {
            std::printf("[vdf-db] Genesis: %d accounts, %lld balance each\n",
                        config_.num_accounts,
                        static_cast<long long>(config_.initial_balance));
            print_hash("genesis hash", current_hash_);
        }
    }

    /// Submit a transaction to the pool.
    TxId submit(int64_t from, int64_t to, int64_t amount) {
        return pool_.submit({0, from, to, amount});
    }

    /// Produce one block: drain tx pool, execute, advance VDH chain.
    Block produce_block() {
        auto slot = current_slot_.fetch_add(1);
        auto txs = pool_.drain(static_cast<std::size_t>(config_.max_txs_per_block));

        auto result = execute_block(state_, txs, current_hash_, slot);
        current_hash_ = result.state_root;

        total_tx_ok_.fetch_add(result.tx_ok);
        total_tx_fail_.fetch_add(result.tx_fail);
        blocks_produced_.fetch_add(1);

        Block blk{};
        blk.slot       = slot;
        blk.prev_hash  = current_hash_;
        blk.state_root = result.state_root;
        blk.txs        = std::move(txs);
        blk.tx_ok      = result.tx_ok;
        blk.tx_fail    = result.tx_fail;

        if (config_.verbose && (result.tx_ok + result.tx_fail) > 0) {
            std::printf("[vdf-db] Slot %llu: %u ok, %u fail, %zu pending\n",
                        static_cast<unsigned long long>(slot),
                        result.tx_ok, result.tx_fail,
                        pool_.pending_count());
        }

        return blk;
    }

    /// Run the node: produce blocks on a timer until stop() is called.
    void run() {
        running_.store(true);
        while (running_.load()) {
            produce_block();
            std::this_thread::sleep_for(
                std::chrono::milliseconds(config_.slot_interval_ms));
        }
    }

    void stop() { running_.store(false); }
    bool is_running() const { return running_.load(); }

    // ── Accessors ──────────────────────────────────────────────────

    int64_t balance(int64_t account) const { return state_.balance(account); }
    uint64_t slot() const { return current_slot_.load(); }
    uint64_t blocks() const { return blocks_produced_.load(); }
    uint64_t tx_ok() const { return total_tx_ok_.load(); }
    uint64_t tx_fail() const { return total_tx_fail_.load(); }
    const Hash32& current_hash() const { return current_hash_; }
    std::size_t pending() const { return pool_.pending_count(); }

    /// Print account balances.
    void print_balances() const {
        int64_t total = 0;
        for (int i = 0; i < config_.num_accounts; ++i) {
            int64_t bal = state_.balance(i);
            total += bal;
            std::printf("  account[%d] = %lld\n", i, static_cast<long long>(bal));
        }
        std::printf("  total supply = %lld (expected %lld)\n",
                    static_cast<long long>(total),
                    static_cast<long long>(
                        static_cast<int64_t>(config_.num_accounts) * config_.initial_balance));
    }

    void print_stats() const {
        std::printf("[vdf-db] %llu blocks, %llu tx ok, %llu tx fail\n",
                    static_cast<unsigned long long>(blocks()),
                    static_cast<unsigned long long>(tx_ok()),
                    static_cast<unsigned long long>(tx_fail()));
    }

private:
    static void print_hash(const char* label, const Hash32& h) {
        std::printf("[vdf-db] %s: ", label);
        for (int i = 0; i < 8; ++i) std::printf("%02x", h[static_cast<std::size_t>(i)]);
        std::printf("...\n");
    }
};

} // namespace vdfdb
