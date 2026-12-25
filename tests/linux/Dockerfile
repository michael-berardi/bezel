# SPDX-License-Identifier: Apache-2.0
# Ubuntu 22.04 baseline for building and testing Bezel on Linux (GTK3 + WebKit2GTK 4.1).
# Build context must include clack.tar (e.g. from `git archive HEAD` of Clack).
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    ca-certificates \
    curl \
    dbus-x11 \
    desktop-file-utils \
    file \
    fonts-dejavu-core \
    git \
    libayatana-appindicator3-1 \
    libcurl4-openssl-dev \
    libgtk-3-dev \
    libwebkit2gtk-4.1-dev \
    pkg-config \
    python3 \
    squashfs-tools \
    xauth \
    xdg-utils \
    xvfb \
    && rm -rf /var/lib/apt/lists/*

# Build and install Clack from the provided source archive.
COPY clack.tar /tmp/clack.tar
RUN mkdir -p /tmp/clack-src \
    && tar -xf /tmp/clack.tar -C /tmp/clack-src \
    && cd /tmp/clack-src \
    && make -j4 install PREFIX=/usr/local \
    && rm -rf /tmp/clack-src /tmp/clack.tar

# Pre-fetch and verify the pinned AppImage type-2 runtime (20251108, MIT).
RUN arch="$(uname -m)" \
    && case "$arch" in \
         x86_64)  sha="2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d" ;; \
         aarch64) sha="00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444" ;; \
         *) echo "unsupported arch: $arch" >&2; exit 1 ;; \
       esac \
    && mkdir -p /usr/local/share/bezel/appimage \
    && curl -fsSL "https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-${arch}" \
         -o "/usr/local/share/bezel/appimage/runtime-${arch}" \
    && echo "${sha}  /usr/local/share/bezel/appimage/runtime-${arch}" | sha256sum -c - \
    && chmod 0644 "/usr/local/share/bezel/appimage/runtime-${arch}"

WORKDIR /work
ENV CLACK=/usr/local/bin/clack
ENV CLACK_RUNTIME=/usr/local/share/clack/runtime
ENV NO_AT_BRIDGE=1
