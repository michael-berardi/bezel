#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Windows, events, drops, menus, permissions, recovery, single instance and
# restart (macOS), then the same settings through bezel.toml. Headless only:
# nothing is shown.
set -euo pipefail
cd "$(dirname "$0")/.."
[[ $(uname -s) == Darwin ]] || { echo 'SKIP desktop features: macOS only'; exit 0; }
B="$PWD/build/bezel"
tmp=$(mktemp -d /tmp/bezel-desktop.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }

clang -g -O1 -fobjc-arc -Wall -Wextra -Wno-unused-parameter -Wno-overlength-strings -DBEZEL_SESSION_WAIT=2 -Iplatform \
    -framework Cocoa -framework WebKit -framework JavaScriptCore -framework UniformTypeIdentifiers \
    -o "$tmp/desktop" tests/desktop_macos.m
checks=$("$tmp/desktop" api 2>"$tmp/log") || { cat "$tmp/log"; exit 1; }
echo "PASS desktop: $checks page checks of windows, permissions, events, drops, menus, links and media"
got=$("$tmp/desktop" many 2>"$tmp/log") || { cat "$tmp/log"; exit 1; }
echo "PASS large replies: 10000 leave nothing behind; MB of app and page before and after: $got"
"$tmp/desktop" recover 2>"$tmp/log" || { cat "$tmp/log"; exit 1; }
got=$("$tmp/desktop" single "bezel.test.$$" 2>"$tmp/log") || { cat "$tmp/log"; exit 1; }
[[ $got == '["single","bezel.test.'$$'","--open","a file \"x\".txt"]' ]] || fail "second instance sent <$got>"
echo 'PASS single instance: the second one exits and hands over its arguments'
# The pipe stays open until the restarted process has ended.
got=$("$tmp/desktop" restart "$tmp/marker" 2>"$tmp/log" | cat)
[[ $got == restarted ]] || { cat "$tmp/log"; fail "restart gave <$got>"; }
echo 'PASS restart: a new process starts once the old one is gone'
"$tmp/desktop" restarts "$tmp/starts" 2>"$tmp/log" | cat || true
[[ $(cat "$tmp/starts") == 00 ]] || fail "a headless page that always restarts: <$(cat "$tmp/starts")>"
echo 'PASS restart: once in a headless run, and open files stay behind'
got=$("$tmp/desktop" takeover "bezel.test.takeover.$$" 2>"$tmp/log" | cat)
[[ $got == $'1\ntook over' ]] || { cat "$tmp/log"; fail "a launch during a quit gave <$got>"; }
echo 'PASS single instance: a launch while the app is quitting becomes the app'
got=$("$tmp/desktop" start 2>"$tmp/log") || { cat "$tmp/log"; exit 1; }
[[ $got == '[["main","early"],500,410,"from start",true,800,"main"]' ]] || { cat "$tmp/log"; fail "start handler gave <$got>"; }
grep -qx joined "$tmp/log" || fail 'a thread that called in after the end could not be joined'
got=$("$tmp/desktop" refuse 2>"$tmp/log") || { cat "$tmp/log"; exit 1; }
[[ $got == '"and runs again"' ]] || fail "refused start gave <$got>"
echo 'PASS start handler: options, handlers, a window and a thread before the page; a refused start; no stuck threads'
"$tmp/desktop" tray_race 2>"$tmp/log" || { cat "$tmp/log"; exit 1; }
"$tmp/desktop" unit_checks 2>"$tmp/log" || { cat "$tmp/log"; exit 1; }
got=$("$tmp/desktop" blob_bounds 2>"$tmp/log") || { cat "$tmp/log"; exit 1; }
[[ $got == '[0,1200,0]' ]] || fail "blob_bounds gave <$got>"
"$tmp/desktop" close 2>"$tmp/log" || { cat "$tmp/log"; exit 1; }
[[ $(grep -c 'closed once' "$tmp/log") == 1 ]] || { cat "$tmp/log"; fail 'close handler'; }
got=$("$tmp/desktop" logout 2>"$tmp/log") || { cat "$tmp/log"; exit 1; }
[[ -z $got ]] || fail 'a logout was cancelled'
got=$("$tmp/desktop" logout-tidy 2>"$tmp/log") || { cat "$tmp/log"; exit 1; }
[[ $got == $'tidied\ngoodbye' ]] || { cat "$tmp/log"; fail "a logout did not wait for the app: <$got>"; }
got=$("$tmp/desktop" logout-never 2>"$tmp/log") || true
[[ $got == 'still here' ]] || { cat "$tmp/log"; fail "an app that does not quit at a logout: <$got>"; }
echo 'PASS logout: macOS waits for an app that wants to tidy up first, but not for ever'
echo 'PASS close: names and tickets are reused safely, handlers may close again, and a logout goes through'

mkdir -p "$tmp/app/web"
cat >"$tmp/app/bezel.toml" <<'TOML'
[app]
name = "Desktop settings"
single_instance = "bezel.test.settings"
[window]
title_bar = "overlay"
traffic_lights = false
file_drops = true
min_width = 320
min_height = 240
[security]
capabilities = ["ping", "native:later", "window:control", "window:all", "events"]
media = ["microphone"]
[window_capabilities]
"display-*" = ["events", "window:control"]
[menu]
items = ["File|new|New Terminal|CmdOrCtrl+T"]
[native]
c_sources = ["plugin.c"]
TOML
cat >"$tmp/app/plugin.c" <<'C'
#include "bezel_platform.h"
#include <pthread.h>
#include <string.h>
#include <unistd.h>
static void *work(void *ticket) {
    usleep(50000);
    bezel_ipc_resolve((uint64_t)(uintptr_t)ticket, "\"from a thread\"");
    return NULL;
}
char *bezel_app_ipc(const char *cmd, const char *payload) {
    pthread_t t;
    (void)payload;
    if (strcmp(cmd, "native.later")) return bezel_ipc_error("unexpected");
    pthread_create(&t, NULL, work, (void *)(uintptr_t)bezel_ipc_defer());
    pthread_detach(t);
    return NULL;
}
void bezel_app_shutdown(void) {}
C
echo '<!doctype html><title>main</title><script src="main.js"></script>' >"$tmp/app/web/index.html"
echo "window.child = new Promise(r => bezel.on('child', r));" >"$tmp/app/web/main.js"
echo '<!doctype html><title>child</title><script src="child.js"></script>' >"$tmp/app/web/child.html"
cat >"$tmp/app/web/child.js" <<'JS'
(async () => {
  const why = p => p.then(() => 'allowed', e => e.message.split(' (')[0]);
  await bezel.invoke('bezel.events.emit', { name: 'child', to: 'main', payload: [
    (await bezel.invoke('bezel.window.state')).label, await why(bezel.invoke('ping')),
    await why(bezel.invoke('bezel.window.open', { label: 'display-2' }))] });
})();
JS
"$B" build -o "$tmp/bin" "$tmp/app" >/dev/null
got=$("$tmp/bin" --headless --auto-exit-ms 15000 --eval "await bezel.invoke('bezel.window.open', {label: 'display-1', url: 'child.html'});
    return [await child, await bezel.invoke('native.later'), (await bezel.invoke('bezel.window.state')).label]")
want='[["display-1","capability denied: ipc","capability denied: window:all"],"from a thread","main"]'
[[ $got == "$want" ]] || fail "bezel.toml settings: <$got>"
echo 'PASS bezel.toml: window settings, per-window permissions, and a plugin call answered from a thread'
got=$("$tmp/bin" --headless --auto-exit-ms 15000 --eval "1" -psn_0_12345 --open foo.txt -- --width bad)
[[ $got == 1 ]] || fail "built app rejected app arguments: <$got>"
if "$tmp/bin" --width bad >/dev/null 2>&1; then fail "built app accepted invalid --width"; fi
echo 'PASS built app: accepts LaunchServices and app arguments and stops Bezel options at --'
for bad in 'media = ["screen"]' 'items = ["File"]' '"display-*" = ["fs:read"]' '"a*b" = ["events"]' '"main" = ["events"]' 'title_bar = "none"'; do
    section=window_capabilities
    case $bad in media*) section=security ;; items*) section=menu ;; title*) section=window ;; esac
    printf '[app]\nname = "x"\n[%s]\n%s\n' "$section" "$bad" >"$tmp/app/bezel.toml"
    if "$B" inspect "$tmp/app" >/dev/null 2>&1; then fail "accepted $bad"; fi
done
echo 'PASS bezel.toml: bad desktop settings are refused'
