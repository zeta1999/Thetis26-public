# TLA+ TLC model checker (v1.8.0)
# Java-based — lightweight image.
#
# Build:  docker build -f docker/model-check/Dockerfile.tla -t thetis-mc-tla .
# Run:    docker run --rm thetis-mc-tla tlc models/tla/hashmap_insert.tla
# Shell:  docker run --rm -it thetis-mc-tla bash

FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive
ARG TLC_VER=v1.8.0

RUN apt-get update && apt-get install -y --no-install-recommends \
    openjdk-21-jre-headless \
    wget \
    ca-certificates \
    && rm -rf /var/lib/apt/lists/*

RUN mkdir -p /opt/tlaplus && \
    wget -q "https://github.com/tlaplus/tlaplus/releases/download/${TLC_VER}/tla2tools.jar" \
        -O /opt/tlaplus/tla2tools.jar

RUN printf '#!/bin/sh\njava -cp /opt/tlaplus/tla2tools.jar tlc2.TLC "$@"\n' > /usr/local/bin/tlc && \
    chmod +x /usr/local/bin/tlc && \
    printf '#!/bin/sh\njava -cp /opt/tlaplus/tla2tools.jar pcal.trans "$@"\n' > /usr/local/bin/pcal && \
    chmod +x /usr/local/bin/pcal

WORKDIR /src
COPY models/tla/ /src/models/tla/

RUN echo "TLC: ${TLC_VER}" && java -version 2>&1 | head -1

ENTRYPOINT ["/bin/bash"]
