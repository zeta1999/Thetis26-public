# io_uring & DPDK Setup Guide

Installation and build instructions for Thetis26's high-performance UDP backends.

---

## 1. io_uring Backend

### What it provides

The io_uring backend replaces the default epoll backend on Linux. It offers:
- Reduced syscall count (SQ batching — multiple ops per `io_uring_enter`)
- True completion-based I/O (no readiness→recv two-step)
- Future path to multishot receive, NAPI busy polling, and provided buffers

### Requirements

- **Linux kernel 5.1+** (5.11+ recommended for full features)
- **liburing** (userspace wrapper for io_uring syscalls)

### Install

#### Ubuntu / Debian

```bash
sudo apt-get update
sudo apt-get install liburing-dev

# Verify
pkg-config --libs liburing
# Expected output: -luring
```

#### Fedora / RHEL / CentOS

```bash
sudo dnf install liburing-devel
```

#### Arch Linux

```bash
sudo pacman -S liburing
```

#### From source (latest, if distro package is too old)

```bash
git clone https://github.com/axboe/liburing.git
cd liburing
./configure --prefix=/usr/local
make -j$(nproc)
sudo make install
sudo ldconfig
```

### Build Thetis26 with io_uring

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

CMake auto-detects liburing via pkg-config. Check the output for:
```
-- Thetis net backend: iouring
```

If you see `epoll` instead, liburing was not found. Verify:
```bash
pkg-config --modversion liburing   # should print version (e.g., 2.5)
```

### Verify the backend at runtime

```bash
build/examples/udp_bench server 9999
# First line will show: Thetis X.Y — udp_bench (io_uring)
```

### Kernel feature matrix

| Feature | Min kernel | io_uring op | Status in Thetis |
|---------|-----------|-------------|-----------------|
| sendmsg/recvmsg | 5.3 | `IORING_OP_SENDMSG/RECVMSG` | Implemented |
| Provided buffers | 5.7 | `IOSQE_BUFFER_SELECT` | Planned |
| Zero-copy send | 6.0 | `IORING_OP_SEND_ZC` | Planned (>10KB payloads only) |
| Multishot recvmsg | 6.0 | `IORING_OP_RECVMSG` + `IOSQE_MULTISHOT` | Planned |
| NAPI busy polling | 6.3 | `IORING_REGISTER_NAPI` | Planned |
| Zero-copy receive | 6.15 | `io_uring_prep_recv_zc` | Future |

### Benchmarking: io_uring vs epoll

Build and benchmark with each backend:

```bash
# io_uring (with liburing-dev installed)
cmake -B build-iouring -DCMAKE_BUILD_TYPE=Release
cmake --build build-iouring -j$(nproc)

# Epoll (uninstall liburing-dev temporarily, or use a separate machine)
sudo apt-get remove liburing-dev
cmake -B build-epoll -DCMAKE_BUILD_TYPE=Release
cmake --build build-epoll -j$(nproc)
sudo apt-get install liburing-dev  # reinstall after

# Run benchmarks
build-iouring/tests/test_udp_bench
build-epoll/tests/test_udp_bench

# Machine-to-machine throughput
# Machine A:
build-iouring/examples/udp_bench server 9999
# Machine B:
build-iouring/examples/udp_bench client <A-ip> 9999 100000 64
```

### Kernel tuning for io_uring

```bash
# Increase io_uring memory limit (default may be too low for large rings)
# Check current limit:
cat /proc/sys/kernel/io_uring_memlock_size 2>/dev/null || echo "default"

# Increase socket buffers (both machines for network benchmarks)
sudo sysctl -w net.core.rmem_max=16777216
sudo sysctl -w net.core.wmem_max=16777216
sudo sysctl -w net.core.rmem_default=4194304
sudo sysctl -w net.core.wmem_default=4194304

# Enable NAPI busy polling (reduces latency on supported NICs)
sudo sysctl -w net.core.busy_read=50
sudo sysctl -w net.core.busy_poll=50
```

---

## 2. DPDK Backend

### What it provides

DPDK (Data Plane Development Kit) bypasses the kernel networking stack entirely,
providing direct NIC access from userspace. It offers:
- 10-15 Mpps per core (vs 1-3 Mpps for kernel sockets)
- 2-5 us RTT latency (vs 10-50 us for kernel sockets)
- Zero syscalls on the data path
- Zero-copy via DMA scatter-gather

### When to use DPDK vs io_uring

| Scenario | Recommendation |
|----------|---------------|
| General-purpose UDP/multicast | io_uring |
| Development and testing | io_uring (or epoll) |
| Sub-5 us latency required | DPDK |
| Dedicated network appliance | DPDK |
| Standard NIC, no special setup | io_uring |
| PMD-supported NIC, dedicated cores available | DPDK |
| Need tcpdump/iptables/ss to work | io_uring (DPDK bypasses all of these) |
| Container/Docker deployment | io_uring (DPDK needs `--privileged` + hugepages) |

### Requirements

- **Linux** (x86_64 or ARM64)
- **DPDK 23.11+ LTS** (or 24.x/25.x)
- **Hugepages** (2 MB or 1 GB)
- **NUMA-aware memory** (libnuma, recommended for multi-socket systems)
- **VFIO or UIO kernel module** (for physical NIC passthrough)
- **PMD-supported NIC** (for production; virtual PMDs available for development)

### Install

#### Ubuntu 24.04 (from apt — DPDK 23.11)

```bash
# Core DPDK libraries and headers
sudo apt-get update
sudo apt-get install dpdk-dev libdpdk-dev

# NUMA support (recommended)
sudo apt-get install libnuma-dev

# Kernel headers (for VFIO module)
sudo apt-get install linux-headers-$(uname -r)

# Verify
pkg-config --libs libdpdk
# Expected: long list of -lrte_* libraries
```

#### Fedora / RHEL

```bash
sudo dnf install dpdk-devel numactl-devel
```

#### From source (latest release)

```bash
# Build dependencies
sudo apt-get install meson ninja-build python3-pyelftools libnuma-dev \
    python3-pip pkg-config

# Clone and build
git clone https://github.com/DPDK/dpdk.git
cd dpdk
git checkout v23.11.4  # or latest LTS tag

meson setup build
ninja -C build
sudo ninja -C build install
sudo ldconfig

# Verify
pkg-config --modversion libdpdk
```

### System Setup

#### Hugepages (required)

```bash
# Allocate 1024 × 2MB hugepages (2 GB total) — persistent across reboots
echo 'vm.nr_hugepages=1024' | sudo tee -a /etc/sysctl.d/hugepages.conf
sudo sysctl -p /etc/sysctl.d/hugepages.conf

# Or allocate temporarily (lost on reboot)
echo 1024 | sudo tee /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages

# Mount hugepage filesystem (usually auto-mounted on Ubuntu)
sudo mkdir -p /dev/hugepages
sudo mount -t hugetlbfs none /dev/hugepages 2>/dev/null || true

# Verify
cat /proc/meminfo | grep HugePages_
# Expected: HugePages_Total: 1024, HugePages_Free: 1024
```

#### VFIO setup (for physical NIC passthrough)

```bash
# Load VFIO module
sudo modprobe vfio-pci

# Find your NIC's PCI address
lspci | grep -i ethernet
# Example output: 0000:03:00.0 Ethernet controller: Intel ...

# Bind NIC to VFIO (WARNING: this takes the NIC away from the kernel!)
# Only do this on a NIC you don't need for SSH/management
sudo dpdk-devbind.py --bind=vfio-pci 0000:03:00.0

# Check binding status
dpdk-devbind.py --status
```

#### Development without physical NIC (virtual PMDs)

For development and testing, DPDK provides virtual devices that require
**no physical NIC** and **no VFIO**:

```bash
# net_ring: software FIFO, no hardware at all
./dpdk-app --no-pci --vdev 'net_ring0' --in-memory

# net_pcap: read/write pcap files
./dpdk-app --no-pci --vdev 'net_pcap0,rx_pcap=input.pcap,tx_pcap=output.pcap'

# net_null: /dev/null for benchmarking packet processing overhead
./dpdk-app --no-pci --vdev 'net_null0' --in-memory
```

The `--in-memory` flag eliminates the need to mount hugepage filesystem,
simplifying the setup for development.

### Build Thetis26 with DPDK

```bash
# Once libdpdk is installed and pkg-config finds it:
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

Expected output:
```
-- Thetis net backend: iouring    (primary)
-- Thetis DPDK backend: found     (optional, for dpdk_bench)
```

### Docker with DPDK

```bash
# Minimal Docker setup with virtual PMDs (no physical NIC)
docker run --rm \
  -v /dev/hugepages:/dev/hugepages \
  --ulimit memlock=-1 \
  thetis26-dpdk \
  --no-pci --vdev 'net_ring0' --in-memory

# Full setup with physical NIC passthrough
docker run --rm --privileged \
  -v /dev/hugepages:/dev/hugepages \
  -v /dev/vfio:/dev/vfio \
  thetis26-dpdk
```

For non-privileged Docker with specific capabilities:
```bash
docker run --rm \
  --cap-add=SYS_RAWIO \
  --cap-add=IPC_LOCK \
  --cap-add=SYS_ADMIN \
  --device /dev/vfio/vfio \
  --device /dev/vfio/0 \
  -v /dev/hugepages:/dev/hugepages \
  thetis26-dpdk
```

---

## 3. Quick Reference

### What to install for each use case

| Use case | Install | Backend |
|----------|---------|---------|
| Default (works everywhere) | Nothing | epoll |
| Better Linux performance | `liburing-dev` | io_uring |
| Maximum performance (dedicated NIC) | `libdpdk-dev libnuma-dev` + hugepages | DPDK |
| macOS/FreeBSD development | Nothing | kqueue |
| ESP32/FreeRTOS | ESP-IDF toolchain | lwIP |

### Verify your setup

```bash
# Check which backend Thetis built with
cmake -B build -DCMAKE_BUILD_TYPE=Release 2>&1 | grep "Thetis net backend"

# Check kernel io_uring support
cat /proc/version   # needs 5.1+

# Check hugepages for DPDK
grep HugePages /proc/meminfo

# Check DPDK NIC binding
dpdk-devbind.py --status 2>/dev/null || echo "dpdk-devbind not installed"
```

### Troubleshooting

| Problem | Solution |
|---------|----------|
| CMake says `epoll` despite liburing installed | Run `pkg-config --libs liburing` — if it fails, check `PKG_CONFIG_PATH` |
| `io_uring_queue_init` fails at runtime | Kernel too old (need 5.1+) or RLIMIT_MEMLOCK too low (`ulimit -l`) |
| DPDK `rte_eal_init` fails | Missing hugepages, or run as root, or use `--in-memory --no-pci` |
| DPDK `No probed ethernet devices` | Use `--vdev 'net_ring0'` for development, or bind a NIC via `dpdk-devbind.py` |
| Docker DPDK: `cannot allocate memory` | Mount hugepages: `-v /dev/hugepages:/dev/hugepages --ulimit memlock=-1` |
