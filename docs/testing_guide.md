# Testing Guide

How to build, run, and verify all Thetis26 software components.

## Quick Start

```bash
# Build everything (Release)
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8

# Run all tests
ctest --test-dir build -j8 --output-on-failure

# Expected: 57/57 pass (native macOS/Linux with networking backend)
```

## Test Suite Overview

### Core Data Structures (always built)

| Test | What it covers |
|------|---------------|
| `test_placeholder` | Build system sanity check |
| `test_atomic` | Atomic operations, CAS, CAS2 (128-bit) |
| `test_ring_buffer` | Lock-based ring buffer |
| `test_ring_buffer_lf` | Lock-free ring buffer (CAS-based MPMC) |
| `test_ring_buffer_wf` | Wait-free ring buffer |
| `test_ring_buffer_spsc` | SPSC optimized ring buffer |
| `test_ring_buffer_v2` | v2 performance improvements |
| `test_ring_buffer_v3` | SCQ-based ring buffer |
| `test_ring_buffer_v4` | Hybrid SPSC/MPMC auto-detecting ring buffer |
| `test_ring_buffer_v4_bug` | BUG-10 reproducer (wrap-around corruption) |
| `test_ring_buffer_lrq` | Linked ring queue (unbounded MPMC) |
| `test_ring_buffer_lrq_v2` | LRQ with epoch-based reclamation |
| `test_ordered_dict` | Lock-based ordered dictionary (skip list) |
| `test_ordered_dict_lf` | Lock-free ordered dictionary |
| `test_ordered_dict_wf` | Wait-free ordered dictionary |
| `test_ordered_dict_wf_v2` | WF v2 with lazy helping |
| `test_ordered_dict_ebr` | Ordered dict with EBR memory reclamation |
| `test_dense_hashmap` | Lock-based dense hashmap |
| `test_dense_hashmap_lf` | Lock-free dense hashmap |
| `test_dense_hashmap_wf` | Wait-free dense hashmap |
| `test_dense_hashmap_wf_v2` | WF v2 performance improvements |
| `test_dense_hashmap_wf_v3` | WF v3 inline cleanup |
| `test_dense_hashmap_v4` | Fibonacci hashing |
| `test_dense_hashmap_v5` | EBR-based hashmap |
| `test_dense_hashmap_v6` | Pointer-to-pair (no CAS2 required) |
| `test_dense_hashmap_wf_v6` | WF v6 Kogan-Petrank helping |
| `test_stack` | Lock-based stack |
| `test_stack_lf` | Lock-free Treiber stack |
| `test_stack_wf` | Wait-free stack with helping |
| `test_priority_queue` | Lock-based priority queue |
| `test_priority_queue_lf` | Lock-free skip-list priority queue |
| `test_priority_queue_wf` | Wait-free priority queue |
| `test_rdcss` | Restricted double-compare single-swap |
| `test_mcas` | Multi-word compare-and-swap |
| `test_smart_enum` | Smart enum (magic_enum style) |
| `test_perf_counters` | Performance counters |
| `test_wf_verifier` | Wait-freedom adversarial verification |
| `test_ebr` | Epoch-based reclamation |

### Scaling Benchmarks

| Test | Timeout | Notes |
|------|---------|-------|
| `test_ring_buffer_scaling` | 300s | Multi-config throughput comparison |
| `test_dense_hashmap_scaling` | 300s | Hashmap scaling across thread counts |
| `test_ordered_dict_scaling` | 300s | Skip list scaling |

### Fuzz Tests

| Test | Timeout | What it fuzzes |
|------|---------|---------------|
| `test_fuzz_ring_buffer` | 600s | All ring buffer variants (LF, WF, v3, LRQ) |
| `test_fuzz_dense_hashmap` | 600s | Hashmap insert/find/erase |
| `test_fuzz_ordered_dict` | 600s | Skip list operations |
| `test_fuzz_stack` | 600s | Stack push/pop |
| `test_fuzz_priority_queue` | 600s | Priority queue insert/delete_min |

Fuzz tests use seeded RNG for reproducibility. To replay a failure:
```bash
THETIS_FUZZ_SEED=0x<seed> ctest -R test_fuzz_ring_buffer
```

For full-scale fuzzing (beyond CI defaults):
```bash
THETIS_FUZZ_ROUNDS=50 THETIS_FUZZ_OPS=50000 build/tests/test_fuzz_ring_buffer
```

### Cryptography

| Test | What it covers |
|------|---------------|
| `test_crypto` | Monocypher Ed25519, PQClean ML-KEM-768/ML-DSA-65 |
| `test_constant_time` | Dudect constant-time verification |
| `test_timecop` | TIMECOP Valgrind taint tracking |

Run TIMECOP with Valgrind (Linux only):
```bash
valgrind --tool=memcheck --track-origins=yes build/tests/test_timecop
```

### Networking (requires `THETIS_NET_BACKEND`)

Built automatically on macOS (kqueue) and Linux (epoll). These tests exercise real sockets on localhost.

| Test | What it covers |
|------|---------------|
| `test_udp_socket` | UDP socket create/bind/send/recv |
| `test_event_loop` | kqueue/epoll event loop |
| `test_udp_bench` | UDP throughput benchmark |
| `test_tcp_socket` | TCP socket connect/accept/send/recv |
| `test_timer` | Timer wheel |
| `test_tls_stream` | TLS handshake and data transfer (mbedTLS) |
| `test_ws_frame` | WebSocket frame encoding/decoding + HTTP + URL parsing |
| `test_ws_client` | WebSocket client handshake and messaging |
| `test_cex_binance` | CEX connector JSON parsing |
| `test_demo_protocol` | Wire protocol serialize/deserialize (all message types) |
| `test_fuzz_protocol` | Fuzz all protocol serializers with random/garbage/truncated input |
| `test_motion_detect` | Pixel-diff motion detection (synthetic frames) |
| `test_video_buffer` | Circular JPEG frame buffer |
| `test_analysis_report` | Analysis node AI report + plate/snapshot protocol extensions |

## Running Specific Test Groups

```bash
# All ring buffer tests
ctest --test-dir build -R ring_buffer

# All fuzz tests
ctest --test-dir build -R fuzz

# All crypto tests
ctest --test-dir build -R "crypto|constant_time|timecop"

# All networking/protocol tests
ctest --test-dir build -R "udp|tcp|tls|ws_|demo_protocol|motion|video|analysis|fuzz_protocol"

# All hashmap tests
ctest --test-dir build -R dense_hashmap

# Skip slow benchmarks
ctest --test-dir build -E "scaling|bench"
```

## Sanitizer Builds

### AddressSanitizer (ASAN)

Detects buffer overflows, use-after-free, double-free, memory leaks.

```bash
scripts/run_ctest_asan.sh
# or manually:
cmake -B build-asan -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_CXX_FLAGS="-fsanitize=address -fno-omit-frame-pointer" \
    -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address"
cmake --build build-asan -j8
ctest --test-dir build-asan -j4 --output-on-failure
```

### ThreadSanitizer (TSAN)

Detects data races, deadlocks, lock order violations.

```bash
scripts/run_ctest_tsan.sh
# or manually:
cmake -B build-tsan -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_CXX_FLAGS="-fsanitize=thread" \
    -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread"
cmake --build build-tsan -j8
ctest --test-dir build-tsan -j4 --output-on-failure
```

**Known TSAN false positive:** CAS2 (cmpxchg16b) operations in hashmap variants trigger TSAN warnings. This is a TSAN limitation — it cannot track 128-bit atomic instructions.

## Demo Application

The `demo_udp` application demonstrates the full sensor network pipeline.

### Desktop (single-process, all nodes)

```bash
build/examples/demo_udp all --group 224.1.1.1 --port 6000
```

### Individual nodes (separate terminals)

```bash
# Terminal 1: Decision node (receives sensor data, sends ACK/NACK)
build/examples/demo_udp decision --group 224.1.1.1 --port 6000

# Terminal 2: Sensor node (generates fake data, sends via multicast)
build/examples/demo_udp sensor --group 224.1.1.1 --port 6000 --node-id 0

# Terminal 3: Analysis node (receives geo_reports, generates AI reports)
build/examples/demo_udp analysis --group 224.1.1.1 --port 6000
```

### Verifying the demo works

1. Run `demo_udp all` — should print sensor readings, trigger events, and analysis reports
2. Ctrl+C to stop — should exit cleanly (signal handler)
3. Check for no crash, no hanging threads

## Cross-Platform Verification

```bash
# Docker: native x86_64
docker build -f docker/Dockerfile -t thetis26-test .

# Docker: ARM64
docker build -f docker/Dockerfile.arm64 -t thetis26-arm64 .

# Docker: RISC-V 32-bit
docker build -f docker/Dockerfile.rv32 -t thetis26-rv32 .

# Full CI pipeline
scripts/ci.sh              # Release + ASAN + TSAN + fuzz + formal verification
scripts/ci.sh --quick      # Release + CTest only
```

## Prerequisites

### macOS

```bash
# Required
xcode-select --install               # Clang, Make, system headers
brew install cmake ccache             # Build system + cache

# Optional: sanitizers work out of the box with Apple Clang

# Optional: static analysis
brew install llvm cppcheck
export PATH="/opt/homebrew/opt/llvm/bin:$PATH"   # add to ~/.zshrc

# Optional: formal verification (Docker-based)
brew install --cask docker

# Optional: Valgrind (TIMECOP tests) — not available on Apple Silicon
# Use Linux for Valgrind-based tests
```

### Linux (Ubuntu/Debian)

```bash
# Required
sudo apt-get update
sudo apt-get install -y build-essential cmake ccache git

# Optional: sanitizers (included with GCC/Clang)
sudo apt-get install -y clang              # preferred for TSAN

# Optional: static analysis
sudo apt-get install -y clang-tidy cppcheck

# Optional: Valgrind (TIMECOP constant-time tests)
sudo apt-get install -y valgrind

# Optional: formal verification
sudo apt-get install -y docker.io
sudo usermod -aG docker $USER

# Optional: io_uring support (kernel 5.1+)
sudo apt-get install -y liburing-dev
```

### Linux (Fedora/RHEL)

```bash
sudo dnf install -y gcc-c++ cmake ccache git
sudo dnf install -y clang clang-tools-extra cppcheck   # static analysis
sudo dnf install -y valgrind                            # TIMECOP
sudo dnf install -y liburing-devel                      # io_uring
```

### Linux (Arch)

```bash
sudo pacman -S base-devel cmake ccache git
sudo pacman -S clang cppcheck valgrind liburing
```

## Static Analysis

```bash
# Run clang-tidy (needs compile_commands.json)
cmake -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
clang-tidy -p build examples/demo_udp/*.cpp include/thetis/*.hpp

# Run cppcheck
cppcheck --enable=all --suppress=missingInclude -I include/ examples/demo_udp/
```

## Formal Verification

20 models across 5 tools, all passing:
```bash
# Via Docker (recommended)
scripts/ci.sh --models-only

# Individual models
docker build -f docker/model-check/Dockerfile.cbmc -t thetis-cbmc .
docker run thetis-cbmc
```

See `docs/formal_verification_recommendations.md` for model details.
