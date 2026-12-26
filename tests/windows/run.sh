#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Cross-compile and verify Bezel for Windows x86_64 (MinGW-w64 + NSIS, PicoSoft or Wine).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORK="${BEZEL_WIN_WORK:-$ROOT/build/windows-tests}"
CC="${MINGW_CC:-x86_64-w64-mingw32-gcc}"
CLACK="${CLACK:-$(command -v clack || true)}"
if [[ -z ${CLACK_RUNTIME:-} ]]; then
    CLACK_RUNTIME="$(dirname "$CLACK")/../runtime"
    [[ -f $CLACK_RUNTIME/clack_rt.h ]] || CLACK_RUNTIME="$(dirname "$CLACK")/../share/clack/runtime"
fi
WINE_IMAGE="${BEZEL_WINE_IMAGE:-bezel-windows-wine}"

WIN_LIBS=(-static -luser32 -lgdi32 -lshell32 -lshlwapi -lcomdlg32 -lole32 -loleaut32 -luuid -ldwmapi -ladvapi32 -lbcrypt -lversion)

rm -rf "$WORK"
mkdir -p "$WORK"

echo "=== 1. Cross-compile platform/windows/bezel_win.c (-Wall -Wextra -Werror) ==="
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -I"$ROOT/platform" \
    -c "$ROOT/platform/windows/bezel_win.c" -o "$WORK/bezel_win.o"
echo "PASS bezel_win.c compiled cleanly"

if [[ ! -f $CLACK_RUNTIME/clack_rt.h ]]; then
    echo "Missing clack_rt.h: set CLACK_RUNTIME to the Clack runtime directory" >&2
    exit 3
else
    "$CC" -std=c11 -O2 -Wall -Wextra -Werror -DBEZEL_UPDATE_NOTICE=1 \
        -I"$ROOT/platform" -I"$CLACK_RUNTIME" \
        -c "$ROOT/platform/bezel_clack_bridge.c" -o "$WORK/bridge.o"
    echo "PASS bezel_clack_bridge.c + bezel_update.h compiled cleanly"
fi

echo "=== 2. Compile native Win32 test suite, mock WebView2 DLL & real-Windows self-test ==="
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -I"$ROOT/platform" \
    "$ROOT/tests/windows/test_win_native.c" "${WIN_LIBS[@]}" \
    -o "$WORK/test_win_native.exe"
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -shared -I"$ROOT/platform" \
    "$ROOT/tests/windows/mock_wv2.c" -lole32 \
    -o "$WORK/EmbeddedBrowserWebView.dll"
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -I"$ROOT/platform" \
    "$ROOT/tests/windows/bezel_selftest.c" "$WORK/bezel_win.o" "${WIN_LIBS[@]}" \
    -o "$WORK/bezel_selftest.exe"
echo "PASS test_win_native.exe, EmbeddedBrowserWebView.dll, bezel_selftest.exe built"

echo "=== 2b. Names with special characters; setup programs of two versions ==="
SDK="${BEZEL_TEST_SDK:-$ROOT}" # an older one shows what a test finds
ODD="Mike's Notes & \$TEMP Café"
WHO='Ann "A" $HOME & Co'
mkdir -p "$WORK/res" "$WORK/setups"
sh "$SDK/platform/windows/bundle.sh" res "$SDK" "$WORK/res" "$ODD <1>" 1.2.3 com.example.odd App 'C:\new "x"' "$WHO" ""
python3 - "$WORK/res/build" "$ODD <1>" 'C:\new "x"' "$WHO" << 'PY'
import sys, xml.dom.minidom
at, name, *others = sys.argv[1:]
shown = xml.dom.minidom.parse(at + "/app.manifest").getElementsByTagName("description")[0].firstChild.data
assert shown == name, shown
made = open(at + "/app.res.o", "rb").read()
for text in [name, *others]: assert (text + "\0").encode("utf-16-le") in made, text
PY
echo "PASS manifest and version resource have the name, copyright and publisher as written"
for v in 1 2; do
    "$CC" -O2 -DVERSION="\"v$v\"" "$ROOT/tests/windows/setup_app.c" -o "$WORK/setup_app$v.exe"
    IN="$WORK/setup_in$v"
    mkdir -p "$IN/dir/empty"
    cp "$WORK/setup_app$v.exe" "$IN/helper.exe"
    echo "data $v" > "$IN/data.txt"
    echo "d$v" > "$IN/dir/only$v.txt"
    for kind in app odd; do
        NAME=Rev; [ $kind = app ] || NAME="$ODD"
        mkdir -p "$WORK/nsis-$kind$v"
        sh "$SDK/platform/windows/bundle.sh" nsis "$SDK" "$WORK/nsis-$kind$v" "$WORK/setups/$kind$v.exe" \
            "$WORK/setup_app$v.exe" "$NAME" "$v.0.0" com.example.rev App "$WHO" "" "$IN/helper.exe" \
            "$(printf '%s\t%s\n' "$IN/data.txt" data.txt "$IN/dir" "sub/dir$v")" >/dev/null
    done
done
# What Windows cannot have, or what the setup program would lack, stops the build.
refuse() { # <what it says> <file>
    mkdir -p "$WORK/nsis-bad"
    if sh "$SDK/platform/windows/bundle.sh" nsis "$SDK" "$WORK/nsis-bad" "$WORK/bad.exe" "$WORK/setup_app1.exe" Rev 1.0.0 \
        com.example.rev App "" "" "" "$(printf '%s\t%s' "$WORK/bad" sub)" >"$WORK/bad.log" 2>&1; then echo "FAIL: built with $2"; exit 1; fi
    grep -qF "$1" "$WORK/bad.log" || { echo "FAIL: $2:"; cat "$WORK/bad.log"; exit 1; }
    rm -rf "$WORK/bad" "$WORK/nsis-bad"; mkdir "$WORK/bad"
}
mkdir "$WORK/bad"
ln -s nowhere "$WORK/bad/link"; refuse "a link to nothing" "a link to nothing"
mkdir "$WORK/bad/in"; ln -s .. "$WORK/bad/in/up"; refuse "a link to a folder that it is in" "a loop"
mkdir "$WORK/bad/a" "$WORK/bad/b"; ln -s ../b "$WORK/bad/a/to_b"; ln -s ../a "$WORK/bad/b/to_a"
refuse "a link to a folder that it is in" "a loop of two"
for odd in 'a*.txt' 'what?' 'a:b' 'end.' 'end ' 'nul.txt' 'COM1'; do
    echo x > "$WORK/bad/$odd"; refuse "Windows cannot have a file of this name" "$odd"
done
echo "PASS files that Windows cannot have stop the build"
cp "$ROOT/tests/windows/setup.sh" "$WORK/setup.sh"
echo "PASS setup programs of two versions built"

echo "=== 3. Build Clack+Bezel Windows app & per-user NSIS setup.exe ==="
APP="$WORK/sample_app"
mkdir -p "$APP/web" "$APP/assets"
cat > "$APP/bezel.toml" << 'TOML'
[app]
name = "BezelWinSample"
version = "1.2.3"
single_instance = "com.example.bezelwinsample"

[window]
width = 800
height = 600
resizable = true
center = true
file_drops = true

[security]
capabilities = ["ping", "app:info", "window:control", "events"]

[bundle]
identifier = "com.example.bezelwinsample"
executable = "BezelWinSample"
icon = "assets/icon.png"
publisher = "Pareto Cybernetics"
copyright = "Copyright 2026 Pareto Cybernetics"

[bundle.resources]
"assets/hello.txt" = "hello.txt"
TOML
cat > "$APP/web/index.html" << 'HTML'
<!doctype html><html><meta charset="utf-8"><title>Sample</title><body><h1>Hello Windows</h1></body></html>
HTML
printf "resource payload\n" > "$APP/assets/hello.txt"
python3 - "$APP/assets/icon.png" << 'PY'
import struct, sys, zlib
w, h = 64, 64
raw = b"".join(b"\x00" + b"\x40\xa0\xff\xff" * w for _ in range(h))
def chunk(t, d):
    return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")
open(sys.argv[1], "wb").write(png)
PY

if [ -x "$CLACK" ] && [ -x "$ROOT/build/bezel" ]; then
    BEZEL_HOME="$ROOT" CLACK="$CLACK" "$ROOT/build/bezel" build \
        --target x86_64-pc-windows-gnu --release --no-bundle \
        -o "$WORK/BezelWinSample-plain.exe" "$APP"
    BEZEL_HOME="$ROOT" CLACK="$CLACK" "$ROOT/build/bezel" bundle \
        --target x86_64-pc-windows-gnu --release \
        -o "$WORK/BezelWinSample-1.2.3-setup.exe" "$APP"
    echo "PASS Clack+Bezel Windows PE32+ exe and NSIS setup.exe built"
else
    echo "INCOMPLETE: build/bezel and Clack are required for the sample app" >&2
    exit 3
fi

# PicoSoft handles Win64. Both full routes test the actual 32-bit NSIS programs in Wine.
case "${BEZEL_WIN_SCOPE:-full}" in full|win64) ;; *) echo "BEZEL_WIN_SCOPE must be full or win64" >&2; exit 2 ;; esac
WIN_RUNNER="${BEZEL_WIN_RUNNER:-}"
if [[ -z $WIN_RUNNER ]]; then
    if command -v picosoft >/dev/null 2>&1; then WIN_RUNNER=picosoft; else WIN_RUNNER=wine; fi
fi
case "$WIN_RUNNER" in
wine) [[ ${BEZEL_WIN_SCOPE:-full} == full ]] || { echo "win64 scope needs PicoSoft" >&2; exit 2; } ;;
picosoft)
    echo "=== 4. Run 64-bit Win32 checks via PicoSoft (headless) ==="
    export PICOSOFT_HOME="$WORK/picosoft" PICOSOFT_NO_UPDATE_CHECK=1
    BOTTLE="${BEZEL_WIN_BOTTLE:-bezel-tests}"
    picosoft bottle inspect "$BOTTLE" >/dev/null 2>&1 || picosoft bottle create "$BOTTLE"
    FAILED=0
    pico() { picosoft run --headless --backend native --bottle "$BOTTLE" --timeout 120000 "$@"; }
    check() { # <name> <command...>
        local name="$1"
        shift
        if "$@"; then echo "PASS $name (PicoSoft)"; else echo "FAIL $name (PicoSoft)"; FAILED=$((FAILED + 1)); fi
    }
    missing_webview2() {
        local out rc=0
        out=$(pico "$WORK/bezel_selftest.exe" "$(picosoft path --bottle "$BOTTLE" "$WORK/selftest_out")" 2>&1) || rc=$?
        echo "$out"
        [ "$rc" = 1 ] && grep -q "https://developer.microsoft.com/en-us/microsoft-edge/webview2/" <<<"$out"
    }
    restart() {
        rm -f "$WORK/restart.ok"
        pico "$WORK/test_win_native.exe" --restart-test "$(picosoft path --bottle "$BOTTLE" "$WORK/restart.ok")" || return 1
        for _ in $(seq 1 50); do [ -f "$WORK/restart.ok" ] && break; sleep 0.1; done
        grep -q "restarted-ok" "$WORK/restart.ok"
    }
    manifest() {
        local man
        man=$(pico "$WORK/BezelWinSample-plain.exe" --manifest) || return 1
        grep -q "name.:.BezelWinSample" <<<"$man" && grep -q "os.:.windows" <<<"$man" && grep -q "arch.:.x86_64" <<<"$man"
    }
    check "native Win32 suite" pico "$WORK/test_win_native.exe"
    for mode in --si-test --si-squat --si-stall --windows; do
        check "native Win32 $mode" pico "$WORK/test_win_native.exe" "$mode"
    done
    check "restart" restart
    check "missing WebView2 error" missing_webview2
    check "Clack+Bezel --manifest" manifest
    webview2() {
        local key='HKCU\Software\Microsoft\EdgeUpdate\ClientState\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}'
        local dir log winlog
        dir=$(picosoft path --bottle "$BOTTLE" 'C:\MockWV2\125.0.0.1\EBWebView\x64') || return 1
        log="$WORK/mock_wv2.log"
        winlog=$(picosoft path --bottle "$BOTTLE" "$log") || return 1
        mkdir -p "$dir" || return 1
        cp "$WORK/EmbeddedBrowserWebView.dll" "$dir/" || return 1
        picosoft reg --bottle "$BOTTLE" set "$key" EBWebView REG_SZ 'C:\MockWV2\125.0.0.1' || return 1
        rm -f "$log" || return 1
        pico -e "BEZEL_MOCK_WV2_LOG=$winlog" "$WORK/test_win_native.exe" --wv2-loader || return 1
        picosoft reg --bottle "$BOTTLE" delete "$key" || return 1
        test -s "$log" && grep -q 'check=1 runtimeType=0' "$log" &&
            grep -q 'scheme=tauri secure=1 auth=1' "$log" && grep -q 'origin=tauri://localhost' "$log"
    }
    check "WebView2 registry and COM Options4" webview2
    if (( FAILED )); then echo "FAILED: $FAILED Win64 checks" >&2; exit 1; fi
    echo "PASS Win64 checks (PicoSoft)"
    if [[ ${BEZEL_WIN_SCOPE:-full} == win64 ]]; then
        echo "Win64-only run requested; excludes 32-bit NSIS installers."
        exit 0
    fi
    ;;
*)
    echo "FAIL: unknown BEZEL_WIN_RUNNER: $WIN_RUNNER (wine or picosoft)" >&2
    exit 2
    ;;
esac
CTR="${BEZEL_CONTAINER_CMD:-}"
if [[ -z $CTR ]]; then
    if command -v linack >/dev/null 2>&1; then CTR=linack; else CTR=docker; fi
fi
command -v "$CTR" >/dev/null || { echo "INCOMPLETE: install a container runtime for NSIS tests" >&2; exit 3; }
cp "$ROOT/tests/windows/wine-checks.sh" "$WORK/"
opts=(); entry=()
if [[ ${CTR##*/} == linack ]]; then
    WINE_IMAGE="${BEZEL_WINE_IMAGE:-bezel-windows-wine-i386:test}"
    opts+=(--cold --cpus 6 --memory 6g -e BEZEL_MOUNT_SMALL=1)
    entry+=(with-i386)
    if [[ -z ${BEZEL_WINE_IMAGE:-} ]] && ! "$CTR" images | awk -v name="$WINE_IMAGE" '$1 == name {found=1} END {exit !found}'; then
        "$CTR" build --platform linux/amd64 --cpus 6 --memory 6g -t "$WINE_IMAGE" "$ROOT/tests/windows/linack"
    fi
else
    opts+=(--tmpfs /small:size=600k)
fi
echo "=== Windows installer verification in $CTR ($WINE_IMAGE) ==="
"$CTR" run --rm --name "bezel-windows-test-$$" --platform linux/amd64 \
    -v "$WORK:/work" "${opts[@]}" -e LC_ALL=C.UTF-8 \
    -e WIN_RUNNER="$WIN_RUNNER" \
    -e WINEDLLOVERRIDES="mscoree,mshtml,winemenubuilder.exe=" \
    "$WINE_IMAGE" ${entry[@]+"${entry[@]}"} bash /work/wine-checks.sh
echo "ALL WINDOWS TESTS PASSED"
