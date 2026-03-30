FROM ubuntu:24.04

ARG DEBIAN_FRONTEND=noninteractive

# ── Core build tools ────────────────────────────────────────────────────────
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    ninja-build \
    ccache \
    clang \
    clang-tidy \
    gdb \
    lldb \
    llvm \
    gcovr \
    linux-tools-generic \
    git \
    curl \
    ca-certificates \
    pkg-config \
    && rm -rf /var/lib/apt/lists/*

# ── io_uring backend ───────────────────────────────────────────────────────
RUN apt-get update && apt-get install -y --no-install-recommends \
    liburing-dev \
    && rm -rf /var/lib/apt/lists/*

# ── DPDK backend (--no-pci virtual PMD mode) ──────────────────────────────
# Optional: set INSTALL_EXOTIC_BACKENDS=0 to skip DPDK/XDP (e.g. in VMs
# without hugepages or real NICs where these backends cannot run anyway).
ARG INSTALL_EXOTIC_BACKENDS=1
RUN if [ "$INSTALL_EXOTIC_BACKENDS" = "1" ]; then \
        apt-get update && apt-get install -y --no-install-recommends \
            dpdk dpdk-dev libdpdk-dev libnuma-dev \
        && rm -rf /var/lib/apt/lists/*; \
    else \
        echo "Skipping DPDK packages (INSTALL_EXOTIC_BACKENDS=0)"; \
    fi

# ── XDP / eBPF backend ───────────────────────────────────────────────────
RUN if [ "$INSTALL_EXOTIC_BACKENDS" = "1" ]; then \
        apt-get update && apt-get install -y --no-install-recommends \
            libbpf-dev libxdp-dev libelf-dev linux-headers-generic \
        && rm -rf /var/lib/apt/lists/*; \
    else \
        echo "Skipping XDP/eBPF packages (INSTALL_EXOTIC_BACKENDS=0)"; \
    fi

# ── ARM64 cross-compilation (when running on x86_64) ─────────────────────
# On native ARM64 (Apple Silicon Docker), these provide x86_64 cross tools.
# On x86_64, they provide ARM64 cross tools. Both are useful.
RUN apt-get update && apt-get install -y --no-install-recommends \
    qemu-user-static \
    && rm -rf /var/lib/apt/lists/*

# Install cross-compiler matching the host arch
RUN apt-get update && \
    if [ "$(dpkg --print-architecture)" = "arm64" ]; then \
        apt-get install -y --no-install-recommends g++-x86-64-linux-gnu; \
    else \
        apt-get install -y --no-install-recommends g++-aarch64-linux-gnu; \
    fi && rm -rf /var/lib/apt/lists/*

# ── Sanitizer support (ASAN/TSAN) ────────────────────────────────────────
# Clang sanitizer runtimes are included with clang package above.
# For GCC sanitizers:
RUN apt-get update && apt-get install -y --no-install-recommends \
    libasan8 \
    libtsan2 \
    libubsan1 \
    && rm -rf /var/lib/apt/lists/*

# ── Formal verification tools ──────────────────────────────────────────────
RUN apt-get update && apt-get install -y --no-install-recommends \
    spin \
    && rm -rf /var/lib/apt/lists/*

# ── FlameGraph tools ─────────────────────────────────────────────────────
RUN git clone --depth 1 https://github.com/brendangregg/FlameGraph.git /opt/FlameGraph \
    && ln -s /opt/FlameGraph/stackcollapse-perf.pl /usr/local/bin/ \
    && ln -s /opt/FlameGraph/flamegraph.pl /usr/local/bin/

ENV PATH="/opt/FlameGraph:${PATH}"
