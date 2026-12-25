# Cross-build environment for airsvc (aarch64, static).
FROM debian:trixie
ARG DEBIAN_FRONTEND=noninteractive
RUN dpkg --add-architecture arm64 && apt-get update && apt-get install -y --no-install-recommends \
        make gcc-aarch64-linux-gnu libc6-dev:arm64 libsqlite3-dev:arm64 \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
