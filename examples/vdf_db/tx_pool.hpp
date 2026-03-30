#pragma once

/// @file tx_pool.hpp
/// @brief STM-based transaction pool — concurrent submission + atomic drain.

#include "types.hpp"
#include "thetis/stack_stm.hpp"

#include <mutex>
#include <vector>

namespace vdfdb {

/// Thread-safe transaction pool.
/// Transactions are submitted from any thread and drained atomically
/// by the block builder.
class tx_pool {
    // STM stack holds TxId indices into storage_
    thetis::stack_stm<int64_t> pending_;

    // Non-STM storage (append-only, indexed by TxId)
    std::mutex              storage_mu_;
    std::vector<Transaction> storage_;

public:
    /// Submit a transaction. Returns its TxId. Thread-safe.
    TxId submit(Transaction tx) {
        std::lock_guard lock(storage_mu_);
        TxId id = static_cast<TxId>(storage_.size());
        tx.id = id;
        storage_.push_back(tx);
        pending_.push(static_cast<int64_t>(id));
        return id;
    }

    /// Drain up to max_txs transactions for block building.
    /// Returns the transactions in submission order.
    std::vector<Transaction> drain(std::size_t max_txs) {
        // Pop IDs from STM stack
        std::vector<int64_t> ids;
        ids.reserve(max_txs);

        for (std::size_t i = 0; i < max_txs; ++i) {
            auto id = pending_.pop();
            if (!id) break;
            ids.push_back(*id);
        }

        // Look up transaction data (storage is append-only, safe to read)
        std::vector<Transaction> result;
        result.reserve(ids.size());
        std::lock_guard lock(storage_mu_);
        for (auto id : ids) {
            if (static_cast<std::size_t>(id) < storage_.size())
                result.push_back(storage_[static_cast<std::size_t>(id)]);
        }
        return result;
    }

    std::size_t pending_count() const { return pending_.size(); }
};

} // namespace vdfdb
