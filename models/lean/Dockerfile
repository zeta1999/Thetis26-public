# Lean 4 formal verification
# Build: docker build -f models/lean/Dockerfile -t thetis-lean .
# Run:   docker run --rm thetis-lean
FROM ubuntu:24.04

RUN apt-get update && apt-get install -y --no-install-recommends \
    curl git ca-certificates && \
    rm -rf /var/lib/apt/lists/*

# Install elan (Lean version manager)
RUN curl -sSf https://raw.githubusercontent.com/leanprover/elan/master/elan-init.sh | \
    bash -s -- -y --default-toolchain none
ENV PATH="/root/.elan/bin:${PATH}"

WORKDIR /work
COPY models/lean/ /work/

# Download toolchain + build proofs
RUN lake build

CMD ["lake", "build"]
