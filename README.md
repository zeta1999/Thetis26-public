# Thetis26

High-performance C++20 library for lockless/wait-free data structures, low-latency networking, and post-quantum cryptography.

Built for systems where every microsecond counts: HFT, real-time telemetry, embedded devices (ESP32, RISC-V), and distributed infrastructure.

## What's Inside

### Concurrent Data Structures

Every structure ships in three variants: **lock-based** (baseline), **lock-free**, and **wait-free** — with 3-way benchmarks to prove it.

| Structure | Variants | Key Feature |
|-----------|----------|-------------|
| **Ring Buffer** | SPSC, MPMC v1-v4, LRQ | Up to 379 M ops/sec (SPSC), LCRQ linked segments for scalability |
| **Dense Hashmap** | v1-v6, WF v1-v6 | Cooperative migration, dynamic resize, pointer-to-pair + dual EBR |
| **Ordered Dict** | LF/WF skip list + EBR | Fraser/Harris + Kogan-Petrank helping, epoch-based reclamation |
| **Stack** | Treiber CAS, elimination array | Lock-free and wait-free with elimination backoff |
| **Priority Queue** | LF/WF skip list | Standalone (not inheriting from ordered_dict), CAS-guarded delete_min |

All lock-free and wait-free variants use explicit `std::memory_order` (no default seq_cst), and include formal verification models (TLA+, CBMC, SPIN, GenMC, Nidhugg).

### Concurrency Primitives

- **RDCSS / MCAS** — multi-word compare-and-swap (Harris et al.)
- **CAS2** — 128-bit on x86_64, 64-bit on RISC-V 32
- **EBR** — epoch-based reclamation for safe memory management
- **STM** — OneFile wait-free software transactional memory
- **Pool Allocator** — cache-line-aligned, thread-safe

### Networking

- **UDP/Multicast** — zero-copy, kqueue/epoll/io_uring backends
- **TCP** — non-blocking with event loop integration
- **TLS** — via mbedtls (PQ-safe: ML-KEM-768, ML-DSA-65)
- **WebSocket** — frame parser, auto-reconnect client
- **HTTP** — minimal client for REST APIs

### Crypto (Post-Quantum)

- **AEAD** — XChaCha20-Poly1305 (Monocypher)
- **KEM** — ML-KEM-768 (NIST PQC, via PQClean)
- **Signatures** — ML-DSA-65 (NIST PQC)
- **Hash** — BLAKE2b, SHA-3-256, SHA-256
- **Constant-time verification** — dudect methodology (Welch's t-test)

### Exchange Connectors

WebSocket feeds for Binance, Coinbase, Kraken, Bybit, and OKX — order book streaming with auto-reconnect.

### Demo Applications

- **VDF-DB** — Verifiable Delay Function database with Block-STM executor, WAL, snapshots, crash recovery
- **UDP motion detection** — multi-node camera + analysis pipeline
- **Multicast demo** — pub/sub over UDP multicast
- **Echo server** — TCP echo with TLS
- **Arbitrage demo** — cross-exchange price monitoring

## Quick Start

```bash
# Build
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)

# Run all tests
ctest --test-dir build -j$(nproc) --output-on-failure

# Run a specific test
ctest --test-dir build -R test_dense_hashmap
```

## Testing

75 test targets covering correctness, fuzz testing, performance scaling, networking, and crypto.

```bash
# Sanitizers
scripts/run_ctest_asan.sh          # AddressSanitizer
scripts/run_ctest_tsan.sh          # ThreadSanitizer

# Coverage
scripts/run_ctest_coverage.sh      # llvm-cov (Clang) or gcovr (GCC)

# Performance benchmarks (3-way: lock vs lock-free vs wait-free)
build/tests/test_ring_buffer_wf   -tc="*3-way*"
build/tests/test_dense_hashmap_wf -tc="*3-way*"
build/tests/test_ordered_dict_wf  -tc="*3-way*"
build/tests/test_stack_wf         -tc="*3-way*"
build/tests/test_priority_queue_wf -tc="*3-way*"

# Thread count scaling (1T → 32T — where you see the real crossover)
build/tests/test_ring_buffer_wf    -tc="*scaling*"    # ordered dict: WF beats LF at 4T
build/tests/test_dense_hashmap_wf  -tc="*scaling*"    # hashmap: WF v3 matches LF at 32T
build/tests/test_ordered_dict_wf   -tc="*scaling*"    # ring buffer: WF tracks LF
build/tests/test_dense_hashmap_scaling                 # 256K/1M/4M tables, 1T-32T sweep
build/tests/test_ordered_dict_scaling                  # 256K/1M ops, 1T-32T + read-heavy
build/tests/test_ring_buffer_scaling                   # 64K/256K/1M capacity, thread sweep

# Ring buffer variants (LRQ, SPSC, v3 FAA)
build/tests/test_ring_buffer_lrq    -tc="*scaling*"
build/tests/test_ring_buffer_lrq_v2 -tc="*benchmark*"
build/tests/test_ring_buffer_spsc   -tc="*comparison*"
build/tests/test_ring_buffer_v3     -tc="*7-way*"

# Fuzz testing (configurable rounds/ops)
THETIS_FUZZ_ROUNDS=20 build/tests/test_fuzz_dense_hashmap

# Profiling + flamegraphs (~10-30s per target)
scripts/profile_tests.sh --target test_ordered_dict_lf    # single test
scripts/profile_tests.sh                                   # ALL tests (~15-30 min)
```

**Visualizing profiles:**

On **macOS**, use Instruments for the best interactive experience:
```bash
# Interactive flamegraph + timeline (built-in, no install needed)
xcrun xctrace record --template "Time Profiler" \
  --launch build/tests/test_dense_hashmap_scaling \
  --output output/hashmap.trace
open output/hashmap.trace

# Or convert dtrace output to SVG flamegraph:
git clone https://github.com/brendangregg/FlameGraph.git /tmp/FlameGraph
/tmp/FlameGraph/stackcollapse.pl output/profiles/<timestamp>/<test>/dtrace.stacks \
  | /tmp/FlameGraph/flamegraph.pl > flamegraph.svg
open flamegraph.svg
```

On **Linux**, `perf` generates data automatically:
```bash
# scripts/profile_tests.sh uses perf record under the hood.
# If FlameGraph tools are in PATH, it generates SVGs automatically.
# Otherwise, visualize manually:
perf report -i output/profiles/<timestamp>/<test>/perf.data    # TUI
git clone https://github.com/brendangregg/FlameGraph.git /tmp/FlameGraph
perf script -i output/profiles/<timestamp>/<test>/perf.data \
  | /tmp/FlameGraph/stackcollapse-perf.pl \
  | /tmp/FlameGraph/flamegraph.pl > flamegraph.svg
xdg-open flamegraph.svg

# Or use hotspot (GUI, like Instruments for Linux):
# sudo apt install hotspot
hotspot output/profiles/<timestamp>/<test>/perf.data
```

> **Tip:** Short-lived tests finish before the profiler captures useful data.
> Use longer-running targets like `test_dense_hashmap_scaling` or `test_ordered_dict_scaling`.
>
> **macOS + Conda:** If `sample` fails, Conda may be shadowing `/usr/bin/sample`.
> Fix with: `PATH=/usr/bin:$PATH scripts/profile_tests.sh --target ...`
>
> You can also ask your coding agent (e.g. Claude Code) to generate flamegraphs for you.

**Typical runtimes:**

| Command | Time |
|---------|------|
| `ctest --test-dir build -j$(nproc)` | ~1 min |
| `scripts/run_ctest_asan.sh` | ~2-3 min |
| `scripts/run_ctest_tsan.sh` | ~6 min |
| `scripts/run_ctest_coverage.sh` | ~3 min |
| `scripts/ci.sh --quick` | ~2 min |
| `scripts/ci.sh` | ~15-20 min (includes Docker formal verification) |
| `scripts/profile_tests.sh` | ~15-30 min (all tests) |
| `scripts/ci_multiplatform.sh` | ~1-2 hours (Docker cross-compile + QEMU) |

## CI

```bash
scripts/ci.sh                      # Full: Release + ASAN + TSAN + fuzz + formal verification
scripts/ci.sh --quick              # Release + CTest only
```

## Cross-Platform

Builds and tests on: **x86_64 Linux**, **ARM64 Linux**, **macOS (Apple Silicon)**, **RISC-V 32**, **FreeBSD**, **ESP32-C3/S3**.

| Script | What it does | Runtime |
|--------|-------------|---------|
| `scripts/ci_multiplatform.sh` | All platforms below (Docker) | ~1-2 hours |
| `scripts/cross_arm64.sh` | Docker cross-compile + QEMU user-mode tests | ~10-15 min |
| `scripts/cross_rv32.sh` | Docker cross-compile (RISC-V 32, rv32gc). QEMU tests optional | ~40+ min (first build) |
| `scripts/cross_freebsd.sh` | Docker cross-compile + QEMU full-VM tests (validates kqueue). **x86_64 Linux with KVM only** — hangs on Apple Silicon | ~5 min (KVM) |
| `scripts/cross_esp32.sh` | Docker compile + QEMU tests (ESP32-C3), compile-only (ESP32-S3) | ~15-20 min |

All cross-platform scripts build a Docker image with the appropriate toolchain, cross-compile the library and tests inside it, then run the test suite via QEMU emulation (except ESP32-S3 which is compile-only). Requires Docker.

See `docker/` for individual Dockerfiles.

## Formal Verification

20 models across 5 tools, all passing:

- **TLA+** — high-level algorithm correctness
- **CBMC** — bounded model checking of C++ implementations
- **SPIN** — LTL/CTL model checking of protocols
- **GenMC** — stateless model checking under RC11 memory model
- **Nidhugg** — stateless model checking under TSO/PSO/POWER

Models are in `models/`. Run with:
```bash
docker build -f docker/Dockerfile.formal -t thetis26-formal .
docker run --rm thetis26-formal
```

## When to Use Which Variant

Every data structure ships in three variants. Here's when each wins:

| | Lock-based | Lock-free | Wait-free |
|---|---|---|---|
| **Wins at** | 1-2 threads, tiny critical sections | 4-16 threads, write-heavy | High contention, tail latency matters |
| **Mechanism** | Mutex / rwlock | CAS retry loops | Bounded helping (Kogan-Petrank) |
| **Throughput** | Flatlines at 12-16M regardless of cores | Scales with core count | Matches LF within 5-15% |
| **Tail latency** | Unbounded (thread can starve) | Unbounded (CAS retry storm) | **Bounded by design** |
| **Best for** | Prototyping, low-thread embedded | General-purpose concurrent | Real-time, HFT, safety-critical |

Example crossover (ordered dict, Apple M4):

```
1T:  Lock-based 22M  >  LF 16M  >  WF 16M   (no contention: mutex wins)
4T:  WF 24M  >  LF 14M  >  Lock 3M          (WF helping amortizes better)
8T:  LF 26M  =  WF 26M  >> Lock 2M          (mutex collapsed)
```

Run `build/tests/test_ordered_dict_wf -tc="*scaling*"` to see this on your machine.

## Performance Highlights (Apple M4 / AMD 9950X3D)

| Structure | Best Throughput | Notes |
|-----------|----------------|-------|
| Ring Buffer SPSC | **379 M ops/sec** | Rigtorp cached-index |
| Ring Buffer MPMC | **18 M ops/sec** | LCRQ linked segments |
| Dense Hashmap WF | **117 M ops/sec** | 32 threads, 9950X3D |
| Ordered Dict WF | **27 M ops/sec** | Skip list + Kogan-Petrank |
| UDP Loopback RTT | **~9 us** | One-way latency |

Detailed results across platforms and workloads:
- [`docs/benchmark_summary.md`](docs/benchmark_summary.md) — consolidated numbers (M4 + 9950X3D, all structures)
- [`docs/performance.md`](docs/performance.md) — per-structure analysis and methodology
- [`docs/udp_benchmarks.md`](docs/udp_benchmarks.md) — UDP/multicast latency and throughput

## Project Structure

```
include/thetis/          # Header-only data structures + primitives
include/thetis/net/      # Networking (UDP, TCP, TLS, WebSocket)
include/thetis/crypto/   # Post-quantum crypto (ML-KEM, ML-DSA, AEAD)
include/thetis/cex/      # Exchange WebSocket connectors
src/                     # Compiled library source
tests/                   # 75 test targets
examples/                # Demo applications (VDF-DB, UDP pipeline, etc.)
models/                  # Formal verification (TLA+, CBMC, SPIN, GenMC)
scripts/                 # Build, CI, profiling, cross-compilation
docker/                  # Dockerfiles for all platforms + formal/fuzz
docs/                    # Performance analysis, bug fixes, research notes
```

## Dependencies (SBOM)

All dependencies are vendored in `third_party/` — no external package managers, no downloads at build time.

| Library | License | Purpose |
|---------|---------|---------|
| Monocypher 4.0.2 | BSD-2-Clause | AEAD encryption (XChaCha20-Poly1305) |
| PQClean (ML-KEM-768, ML-DSA-65) | CC0 | Post-quantum KEM + signatures |
| mbedTLS 3.6.3 LTS | Apache-2.0 | TLS, WebSocket, certificates |
| yyjson 0.10.0 | MIT | JSON parsing (exchange connectors) |
| doctest 2.4.11 | MIT | Unit test framework |

Full SBOM with versions, formal verification tools, and AI model assets: [`docs/sbom.md`](docs/sbom.md)

## Requirements

- C++20 compiler (Clang 15+, GCC 13+, Apple Clang 15+)
- CMake 3.20+
- Docker (optional, for cross-platform and formal verification)

## License

See [LICENSE](LICENSE) for details.
