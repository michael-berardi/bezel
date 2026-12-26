# tests/windows/Dockerfile plus a guest-only i386 interpreter, for Linack on Arm.
FROM debian:trixie-slim
COPY with-i386 /usr/local/bin/with-i386
RUN chmod 755 /usr/local/bin/with-i386 && dpkg --add-architecture i386 && dpkg --add-architecture arm64 && apt-get update \
    && cd /tmp && apt-get download qemu-user:arm64 && dpkg -x qemu-user_*_arm64.deb /opt/i386 && rm qemu-user_*.deb \
    && find /opt/i386 -type f ! -name qemu-i386 -delete && dpkg --remove-architecture arm64 && apt-get update
RUN with-i386 apt-get install -y --no-install-recommends wine64 wine xvfb xauth ca-certificates curl cabextract
RUN with-i386 apt-get install -y --no-install-recommends wine32:i386 && rm -rf /var/lib/apt/lists/*
COPY wine.c /opt/i386/wine.c
RUN apt-get update && with-i386 apt-get install -y --no-install-recommends tcc:i386 libc6-dev:i386 binutils && rm -rf /var/lib/apt/lists/* \
    && L=/usr/lib/i386-linux-gnu && with-i386 tcc -c -o /tmp/wine.o /opt/i386/wine.c \
    && ld -m elf_i386 -Ttext-segment=0x7d000000 -dynamic-linker /lib/ld-linux.so.2 -o /usr/lib/wine/wine $L/crt1.o $L/crti.o /tmp/wine.o -L$L -lc $L/crtn.o
ENV WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" HOME=/root
RUN with-i386 sh -c 'xvfb-run -a wineboot -i && wineserver -w && test -e /root/.wine/drive_c/windows/syswow64/ntdll.dll'
