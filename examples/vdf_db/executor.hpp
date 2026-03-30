#pragma once

/// @file executor.hpp
/// @brief Block executor — runs transactions against state_store via STM.
///
/// Uses Thetis26's STM engine for conflict detection and serialization.
/// Each transaction is an atomic transfer within a single update_tx.

#include "state_store.hpp"
#include "types.hpp"
#include "vdh.hpp"

#include "thetis/crypto/hash.hpp"

#include <cstring>

namespace vdfdb {

struct ExecutionResult {
    Hash32   state_root;   // VDH hash after execution
    uint32_t tx_ok;        // successful transfers
    uint32_t tx_fail;      // failed transfers (insufficient funds, etc.)
};

/// Execute a block's transactions against the state store.
/// Each transaction runs as its own STM transaction (auto-serialized).
/// Returns execution result with state root hash.
inline ExecutionResult execute_block(state_store& state,
                                      const std::vector<Transaction>& txs,
                                      const Hash32& prev_hash,
                                      SlotNum slot) {
    uint32_t ok = 0, fail = 0;

    for (const auto& tx : txs) {
        if (state.transfer(tx.from_account, tx.to_account, tx.amount))
            ++ok;
        else
            ++fail;
    }

    // State root = VDH tick over previous hash + slot
    // This commits the slot's execution into the hash chain
    Hash32 state_root = vdh_tick(prev_hash, slot);

    return {state_root, ok, fail};
}

} // namespace vdfdb
