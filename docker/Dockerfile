# Stage 1: Build + Test
FROM debian:bookworm-slim AS builder

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    cmake \
    ninja-build \
    ccache \
    ca-certificates \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

RUN --mount=type=cache,target=/src/build/.ccache \
    cmake -B build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_CXX_COMPILER_LAUNCHER="ccache" \
        -DTHETIS_BUILD_CEX=OFF \
    && cmake --build build -j$(nproc)

RUN cd build && ctest --output-on-failure -j$(nproc) --timeout 120 \
    --exclude-regex "scaling|fuzz|constant_time|ring_buffer_v4|ring_buffer_lrq|wf_verifier"

# Stage 2: Lean test image with binaries only
FROM debian:bookworm-slim AS runtime

RUN apt-get update && apt-get install -y --no-install-recommends \
    libstdc++6 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

# Copy test binaries
COPY --from=builder /src/build/tests/test_* /app/

ENTRYPOINT ["/bin/bash"]
