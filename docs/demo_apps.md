# Demo Applications

Build all demos:
```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(sysctl -n hw.ncpu)
```

All binaries are in `build/examples/`.

---

## 1. concepts_demo — Data Structure Showcase (no network)

Demonstrates C++20 concepts: one generic algorithm runs across all lock-based,
lock-free, and wait-free variants of each data structure. Zero runtime dispatch.

```bash
./build/examples/concepts_demo
```

**What it does**: Round-trip benchmarks for ring buffers (4 variants), hashmaps
(3 variants), ordered dicts (3 variants), and stacks (3 variants). Each variant
is tested with the same generic function constrained by a C++20 concept.

**Key files**: `examples/concepts_demo.cpp`, `include/thetis/concepts.hpp`

---

## 2. echo_server — UDP Echo (localhost)

Basic UDP server that receives datagrams and echoes them back. Demonstrates
`udp_socket`, `event_loop`, and async completion callbacks.

```bash
# Terminal 1: start server
./build/examples/echo_server
./build/examples/echo_server 8888    # custom port (default: 7777)

# Terminal 2: send packets
echo "hello thetis" | nc -u 127.0.0.1 7777
echo "second msg"   | nc -u 127.0.0.1 7777
```

Ctrl-C to stop.

**Key files**: `examples/echo_server.cpp`

---

## 3. demo_udp — Sensor Network Simulation

Simulated sensor network: 3 sensor nodes (temperature, humidity, camera) publish
readings over UDP multicast. A decision node aggregates and triggers. An analysis
node logs detections.

### Quickest test — all-in-one process:

```bash
./build/examples/demo_udp all
```

Spawns 5 threads (3 sensors + 1 decision + 1 analysis) communicating over
multicast on localhost. Ctrl-C to stop; prints summary stats.

### Separate processes (for multi-machine testing):

```bash
# Terminal 1: analysis node
./build/examples/demo_udp analysis

# Terminal 2: decision node
./build/examples/demo_udp decision

# Terminal 3-5: sensors
./build/examples/demo_udp sensor 0 --type temp --rate 100
./build/examples/demo_udp sensor 1 --type hum  --rate 50
./build/examples/demo_udp sensor 2 --type cam  --rate 10
```

### Options:

| Flag | Default | Description |
|------|---------|-------------|
| `--group IP` | `224.1.1.1` | Multicast group address |
| `--port N` | `6000` | Multicast port |
| `--rate N` | `50` (all), `100` (sensor) | Messages per second |
| `--type temp\|hum\|cam` | `temp` | Sensor type |
| `--ack-interval ms` | `500` | Decision node ACK interval |
| `--nack-timeout ms` | `200` | Decision node NACK timeout |

**Key files**: `examples/demo_udp/main.cpp`, `examples/demo_udp/sensor_node.hpp`,
`examples/demo_udp/decision_node.hpp`, `examples/demo_udp/analysis_node.hpp`

---

## 4. multicast_demo — Multicast Join (localhost)

Self-contained multicast sender + receiver on loopback.

```bash
./build/examples/multicast_demo
./build/examples/multicast_demo 224.1.1.1 5555    # custom group and port
```

**Key files**: `examples/multicast_demo.cpp`

---

## 5. udp_bench — UDP Throughput & Latency Benchmark

Measures packets/sec and round-trip latency.

```bash
# Throughput: server + client
# Terminal 1:
./build/examples/udp_bench server
# Terminal 2:
./build/examples/udp_bench client 127.0.0.1

# RTT latency (ping-pong):
# Terminal 1:
./build/examples/udp_bench server
# Terminal 2:
./build/examples/udp_bench ping 127.0.0.1
```

### Options:

| Syntax | Default | Description |
|--------|---------|-------------|
| `udp_bench server [port]` | `9999` | Receive and measure |
| `udp_bench client <host> [port] [N] [payload]` | `9999, 100000, 64` | Send N datagrams |
| `udp_bench ping <host> [port] [N]` | `9999, 100000` | RTT ping-pong |

**Key files**: `examples/udp_bench.cpp`

---

## 6. vdf_db — VDF Database (STM Demo)

Simulates a minimal blockchain-like system to showcase Thetis26's Software
Transactional Memory (STM) engine. This is the composability demo — it does
things that are **impossible** with lock-free data structures alone.

### What it does

1. **Genesis**: Creates N accounts, each with 10,000 balance.
2. **Submit**: 4 threads concurrently submit random transfer transactions
   (debit account A, credit account B) into a wait-free transaction pool.
3. **Produce blocks**: Each block drains up to 32 transactions from the pool
   and executes them atomically via STM. Each transfer is a single `update_tx`
   that reads two balances, checks sufficient funds, debits one, credits the
   other — all-or-nothing with automatic rollback on conflict.
4. **VDH chain**: After each block, a SHA3-256 hash chains the slot into a
   verifiable delay hash (VDH), producing a tamper-evident execution log.
5. **Results**: Prints success/fail counts, final balances (conservation of
   total supply is guaranteed by STM atomicity), and the chain hash.

### Why STM matters here

The `transfer(from, to, amount)` operation reads and writes TWO keys atomically.
With a lock-free ordered dict, you'd need to lock both keys or risk torn reads
(debit succeeds, credit fails = money vanishes). STM handles this automatically:
conflicting transactions retry, and the programmer writes sequential-looking code.

See `examples/vdf_db/state_store.hpp` for the STM composability pattern.

```bash
./build/examples/vdf_db
./build/examples/vdf_db --accounts 20 --txs 100 --slots 10 --verbose
```

### Options:

| Flag | Default | Description |
|------|---------|-------------|
| `--accounts N` | `10` | Number of accounts |
| `--txs N` | `50` | Random transactions to generate |
| `--slots N` | `5` | Number of blocks to produce |
| `--threads N` | `4` | Submitter threads |
| `--verbose` | off | Print per-slot details |

**Key files**:
- `examples/vdf_db/main.cpp` — CLI and orchestration
- `examples/vdf_db/state_store.hpp` — STM-based account store (the composability showcase)
- `examples/vdf_db/executor.hpp` — Block executor (runs txs against state via STM)
- `examples/vdf_db/node.hpp` — Node: ties together state, tx pool, executor, VDH chain

---

## 7. binance_orderbook — Live Market Data (requires internet)

Connects to Binance WebSocket API and prints best bid/offer in real time.

```bash
./build/examples/binance_orderbook
./build/examples/binance_orderbook ETHUSDT    # custom symbol (default: BTCUSDT)
```

Requires: internet access, system CA certificates.

**Key files**: `examples/cex_ws/binance_orderbook.cpp`

---

## 8. arb_demo — Arbitrage Detection

Simulated cross-exchange arbitrage: two CEX feed nodes (Binance + Kraken)
send order book updates to a central arbitrage detector via UDP multicast.
The central node compares bid/ask across exchanges and prints when prices
cross (arbitrage opportunity).

```bash
# Easiest: all-in-one (central + 2 feeds in one process)
./build/examples/arb_demo all

# Or separately across terminals:
# Terminal 1: central node (listens for price updates, detects arbitrage)
./build/examples/arb_demo central

# Terminal 2: Binance feed (simulated)
./build/examples/arb_demo feed binance

# Terminal 3: Kraken feed (simulated)
./build/examples/arb_demo feed kraken
```

No internet required — the feeds are simulated with synthetic prices.
Uses UDP multicast `239.1.1.1:30001`.

**Key files**: `examples/cex_arb/arb_demo.cpp`

---

## 9. ESP32 — Embedded Runtime Validation (cross-compile)

Not a desktop demo — this is an **ESP-IDF firmware** that validates Thetis data
structures on ESP32 microcontrollers. Tests lock-free hashmaps, skip lists,
stacks, ring buffers, pool allocator, and UDP networking types on:

- **ESP32-C3**: RISC-V RV32IMC, single-core, no A extension (uses lr.w/sc.w)
- **ESP32-S3**: Xtensa LX7, dual-core

### Via Docker + QEMU (no hardware needed):

```bash
# ESP32-C3 (RISC-V)
docker build -f docker/Dockerfile.esp32 -t thetis26-esp32 .
docker run --rm thetis26-esp32

# ESP32-S3 (Xtensa)
docker build -f docker/Dockerfile.esp32-s3 -t thetis26-esp32s3 .
docker run --rm thetis26-esp32s3
```

Note: QEMU emulation is 50-100x slower than real hardware.

### Via ESP-IDF (local toolchain + physical board):

```bash
cd examples/esp32
idf.py set-target esp32c3    # or esp32s3
idf.py build
idf.py flash                 # requires ESP32 connected via USB
idf.py monitor               # serial output
```

### Via QEMU (local, no Docker):

```bash
cd examples/esp32
./run_qemu.sh
```

### What it tests:

| Test | What it validates |
|------|-------------------|
| `dense_hashmap_v6` | Pointer-to-pair design works on RV32 (no CAS2/cmpxchg16b) |
| `dense_hashmap_lf` | Lock-free CAS loop on 32-bit atomics |
| `stack_lf` | Treiber stack on RV32 lr.w/sc.w |
| `ordered_dict_lf` | Skip list on RV32 |
| `pool_allocator` | Fixed-size pool for embedded (no malloc in hot path) |
| `ring_buffer_spsc` | SPSC queue on single-core (memory ordering matters) |
| `UDP types` | Endpoint, completion, event_loop instantiate on lwIP backend |

**Key files**: `examples/esp32/main/main.cpp`, `examples/esp32/run_qemu.sh`

---

## 10. Android Sensor App — Real Camera/Audio over UDP Multicast

Android app that turns a phone into a real sensor node in the `demo_udp`
architecture. It captures live camera frames (JPEG via Camera2) or audio
(PCM via AudioRecord), chunks the data, AEAD-encrypts it, and multicasts
it over UDP — using the same native C++ Thetis sensor_node via JNI.

This is the mobile version of `demo_udp sensor 0 --type cam`, but using
real hardware instead of synthetic data.

### Requires a server on the same LAN

The phone sends multicast to `224.1.1.1:6000`. You need the decision node
(and optionally the analysis node) running on a machine on the same WiFi:

```bash
# On your Mac/Linux (same WiFi as the phone):
./build/examples/demo_udp decision

# Optional — see detections and snapshots:
./build/examples/demo_udp analysis
```

### Build and install

```bash
cd android

# Build debug APK
./gradlew assembleDebug

# Install on connected device (USB or wireless ADB)
./gradlew installDebug

# Run instrumented tests
./gradlew connectedAndroidTest
```

Requires: Android SDK, Java 17+, a device or emulator connected via ADB.
The APK is at `android/app/build/outputs/apk/debug/app-debug.apk`.

### Usage

1. Start the decision node on your Mac: `./build/examples/demo_udp decision`
2. Launch the app on the phone
3. Select mode: **camera** or **audio** (tap "Mode" to cycle)
4. Tap **Start Sensor** — grants camera/mic permission on first run
5. The phone multicasts sensor data; the decision node shows incoming messages
6. Tap **Stop Sensor** to stop

The app runs a foreground service with a WiFi multicast lock (required by
Android to receive/send multicast on WiFi).

### Architecture

```
Phone (Android)                    Mac/Linux (same WiFi)
┌─────────────┐                   ┌──────────────────┐
│ Camera2 API │──JPEG──┐          │ demo_udp decision│
│ AudioRecord │──PCM───┤          │   (aggregates,   │
└─────────────┘        │          │    triggers,     │
                       ▼          │    sends ACK/NACK)│
              ┌────────────┐      └────────┬─────────┘
              │SensorBridge│               │
              │  (JNI)     │               │
              │  ┌─────────┤    multicast  │
              │  │ native  │───UDP 224.1.1.1:6000───►
              │  │sensor_  │◄──NACK/ACK────┘
              │  │ node    │
              └──┴─────────┘
```

**Key files**:
- `android/app/src/main/java/com/thetis/sensor/MainActivity.kt` — UI + permissions
- `android/app/src/main/java/com/thetis/sensor/SensorBridge.kt` — JNI bridge
- `android/app/src/main/java/com/thetis/sensor/CameraSource.kt` — Camera2 capture
- `android/app/src/main/java/com/thetis/sensor/AudioSource.kt` — AudioRecord capture
