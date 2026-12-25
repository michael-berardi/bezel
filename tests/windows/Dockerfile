# SPDX-License-Identifier: Apache-2.0
# Wine and a display for tests/windows/run.sh: docker build -t bezel-windows-wine tests/windows
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    wine64 wine xvfb xauth ca-certificates python3 curl cabextract \
    && rm -rf /var/lib/apt/lists/*
ENV WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" HOME=/root
RUN xvfb-run -a wineboot -i && wineserver -w
