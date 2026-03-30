#pragma once

/// @file types.hpp
/// @brief VDF-DB core types: hashes, transactions, blocks.

#include <array>
#include <cstdint>
#include <vector>

namespace vdfdb {

using Hash32  = std::array<uint8_t, 32>;
using TxId    = uint64_t;
using SlotNum = uint64_t;

/// A simple key-value transfer transaction.
struct Transaction {
    TxId     id;
    int64_t  from_account;
    int64_t  to_account;
    int64_t  amount;
};

/// A committed block in the VDH chain.
struct Block {
    SlotNum                  slot;
    Hash32                   prev_hash;
    Hash32                   state_root;
    std::vector<Transaction> txs;
    uint32_t                 tx_ok;      // number of successful txs
    uint32_t                 tx_fail;    // number of failed txs (insufficient funds, etc.)
};

} // namespace vdfdb
