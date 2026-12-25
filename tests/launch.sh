#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# What a real, windowed launch does and in which order (macOS). Nothing is shown:
# bench/window_probe loads bench/window_shim into the app, which keeps every
# window transparent or off every display, and refuses to start it otherwise.
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d /tmp/bezel-launch.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
clang -g -O1 -fsanitize=address,undefined -Wall -Wextra -Wno-unused-parameter -Iplatform -o "$tmp/background" tests/background.c
"$tmp/background" 2>"$tmp/log" || { cat "$tmp/log"; exit 1; }
[[ $(uname -s) == Darwin ]] || exit 0

clang -O2 -Wall -framework ApplicationServices -o "$tmp/probe" bench/window_probe.c
clang -dynamiclib -O2 -fobjc-arc -Wall -framework Cocoa -framework WebKit -o "$tmp/shim.dylib" bench/window_shim.m
clang -O2 -fobjc-arc -Wall -Wextra -Wno-unused-parameter -Iplatform -framework Cocoa -framework WebKit \
    -framework JavaScriptCore -framework UniformTypeIdentifiers -o "$tmp/host" tests/launch_host.c platform/macos/bezel_macos.m
export BEZEL_SHIM_TRACE=1
BEZEL_SHIM_PIXELS=1 "$tmp/probe" 2600 "$tmp/shim.dylib" "$tmp/host" known >"$tmp/known.json"
for mode in unknown vibrancy frameless transparent; do
    "$tmp/probe" 300 "$tmp/shim.dylib" "$tmp/host" $mode >"$tmp/$mode.json"
done
BEZEL_PROBE_NO_PAGE=1 "$tmp/probe" 1800 "$tmp/shim.dylib" "$tmp/host" stuck >"$tmp/stuck.json"
BEZEL_PROBE_NO_PAGE=1 "$tmp/probe" 2500 "$tmp/shim.dylib" "$tmp/host" failed >"$tmp/failed.json"
BEZEL_TEST_REPORT="$tmp/report" "$tmp/probe" 6000 "$tmp/shim.dylib" "$tmp/host" desktop >"$tmp/desktop.json" 2>"$tmp/log" || { cat "$tmp/log"; exit 1; }
[[ $(cat "$tmp/report" 2>/dev/null) == '[true,true,true,true,true,true,true]' ]] || { cat "$tmp/log" "$tmp/desktop.json" "$tmp/report"; echo 'FAIL: windowed desktop features'; exit 1; }
echo 'PASS launch: overlay title bar, a window from the start handler, another from the page, maximize and close, a level, the exact middle and no border, none of it on screen'
rm -f "$tmp/report"
BEZEL_TEST_REPORT="$tmp/report" "$tmp/probe" 6000 "$tmp/shim.dylib" "$tmp/host" buttons >"$tmp/buttons.json" 2>"$tmp/log" || { cat "$tmp/log"; exit 1; }
[[ $(cat "$tmp/report" 2>/dev/null) == '[true,true,true,true,true,true]' ]] || { cat "$tmp/log" "$tmp/buttons.json" "$tmp/report"; echo 'FAIL: window button position'; exit 1; }
echo 'PASS launch: the window buttons stay where they were put through resize, title, theme, material, focus and show'
rm -f "$tmp/report"
BEZEL_TEST_REPORT="$tmp/report" "$tmp/probe" 6000 "$tmp/shim.dylib" "$tmp/host" nodock >"$tmp/nodock.json" 2>"$tmp/log" || { cat "$tmp/log"; exit 1; }
[[ $(cat "$tmp/report" 2>/dev/null) == 1 ]] || { cat "$tmp/log" "$tmp/report"; echo "FAIL: start hook dock_icon(0) left policy $(cat "$tmp/report" 2>/dev/null)"; exit 1; }
echo 'PASS launch: bezel_set_dock_icon(0) in the start hook hides the Dock icon'
rm -f "$tmp/report"
BEZEL_TEST_REPORT="$tmp/report" "$tmp/probe" 6000 "$tmp/shim.dylib" "$tmp/host" vibrancy_overlay >"$tmp/vo.json" 2>"$tmp/log" || { cat "$tmp/log"; exit 1; }
[[ $(cat "$tmp/report" 2>/dev/null) == '[600,400,400]' ]] || { cat "$tmp/log" "$tmp/report"; echo "FAIL: vibrancy+overlay size $(cat "$tmp/report" 2>/dev/null)"; exit 1; }
echo 'PASS launch: vibrancy with overlay title bar keeps the configured height'
# An app macOS would not load the shim into must not be started at all.
if "$tmp/probe" 0 "$tmp/shim.dylib" /System/Applications/Calculator.app/Contents/MacOS/Calculator 2>"$tmp/log"; then
    echo 'FAIL: the probe started an app it could not hide' >&2; exit 1
fi
grep -q '^refused' "$tmp/log"
python3 - "$tmp" <<'PY'
import json, pathlib, sys
got = {n: json.loads((pathlib.Path(sys.argv[1]) / f"{n}.json").read_text()) for n in ("known", "unknown", "vibrancy", "frameless", "transparent", "stuck", "failed")}
for name, run in got.items():
    m = run["marks"]
    early = name in ("known", "vibrancy", "frameless")
    assert (m["order"] < m["webview_init"] < m["load"]) == early, (name, run)
    assert "paint_ms" not in run or "page_focus" in m, (name, run)
known, stuck, failed = (got[n]["marks"] for n in ("known", "stuck", "failed"))
assert known["order"] < known["pixels"], known
colours = [k[3:] for k in known if k.startswith("bg_")]
near = lambda c: all(abs(int(c[i:i + 2], 16) - v) <= 12 for i, v in ((0, 0x20), (2, 0x40), (4, 0x60), (6, 0xff)))
assert "no_capture" in known or (colours and all(map(near, colours))), f"the window changed colour while the page loaded: {colours}"
assert 900 < stuck["order"] - stuck["load"] < 2000, stuck
assert got["failed"]["exit"] == 1 and failed["load"] < failed["order"], got["failed"]
assert "exit" not in got["stuck"], got["stuck"]
print("PASS launch: the window comes first in the page's colour, waits when that is unknown, and a stuck or failed page still gets one")
PY
