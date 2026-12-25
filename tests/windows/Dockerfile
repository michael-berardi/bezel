# SPDX-License-Identifier: Apache-2.0
# Wine and a display for tests/windows/run.sh: docker build -t bezel-windows-wine tests/windows
# Setup programs are 32-bit. On an Arm computer, first: docker run --privileged --rm tonistiigi/binfmt --install 386,amd64
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends wine64 wine xvfb xauth ca-certificates curl cabextract
RUN dpkg --add-architecture i386 && apt-get update && apt-get install -y --no-install-recommends wine32:i386 \
    && rm -rf /var/lib/apt/lists/*
ENV WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" HOME=/root
RUN xvfb-run -a wineboot -i && wineserver -w && test -e /root/.wine/drive_c/windows/syswow64/ntdll.dll
