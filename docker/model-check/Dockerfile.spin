# SPIN model checker (6.5.2 via apt)
# LTL temporal logic verification for protocol models.
#
# Build:  docker build -f docker/model-check/Dockerfile.spin -t thetis-mc-spin .
# Run:    docker run --rm thetis-mc-spin -c "cd /src/models/spin && spin -a insert_progress.pml && cc -O2 -o pan pan.c && ./pan -a"
# Shell:  docker run --rm -it thetis-mc-spin bash

FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    spin \
    build-essential \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY models/spin/ /src/models/spin/

RUN spin -V 2>&1 | head -1

ENTRYPOINT ["/bin/bash"]
