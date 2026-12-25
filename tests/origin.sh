#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# An app that moves to Bezel keeps its saved page data: the same bundle id and
# `[app] origin` find what the old shell wrote. A stand-in for that shell
# (tests/other_shell.m) writes under a bundle id made up for this run, two Bezel
# builds read it, and the data folders of that id are removed. Nothing is shown:
# the apps run under bench/window_probe (macOS).
set -euo pipefail
cd "$(dirname "$0")/.."
[[ $(uname -s) == Darwin ]] || { echo 'SKIP saved page data: macOS only'; exit 0; }
B="$PWD/build/bezel"
export BEZEL_NO_UPDATE_CHECK=1
tmp=$(mktemp -d /tmp/bezel-origin.XXXXXX)
id="dev.bezel.throwaway.p$$r$RANDOM$RANDOM"
# Only ever the folders named after the id made above.
cleanup() {
    for dir in WebKit Caches HTTPStorages "Application Support"; do
        rm -rf "$HOME/Library/$dir/$id"
    done
    rm -rf "$HOME/Library/HTTPStorages/$id.binarycookies" "$HOME/Library/Saved Application State/$id.savedState"
    defaults delete "$id" >/dev/null 2>&1 || true
    rm -rf "$tmp"
}
trap cleanup EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }
[[ ! -e "$HOME/Library/WebKit/$id" ]] || fail "$id already has data"

clang -O2 -Wall -framework ApplicationServices -o "$tmp/probe" bench/window_probe.c
clang -dynamiclib -O2 -fobjc-arc -Wall -framework Cocoa -framework WebKit -o "$tmp/shim.dylib" bench/window_shim.m

# A program in a hand-made bundle: macOS names the data folder after the id.
bundle() {
    mkdir -p "$tmp/$1.app/Contents/MacOS"
    cat >"$tmp/$1.app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleIdentifier</key><string>$id</string>
<key>CFBundleExecutable</key><string>app</string>
<key>CFBundlePackageType</key><string>APPL</string>
</dict></plist>
PLIST
}
bundle old
clang -O2 -fobjc-arc -Wall -Wextra -Wno-unused-parameter -framework Cocoa -framework WebKit \
    -o "$tmp/old.app/Contents/MacOS/app" tests/other_shell.m

mkdir -p "$tmp/src/web"
cat >"$tmp/src/plugin.c" <<'C'
#include "bezel_platform.h"
#include <stdio.h>
#include <stdlib.h>
char *bezel_app_ipc(const char *cmd, const char *payload) {
    const char *path = getenv("BEZEL_TEST_REPORT");
    FILE *f = path ? fopen(path, "w") : NULL;
    (void)cmd;
    if (f) { fputs(payload, f); fclose(f); }
    return NULL;
}
void bezel_app_shutdown(void) {}
C
echo '<!doctype html><body style="font:20vw system-ui">new<script src="app.js"></script>' >"$tmp/src/web/index.html"
cat >"$tmp/src/web/app.js" <<'JS'
const saved = () => new Promise(done => {
  const open = indexedDB.open('app', 1);
  open.onupgradeneeded = () => open.result.createObjectStore('s');
  open.onsuccess = () => {
    const get = open.result.transaction('s').objectStore('s').get('layout');
    get.onsuccess = () => done(get.result || null);
  };
});
saved().then(layout => bezel.invoke('native.report', [location.origin, localStorage.getItem('theme'), layout]));
JS
build() { # name, extra [app] line
    printf '[app]\nname = "Moved"\n%s\n[security]\ncapabilities = ["native:report"]\n[native]\nc_sources = ["plugin.c"]\n' "$2" >"$tmp/src/bezel.toml"
    bundle "$1"
    "$B" build --no-bundle -o "$tmp/$1.app/Contents/MacOS/app" "$tmp/src" >/dev/null
}
build new 'origin = "tauri://localhost"'
build plain ''

run() { BEZEL_TEST_REPORT="$tmp/$1.report" "$tmp/probe" 3000 "$tmp/shim.dylib" "$tmp/$1.app/Contents/MacOS/app" >"$tmp/$1.json" 2>"$tmp/log" || { cat "$tmp/log"; fail "$1 did not launch"; }; }
run old
[[ -d "$HOME/Library/WebKit/$id" ]] || fail 'the old shell saved nothing under its bundle id'
run plain
got=$(cat "$tmp/plain.report")
[[ $got == '["bezel://app",null,null]' ]] || fail "at bezel://app the data should not be there: $got"
run new
got=$(cat "$tmp/new.report")
[[ $got == '["tauri://localhost","kept-localhost",{"windows":[1,2]}]' ]] || fail "saved data was not found: $got"
cleanup
[[ ! -e "$HOME/Library/WebKit/$id" ]] || fail 'the throwaway data folder is still there'
echo 'PASS saved page data: localStorage and IndexedDB of another shell, read at tauri://localhost under the same bundle id'
