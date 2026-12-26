# SPDX-License-Identifier: Apache-2.0
# Ubuntu 22.04 baseline for building and testing Bezel on Linux (GTK3 + WebKit2GTK 4.1).
# Build context must include clack.tar (e.g. from `git archive HEAD` of Clack).
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive

COPY provision.sh clack.tar /tmp/
RUN sh /tmp/provision.sh /tmp/clack.tar && rm /tmp/provision.sh /tmp/clack.tar

WORKDIR /work
ENV CLACK=/usr/local/bin/clack
ENV CLACK_RUNTIME=/usr/local/share/clack/runtime
ENV NO_AT_BRIDGE=1
