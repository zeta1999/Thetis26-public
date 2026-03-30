# VDF-DB v0.3: C++ Edition with Persistence and Crash Recovery
**Supersedes:** vdf_db_spec_v02.md
**Changes from v0.2:** All code is C++20; persistence layer added (WAL +
snapshots); formal verification toolchain updated for C++; memory safety
strategy revised to use C++ idioms + CBMC instead of raw-pointer ACSL.

---

## 0. C++ edition: foundational changes

### 0.1 Language standard and dialect

```cmake
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)         # No GNU extensions; strict ISO C++20
```

All code targets C++20. Key features in active use:

| Feature | Used for |
|---|---|
| `std::span<const uint8_t>` | Replace `(const uint8_t*, size_t)` pointer pairs everywhere |
| `std::array<uint8_t, 32>` | Fixed-size hash values — no raw arrays |
| `std::expected<T, Error>` (C++23 preview via `tl::expected`) | All fallible operations — no raw int return codes |
| RAII via destructors | All liboqs context lifetimes, all file descriptors |
| `std::unique_ptr` / `std::shared_ptr` | Heap-allocated objects |
| `std::atomic<uint64_t>` | Tick counter, tx index counters |
| `std::shared_mutex` | MVStore per-key reader-writer locks |
| Concepts | Constrain template parameters in executor and DSL |
| `[[nodiscard]]` | All functions returning `Expected` or error codes |

### 0.2 What disappears from C

- **No `malloc` / `free`** anywhere in application code. Only inside
  wrappers for liboqs (which is a C library). Those wrappers own the
  lifetime via RAII classes (see §0.4).
- **No raw pointer arithmetic** in application code. All buffer views
  are `std::span`.
- **No `snprintf` / `strncpy` / `memcpy` on user-controlled data**
  without a `std::span`-bounded wrapper.
- **No VLAs, no `alloca`**. Stack allocations are always fixed-size.
- **No manual null checks on references** — use references where null
  is impossible, `std::optional` where it is possible.

### 0.3 Error handling convention

```cpp
// All fallible public API functions return Expected<T>
using Error = std::string;   // refine to enum class in production

template<typename T>
using Expected = tl::expected<T, Error>;

// Example — never returns a raw error code
[[nodiscard]]
Expected<Hash32> vdh_tick(
    std::span<const uint8_t, 32> prev_hash,
    uint64_t                      tick_index,
    std::optional<TxId>           tx_stamp
) noexcept;
```

All callers must handle the error case. `[[nodiscard]]` on `Expected<T>`
means ignoring a failure is a compile warning → CI treats it as an error.

No exceptions in new code. liboqs calls are wrapped in
`noexcept` functions that convert failures to `Expected`.

### 0.4 RAII wrappers for liboqs

Every liboqs context that requires an `_init` / `_release` pair is
wrapped in a C++ class:

```cpp
// vdh.hpp
class Shake256Ctx {
public:
    Shake256Ctx() noexcept {
        OQS_SHA3_shake256_inc_init(&ctx_);
    }
    ~Shake256Ctx() noexcept {
        OQS_SHA3_shake256_inc_ctx_release(&ctx_);
    }

    // Non-copyable, movable
    Shake256Ctx(const Shake256Ctx&) = delete;
    Shake256Ctx& operator=(const Shake256Ctx&) = delete;
    Shake256Ctx(Shake256Ctx&&) = default;

    void absorb(std::span<const uint8_t> data) noexcept {
        OQS_SHA3_shake256_inc_absorb(
            &ctx_, data.data(), data.size());
    }
    void squeeze(std::span<uint8_t, 32> out) noexcept {
        OQS_SHA3_shake256_inc_finalize(&ctx_);
        OQS_SHA3_shake256_inc_squeeze(
            out.data(), 32, &ctx_);
    }

private:
    OQS_SHA3_shake256_inc_ctx ctx_;
};
```

Similarly for `OqsSig` (wrapping `OQS_SIG*` lifetime),
`OqsKem`, and any future liboqs primitive.

### 0.5 Thread safety via type system

```cpp
// mvstore.hpp
// A value version stored in the multiversion map.
struct Version {
    int32_t  writer_tx;   // -1 = initial committed state
    Value    val;
};

class MVStore {
public:
    // Thread-safe — multiple threads may call concurrently
    [[nodiscard]]
    std::pair<int32_t, std::optional<Value>>
    read(std::string_view key, int32_t tx_index) const noexcept;

    void write(std::string_view key,
               int32_t tx_index,
               Value val) noexcept;

    // Single-threaded — called once per block after all txs committed
    [[nodiscard]]
    std::unordered_map<std::string, Value> commit() noexcept;

private:
    mutable std::shared_mutex               mutex_;
    std::unordered_map<
        std::string,
        std::vector<Version>>               versions_;
};
```

`const` methods acquire shared lock. Mutating methods acquire exclusive
lock. The `const`-ness enforced by the compiler prevents accidental
mutation from read paths.

---

## 1. Persistence architecture

### 1.1 Design principle: blocks are the ground truth

Because Block-STM execution is **deterministic** (given the same ordered
transaction list and the same initial state, every execution produces
the same result), we do not need to persist execution results. We only
need to persist **committed blocks**. On recovery:

```
Recovery = load_latest_snapshot() + replay_wal_since_snapshot()
```

This is identical to how most databases work (checkpoint + WAL), but
the "WAL entries" here are full committed blocks, not individual write
operations. This simplifies the persistence design considerably.

### 1.2 Storage layout on disk

```
{data_dir}/
├── wal/
│   ├── wal_000000001.log    # WAL segment files (rotate at SEGMENT_SIZE)
│   ├── wal_000000002.log
│   └── wal_000000003.log    # current (incomplete) segment
├── snapshots/
│   ├── snap_slot_0000000000.bin  # full state at slot 0 (genesis)
│   ├── snap_slot_0000000100.bin  # full state at slot 100
│   └── snap_slot_0000000200.bin  # latest complete snapshot
└── meta.bin                 # current slot, last committed hash, last snap slot
```

All files use fixed-endian (little-endian) binary format.
All files are fsync'd before their existence is acknowledged to the
application layer (see §1.6 durability guarantees).

### 1.3 WAL entry format

Each WAL entry is one committed block, framed as:

```
WAL Entry (on disk, bytes):
┌─────────────────────────────────────────────────────┐
│ magic:       uint32  = 0x56444857  ('VDHW')          │
│ entry_len:   uint32  (length of everything below)    │
│ slot:        uint64                                  │
│ block_hash:  uint8[32]                               │
│ block_data:  uint8[entry_len - 48]  (serialised Block│
│              as defined in spec v0.1 §5)             │
│ crc32c:      uint32  (CRC32C of all preceding bytes) │
└─────────────────────────────────────────────────────┘
```

The `crc32c` at the end enables truncation detection: if a crash
interrupted a write, the incomplete entry will fail its checksum and
is discarded. The WAL reader stops at the first entry that either:
- Has a wrong magic number
- Has `entry_len` that extends past file end
- Has a failing CRC32C

Everything before that point is valid.

### 1.4 Snapshot format

A snapshot is a complete serialisation of `StateStore` at a specific
committed slot boundary:

```
Snapshot (on disk):
┌────────────────────────────────────────────────────┐
│ magic:       uint32  = 0x56444853  ('VDHS')         │
│ version:     uint16  = 1                            │
│ slot:        uint64  (slot after which this is valid│
│ state_root:  uint8[32]                              │
│ n_shards:    uint32                                 │
│ [for each shard]:                                   │
│   shard_name_len: uint16                            │
│   shard_name:     uint8[shard_name_len]             │
│   n_entries:      uint32                            │
│   [for each entry]:                                 │
│     key_len:  uint16                                │
│     key:      uint8[key_len]                        │
│     val_len:  uint32                                │
│     val:      uint8[val_len]  (MessagePack encoded) │
│ sha3_256:    uint8[32]  (hash of all preceding bytes│
└────────────────────────────────────────────────────┘
```

The trailing SHAKE-256 hash (not SHA-256; consistent with all other
hashes in the system) guards against bit-rot and partial writes.

Snapshots are written to a `.tmp` file first, fsynced, then
`rename()`'d over the final path. This makes snapshot writes atomic
at the filesystem level on POSIX systems (rename is atomic).

### 1.5 Persistence module: C++ interface

```cpp
// persistence.hpp
namespace vdfdb {

// Opaque WAL writer — one per process
class WalWriter {
public:
    static Expected<std::unique_ptr<WalWriter>>
    open(std::filesystem::path wal_dir,
         uint64_t segment_size_bytes = 64 * 1024 * 1024) noexcept;

    // Append a committed block to the WAL.
    // Blocks until the entry is durable (fsync returns).
    // Returns error if disk full or I/O error.
    [[nodiscard]]
    Expected<void> append(const Block& block) noexcept;

    // Force segment rotation (useful before snapshot)
    [[nodiscard]]
    Expected<void> rotate() noexcept;

    ~WalWriter() noexcept;  // closes and fsyncs

    WalWriter(const WalWriter&) = delete;
    WalWriter& operator=(const WalWriter&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Snapshot writer
class SnapshotWriter {
public:
    static Expected<void> write(
        const StateStore&             state,
        uint64_t                      slot,
        const std::filesystem::path&  snap_dir
    ) noexcept;  // atomic: write to .tmp, fsync, rename
};

// Recovery — called at startup
struct RecoveryResult {
    StateStore  state;           // recovered committed state
    uint64_t    last_slot;       // last committed slot
    Hash32      last_block_hash; // for chain continuity check
    uint32_t    blocks_replayed; // diagnostic: WAL entries applied
};

class Recovery {
public:
    static Expected<RecoveryResult> run(
        const std::filesystem::path& data_dir
    ) noexcept;
};

// Metadata file — atomically updated after each commit
struct MetaRecord {
    uint64_t current_slot;
    Hash32   last_committed_hash;
    uint64_t last_snapshot_slot;
};

class MetaFile {
public:
    static Expected<MetaFile>   open(std::filesystem::path path) noexcept;
    [[nodiscard]]
    Expected<void>              write(const MetaRecord&) noexcept;
    [[nodiscard]]
    Expected<MetaRecord>        read() const noexcept;
private:
    // Written as: [MetaRecord][crc32c of MetaRecord]
    // Double-buffered: two slots in the file, alternating writes
    // so a crash during write never corrupts both copies
    std::filesystem::path path_;
    int fd_{-1};
};

} // namespace vdfdb
```

### 1.6 Durability guarantees

The system guarantees **no committed block is lost** if the OS kernel
survives (i.e., user-space crash or process kill, but not kernel panic
or power loss without a journal-capable filesystem).

For power-loss safety (stronger guarantee), the filesystem must support
`O_DSYNC` or equivalent. Enable with:

```cpp
// config.hpp
inline constexpr bool PERSISTENCE_POWER_SAFE = true;
// When true: open WAL with O_DSYNC; each append does not need
// an explicit fsync() call since every write is synchronous.
// Slower; recommended for production.
// When false: explicit fsync() after each WAL entry — safe against
// process crash, not against OS crash.
```

Commit protocol (in `node.cpp`, after supermajority reached):

```
1. executor.commit()       → apply MVStore to StateStore (in-memory)
2. wal_writer.append(block) → write + fsync WAL entry
3. meta_file.write(meta)   → write + fsync meta record
4. notify_client_waiters() → return success to submitters
```

Step 2 must complete before step 4. If the process crashes between
steps 2 and 3, recovery will replay the block from the WAL and
reconstruct the meta. If it crashes between 1 and 2, the block is
simply not in the WAL — recovery resets to the previous committed
state, and the block must be re-proposed.

### 1.7 Snapshot trigger policy

A snapshot is taken every `SNAPSHOT_INTERVAL_SLOTS = 100` slots (configurable).
The snapshot runs **on a background thread** using a copy-on-write
snapshot of the `StateStore`:

```cpp
// state.hpp
class StateStore {
public:
    // Returns a cheap copy (shared_ptr to immutable snapshot)
    // without blocking the main commit path
    std::shared_ptr<const ImmutableState> snapshot() const noexcept;

    void apply(const CommitResult&) noexcept;

    // ...
private:
    std::shared_ptr<ImmutableState> current_;  // COW root
    mutable std::shared_mutex       mu_;
};
```

The background snapshot thread:
1. Calls `state.snapshot()` to get an immutable copy (cheap, O(1))
2. Writes it to disk with `SnapshotWriter::write()`
3. On success, calls `wal_writer.rotate()` to start a new WAL segment
4. Deletes WAL segments older than the new snapshot
5. Updates the meta file with `last_snapshot_slot`

If the snapshot thread crashes or is killed mid-write, the `.tmp` file
is never renamed — the previous snapshot remains intact.

### 1.8 Recovery procedure (`Recovery::run`)

```
Recovery::run(data_dir):

  1. Read meta.bin (double-buffered)
     → get last_committed_slot, last_snapshot_slot, last_block_hash
     → if both copies corrupt: start from genesis (slot 0)

  2. Find latest complete snapshot in snapshots/
     → verify SHAKE-256 hash matches content
     → if corrupt: try previous snapshot; repeat until valid or none

  3. Load snapshot into StateStore
     → verify state_root matches stored state_root
     → record snapshot_slot

  4. Open WAL segments with segment_number > snapshot_slot
     → for each entry in order:
         a. Verify magic + CRC32C
         b. Stop at first invalid entry (truncation point)
         c. For valid entry: deserialise Block
            → re-execute via executor.replay(block, state)
               (single-threaded; no parallelism needed for recovery)
            → verify state_root matches block.state_root
               → MISMATCH: log error, halt (data corruption)
            → apply commit to StateStore
            → increment blocks_replayed counter

  5. Verify final state matches meta.last_committed_hash
     → MISMATCH: log error, halt

  6. Return RecoveryResult
```

`executor.replay(block, state)` re-runs Block-STM execution on the
stored transaction list, using the recovered StateStore as initial
state. Because execution is deterministic, the result must match the
stored `block.state_root`. A mismatch indicates either disk corruption
or a bug in the determinism guarantee — both are fatal and require
human intervention.

### 1.9 Crash scenarios and recovery correctness

| Crash point | What WAL/snapshot contains | Recovery outcome |
|---|---|---|
| During tx execution (pre-commit) | Block not in WAL | Re-execute from previous state |
| After commit, before WAL append | Block not in WAL | Re-execute (idempotent for in-memory state — not applied yet) |
| Mid WAL-append (partial write) | Truncated entry fails CRC32C | Discard truncated entry; recover to previous block |
| After WAL append, before meta update | WAL has block; meta is stale | WAL replay applies block; meta reconstructed |
| During snapshot write | `.tmp` file exists; final file unchanged | Previous snapshot is good; WAL replay covers the gap |
| During snapshot rename (atomic) | Either old or new snapshot exists | Both are valid complete snapshots |
| After snapshot, before WAL rotation | Both snapshot and old segments exist | Old segments are replayed from snapshot; safe redundancy |

---

## 2. Module structure (updated from v0.2)

```
vdf_db/
├── include/
│   ├── types.hpp           # Hash32, TxId, Value, Block, Vote, etc.
│   ├── vdh.hpp             # VDH tick interface (SHAKE-256 backed)
│   ├── block.hpp           # Block construction + serialisation
│   ├── mvstore.hpp         # Multi-version store
│   ├── executor.hpp        # Block-STM engine
│   ├── txpool.hpp          # Concurrent tx queue
│   ├── consensus.hpp       # Vote collection, supermajority
│   ├── state.hpp           # StateStore (committed state, COW)
│   ├── persistence.hpp     # WalWriter, SnapshotWriter, Recovery
│   ├── network.hpp         # Message framing (wraps Thetis26)
│   ├── node.hpp            # Top-level wiring
│   ├── client.hpp          # submit_tx, read_state
│   ├── dsl.hpp             # TxProgram DSL
│   └── config.hpp          # All tuning constants
├── src/
│   ├── vdh.cpp
│   ├── block.cpp
│   ├── mvstore.cpp
│   ├── executor.cpp
│   ├── txpool.cpp
│   ├── consensus.cpp
│   ├── state.cpp
│   ├── persistence.cpp     # NEW in v0.3
│   ├── network.cpp
│   ├── node.cpp
│   ├── client.cpp
│   └── dsl.cpp
├── fuzz/
│   ├── fuzz_dsl_eval.cpp
│   ├── fuzz_network_deserialise.cpp
│   └── fuzz_wal_reader.cpp     # NEW: fuzz malformed WAL entries
├── test/
│   ├── test_vdh.cpp
│   ├── test_mvstore.cpp
│   ├── test_executor.cpp
│   ├── test_persistence.cpp    # NEW
│   └── test_recovery.cpp       # NEW
└── CMakeLists.txt
```

---

## 3. Formal verification: C++ edition

### 3.1 Memory safety — CBMC replaces Frama-C

Frama-C's WP plugin has limited C++ support. The primary bounded model
checker for C++ is **CBMC** (C Bounded Model Checker, C++17/20 support,
MIT licence):

```bash
# Example: verify mvstore.cpp with bound k=10
cbmc src/mvstore.cpp                  \
     --c++20                          \
     --unwind 10                      \
     --bounds-check                   \
     --pointer-check                  \
     --signed-overflow-check          \
     --unsigned-overflow-check        \
     --memory-leak-check              \
     --div-by-zero-check              \
     include/                         \
     -I include/ -I vendor/liboqs/include/
```

**Required CBMC targets:**

| File | Verification claim | CBMC flags |
|---|---|---|
| `vdh.cpp` | No OOB on hash arrays; ctx always released | `--memory-leak-check --bounds-check` |
| `mvstore.cpp` | Sorted invariant after write; read never OOB | `--bounds-check --pointer-check` |
| `persistence.cpp` | WAL entry CRC validated before use; no OOB on entry_len | `--bounds-check --unsigned-overflow-check` |
| `dsl.cpp` | Interpreter terminates (bounded by MAX_INSTRUCTIONS) | `--unwind 1000 --unwinding-assertions` |

For `persistence.cpp`, CBMC is particularly valuable for verifying the
WAL reader: the combination of `entry_len` parsing and pointer arithmetic
is exactly the kind of code where an off-by-one causes a security bug.

### 3.2 TLA+ additions for persistence

Extend the v0.2 TLA+ model with persistence state variables:

```tla
VARIABLES
  wal,            \* seq of committed blocks (append-only)
  snapshots,      \* map: slot -> StateSnapshot
  crashed_nodes,  \* set of nodes currently recovering
  node_state      \* (extended from v0.2)

\* Key persistence properties:
WalDurability ==
  \* A block in wal is never removed
  \A i \in 1..Len(wal) : []<>(wal[i] \in wal)

RecoveryCorrectness ==
  \* A recovered node reaches the same state as an uncrashed node
  \A n \in crashed_nodes :
    <>(node_state[n].committed_state =
       node_state[SomeHonestNode].committed_state)

NoDurabilityLoss ==
  \* A slot that committed before a crash is committed after recovery
  \A s \in committed_before_crash : <>(s \in committed)
```

### 3.3 ProVerif: persistence does not weaken consensus

Add a ProVerif query verifying that replaying WAL entries cannot cause
a validator to accept a block it would have rejected online:

```proverif
(* A recovered node accepts block B from the WAL iff
   B has a valid leader signature and valid state_root.
   An attacker cannot forge a WAL entry that passes both checks. *)
query block: bitstring, sig: bitstring;
  event(RecoveredAndAccepted(block)) ==>
    event(OriginallyCommitted(block)).
```

### 3.4 Static analysis additions for C++

Add to the v0.2 clang-tidy config:

```yaml
Checks: >
  # C++ specific
  cppcoreguidelines-pro-bounds-array-to-pointer-decay,
  cppcoreguidelines-pro-bounds-constant-array-index,
  cppcoreguidelines-pro-bounds-pointer-arithmetic,
  cppcoreguidelines-pro-type-reinterpret-cast,
  cppcoreguidelines-owning-memory,
  modernize-use-nodiscard,
  modernize-use-nullptr,
  modernize-avoid-c-arrays,
  misc-no-recursion,
  # Persistence-specific
  bugprone-misplaced-widening-cast,
  cert-int30-cpp,        # unsigned integer wrapping in size calculations
  cert-err58-cpp         # exceptions from static initialisers
```

**Additional ban list** (enforced by grep in CI):

```bash
# No raw new/delete
grep -rn '\bnew\b\|\bdelete\b' src/ | grep -v '// NOLINT' | wc -l
# must be 0

# No reinterpret_cast except in WAL/snapshot serialisation (clearly marked)
grep -rn 'reinterpret_cast' src/ | grep -v 'persistence.cpp' | wc -l
# must be 0

# No C-style casts
grep -rn '(\(uint\|int\|char\|void\)\s*\*)' src/ | wc -l
# must be 0
```

---

## 4. Security hardening: C++ additions

### 4.1 Compiler flags (updated for C++)

Add to v0.2 flags:

```cmake
target_compile_options(vdf_db PRIVATE
    -Wzero-as-null-pointer-constant   # catch (T*)0 vs nullptr
    -Wold-style-cast                  # catch C-style casts
    -Wuseless-cast                    # catch redundant casts
    -Wnon-virtual-dtor                # virtual classes need virtual dtors
    -Wshadow                          # catch variable shadowing
    -Woverloaded-virtual
    -Wextra-semi
)
```

### 4.2 Fuzzing: WAL reader (new target)

```cpp
// fuzz/fuzz_wal_reader.cpp
extern "C" int LLVMFuzzerTestOneInput(
    const uint8_t* data, size_t size)
{
    // Feed arbitrary bytes as a WAL segment.
    // The WAL reader must:
    //   - Never crash regardless of content
    //   - Never produce a slot number > UINT64_MAX (trivially true)
    //   - Never pass a block to executor if CRC32C fails
    //   - Terminate after at most WAL_MAX_ENTRIES entries

    vdfdb::WalReader reader(std::span(data, size));
    std::vector<vdfdb::Block> blocks;
    auto result = reader.read_all(blocks,
                                   vdfdb::WalReader::MAX_ENTRIES);
    // result is Expected<void>; both Ok and Err are valid outcomes
    // The only invalid outcome is a crash or sanitizer finding
    (void)result;
    return 0;
}
```

### 4.3 Sanitizer addition: TSan on persistence

Add a TSan-specific test for persistence concurrency:

```
Test: concurrent_snapshot_and_commit
  Thread 1: commit blocks 1..50 via node.commit()
  Thread 2: trigger snapshot every 10 blocks
  Thread 3: read committed state via client.read_state()

Expected: no data race, consistent reads, complete snapshot
TSan must report: 0 races
```

### 4.4 Secure erasure of key material in C++

In C++, the compiler can optimise away `memset()` on data that goes
out of scope. Use:

```cpp
// security.hpp
template<typename T>
void secure_erase(T& obj) noexcept {
    OQS_MEM_cleanse(std::addressof(obj), sizeof(T));
}

template<typename T>
void secure_erase(std::vector<T>& v) noexcept {
    if (!v.empty()) {
        OQS_MEM_cleanse(v.data(), v.size() * sizeof(T));
    }
}
```

Use `secure_erase` in destructors of any class holding private key
material (`OqsSig`, session keys, etc.).

---

## 5. Persistence: additional tests

### 5.1 Unit tests for `persistence.cpp`

```
test_wal_append_and_read:
  Write 10 blocks to WAL.
  Read them back with WalReader.
  Verify slot numbers, block hashes, CRC32C all match.

test_wal_truncation_recovery:
  Write 5 blocks.
  Truncate the WAL file after 3.5 blocks (mid-entry).
  WalReader must return exactly 3 valid blocks and stop.

test_snapshot_write_and_load:
  Create a StateStore with 3 shards, 100 keys each.
  Write snapshot.
  Read snapshot into fresh StateStore.
  Verify state_root matches.

test_snapshot_atomic_write:
  Kill the process (via fork+kill) during snapshot write.
  The previous snapshot must be intact and loadable.

test_meta_double_buffer:
  Write meta record.
  Corrupt the first buffer (overwrite with zeros).
  MetaFile::read() must return the second buffer's data.

test_recovery_clean:
  genesis → commit 50 blocks → crash → recover
  RecoveryResult.last_slot == 50
  RecoveryResult.state matches original state
  RecoveryResult.blocks_replayed == 50 - snapshot_slot

test_recovery_mid_wal_write:
  genesis → commit 50 blocks → take snapshot at 50
  → commit 10 more blocks → crash mid-WAL-append of block 61
  → recover
  RecoveryResult.last_slot == 60  (not 61 — partial entry discarded)
  blocks_replayed == 10

test_recovery_corrupt_snapshot:
  Corrupt bytes 100-200 of the latest snapshot.
  Recovery falls back to the previous snapshot.
  WAL replays cover the gap.
  Final state matches.

test_determinism:
  Execute block B1 with StateStore S0 → get S1, state_root R1.
  Take snapshot of S0. Recover to S0.
  Re-execute B1 → get S1', state_root R1'.
  Assert R1 == R1'.  (determinism property)
```

### 5.2 Performance targets (updated from v0.2)

| Benchmark | Target |
|---|---|
| WAL append (fsync per entry) | ≤ 5ms on NVMe SSD |
| WAL append (O_DSYNC mode) | ≤ 10ms on NVMe SSD |
| Snapshot write (1000 keys, 3 shards) | ≤ 200ms |
| Snapshot load (same size) | ≤ 100ms |
| Recovery replay (100 blocks, 10 txs each) | ≤ 2 seconds |
| COW snapshot() call (in-memory, no I/O) | ≤ 1ms |

---

## 6. Persistence open issues

1. **Log compaction**: WAL segments older than the latest snapshot are
   deleted, but only after the snapshot is confirmed complete. No other
   compaction is needed — this is sufficient for the demo scenario.

2. **Snapshot compression**: The snapshot format in §1.4 is uncompressed.
   For large states, add zstd compression (available as a single-header
   C library). Out of scope for demo.

3. **Multi-node recovery coordination**: On restart, a recovered node
   must not claim leadership until it has caught up to the current slot
   (by requesting missing blocks from peers via TCP). The RPC for this
   ("sync from peer") is defined but not specified in detail here; it
   is a straightforward extension of the existing Block message.

4. **WAL encryption**: The WAL and snapshots are stored in plaintext.
   For sensitive deployments, encrypt with a key derived from the node's
   ML-KEM private key. Out of scope for demo.

---

## 7. Change summary vs v0.2

| Aspect | v0.2 (C) | v0.3 (C++) |
|---|---|---|
| Language | C11 | C++20 |
| Memory mgmt | Manual with Frama-C proofs | RAII + smart ptrs + CBMC |
| Error handling | `int` return codes | `Expected<T>` + `[[nodiscard]]` |
| Buffer safety | ACSL `\valid` contracts | `std::span`, `std::array` |
| Formal verification | Frama-C WP + TLA+ + ProVerif | CBMC + TLA+ (extended) + ProVerif (extended) |
| Persistence | Not present | WAL + snapshots + recovery (§1) |
| Fuzzing | 2 targets | 3 targets (+ WAL reader) |
| Thread safety | Explicit mutex annotations | `const` / `shared_mutex` + TSan |
| Key erasure | `OQS_MEM_cleanse` directly | `secure_erase<T>` template |