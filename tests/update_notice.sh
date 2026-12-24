#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# The update notice of built apps: logic against a local feed (macOS, Linux),
# then the notice script, copied to $1 when given. No network.
set -euo pipefail
cd "$(dirname "$0")/.."
export CLACK="${CLACK:-$HOME/.local/bin/clack}"
runtime="${CLACK_RUNTIME:-$HOME/.local/share/clack/runtime}"
tmp=$(mktemp -d /tmp/bezel-notice.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
if [[ $(uname -s) == Darwin ]]; then
    platform=(-x objective-c -fobjc-arc platform/macos/bezel_macos.m -x none -framework Cocoa -framework WebKit
        -framework JavaScriptCore -framework UniformTypeIdentifiers)
else
    read -ra gtk <<<"$(pkg-config --cflags --libs gtk+-3.0 webkit2gtk-4.1)"
    platform=(platform/linux/bezel_linux.c "${gtk[@]}" -lpthread)
fi
cc -g -O1 -fsanitize=address,undefined -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -DBEZEL_UPDATE_NOTICE=1 \
    -Iplatform -I"$runtime" -o "$tmp/unit" tests/update_notice.c "$runtime/clack_rt.c" "${platform[@]}"
ASAN_OPTIONS=detect_leaks=0 "$tmp/unit" "$tmp"
if [[ -n ${1:-} ]]; then cp "$tmp/notice.js" "$1"; fi
