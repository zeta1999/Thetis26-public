#pragma once

/// @file state_store.hpp
/// @brief STM-based account state — the composability showcase.
///
/// The entire point of this module: atomic multi-key transfers that
/// are IMPOSSIBLE with lock-free ordered dicts. A single update_tx
/// atomically reads from-account, checks balance, debits, and credits
/// — all or nothing, with automatic rollback on conflict.

#include "thetis/ordered_dict_stm.hpp"
#include "thetis/stm.hpp"

namespace vdfdb {

class state_store {
    thetis::ordered_dict_stm<int64_t, int64_t> accounts_;

public:
    // ── Composable operations (inside an existing transaction) ──────

    /// Create account with initial balance. Returns false if exists.
    bool create_account_tx(int64_t account, int64_t balance) {
        if (accounts_.find_tx(account).has_value()) return false;
        accounts_.insert_tx(account, balance);
        return true;
    }

    /// Read balance within a transaction.
    int64_t balance_tx(int64_t account) const {
        auto v = accounts_.find_tx(account);
        return v.value_or(0);
    }

    /// Atomic transfer: debit from, credit to. Returns true on success.
    /// Fails if from-account doesn't exist or has insufficient funds.
    /// This is the STM composability showcase — impossible with LF/WF.
    bool transfer_tx(int64_t from, int64_t to, int64_t amount) {
        auto from_bal = accounts_.find_tx(from);
        if (!from_bal || *from_bal < amount) return false;

        auto to_bal = accounts_.find_tx(to);
        if (!to_bal) return false;

        accounts_.insert_tx(from, *from_bal - amount);
        accounts_.insert_tx(to, *to_bal + amount);
        return true;
    }

    // ── Standalone operations (each is its own transaction) ─────────

    bool create_account(int64_t account, int64_t balance) {
        return thetis::stm::update_tx<bool>([this, account, balance] {
            return create_account_tx(account, balance);
        });
    }

    int64_t balance(int64_t account) const {
        return thetis::stm::read_tx<int64_t>([this, account] {
            return balance_tx(account);
        });
    }

    bool transfer(int64_t from, int64_t to, int64_t amount) {
        return thetis::stm::update_tx<bool>([this, from, to, amount] {
            return transfer_tx(from, to, amount);
        });
    }

    /// Number of accounts.
    std::size_t num_accounts() const { return accounts_.size(); }
};

} // namespace vdfdb
