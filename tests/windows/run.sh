#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Cross-compile and verify Bezel for Windows x86_64 (MinGW-w64 + NSIS + Wine).
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORK="${BEZEL_WIN_WORK:-$ROOT/build/windows-tests}"
CC="${MINGW_CC:-x86_64-w64-mingw32-gcc}"
CLACK="${CLACK:-$(command -v clack || true)}"
CLACK_RUNTIME="${CLACK_RUNTIME:-$(dirname "$CLACK")/../runtime}"
WINE_IMAGE="${BEZEL_WINE_IMAGE:-bezel-windows-wine}"

WIN_LIBS=(-static -luser32 -lgdi32 -lshell32 -lshlwapi -lcomdlg32 -lole32 -loleaut32 -luuid -ldwmapi -ladvapi32 -lbcrypt -lversion)

rm -rf "$WORK"
mkdir -p "$WORK"

echo "=== 1. Cross-compile platform/windows/bezel_win.c (-Wall -Wextra -Werror) ==="
"$CC" -std=c11 -O2 -Wall -Wextra -Werror -I"$ROOT/platform" \
    -c "$ROOT/platform/windows/bezel_win.c" -o "$WORK/bezel_win.o"
echo "PASS bezel_win.c compiled cleanly"

if [ -d "$CLACK_RUNTIME" ]; then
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

HAS_CLACK_WIN=0
if [ -x "$CLACK" ] && [ -x "$ROOT/build/bezel" ]; then
    HAS_CLACK_WIN=1
    BEZEL_HOME="$ROOT" CLACK="$CLACK" "$ROOT/build/bezel" build \
        --target x86_64-pc-windows-gnu --release --no-bundle \
        -o "$WORK/BezelWinSample-plain.exe" "$APP"
    BEZEL_HOME="$ROOT" CLACK="$CLACK" "$ROOT/build/bezel" bundle \
        --target x86_64-pc-windows-gnu --release \
        -o "$WORK/BezelWinSample-1.2.3-setup.exe" "$APP"
    echo "PASS Clack+Bezel Windows PE32+ exe and NSIS setup.exe built"
else
    echo "SKIP Clack+Bezel Windows bundle build (need build/bezel and $CLACK)"
fi

# BEZEL_WIN_RUNNER=wine is the whole suite in the Wine container. The
# setup programs are 32-bit, so its runtime has to run i386: Docker does, Linack
# does not. BEZEL_WIN_RUNNER=picosoft runs what it can of the 64-bit checks
# without a container and never reports the suite as passed.
WIN_RUNNER="${BEZEL_WIN_RUNNER:-}"
if [[ -z $WIN_RUNNER ]]; then
    if command -v picosoft >/dev/null 2>&1; then WIN_RUNNER=picosoft; else WIN_RUNNER=wine; fi
fi
case "$WIN_RUNNER" in
wine) ;;
picosoft)
    echo "=== 4. Run 64-bit Win32 checks via PicoSoft (headless) ==="
    export PICOSOFT_HOME="$WORK/picosoft" PICOSOFT_NO_UPDATE_CHECK=1
    BOTTLE="${BEZEL_WIN_BOTTLE:-bezel-tests}"
    picosoft bottle inspect "$BOTTLE" >/dev/null 2>&1 || picosoft bottle create "$BOTTLE"
    FAILED=0
    pico() { picosoft run --headless --bottle "$BOTTLE" --timeout 120000 "$@"; }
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
    if [ "$HAS_CLACK_WIN" = "1" ]; then check "Clack+Bezel --manifest" manifest; fi
    echo "NOT RUN: WebView2 registry and COM (4e), setup.sh and NSIS install/uninstall (32-bit)"
    echo "WINDOWS TESTS INCOMPLETE (picosoft): $FAILED failed; run BEZEL_WIN_RUNNER=wine for the whole suite"
    if [ "$FAILED" -gt 0 ]; then exit 1; fi
    exit 3
    ;;
*)
    echo "FAIL: unknown BEZEL_WIN_RUNNER: $WIN_RUNNER (wine or picosoft)" >&2
    exit 2
    ;;
esac
CTR="${BEZEL_CONTAINER_CMD:-docker}"
if [[ ${CTR##*/} == linack ]]; then
    echo "FAIL: Linack cannot run the 32-bit setup programs; use Docker for BEZEL_WIN_RUNNER=wine" >&2
    exit 2
fi
echo "=== 4. Run Windows verification suite in $CTR (headless Xvfb) ==="
"$CTR" run --rm --name "bezel-windows-test-$$" \
    --platform linux/amd64 \
    -v "$WORK:/work" \
    --tmpfs /small:size=600k \
    -e LC_ALL=C.UTF-8 \
    -e HAS_CLACK_WIN="$HAS_CLACK_WIN" \
    -e WINEDLLOVERRIDES="mscoree,mshtml,winemenubuilder.exe=" \
    "$WINE_IMAGE" \
    bash -ceu '
        Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
        XPID=$!
        export DISPLAY=:99
        trap "wineserver -k >/dev/null 2>&1 || true; kill $XPID 2>/dev/null || true" EXIT
        sleep 0.5
        W64=/usr/lib/wine/wine64
        [ -x "$W64" ] || W64=wine
        wineserver -p 300

        echo "--- 4a. Native Win32 120-check suite ---"
        timeout 120 "$W64" /work/test_win_native.exe

        echo "--- 4b. Two-process single-instance Named Pipe handoff ---"
        timeout 120 "$W64" /work/test_win_native.exe --si-test

        timeout 120 "$W64" /work/test_win_native.exe --si-squat
        timeout 120 "$W64" /work/test_win_native.exe --si-stall

        echo "--- 4b2. Windows, dialogs and shortcuts ---"
        timeout 120 "$W64" /work/test_win_native.exe --windows

        echo "--- 4b3. Setup: update all or nothing, uninstall only what was installed ---"
        bash /work/setup.sh

        echo "--- 4c. Restart (CreateProcessW self-relaunch) ---"
        rm -f /work/restart.ok
        timeout 120 "$W64" /work/test_win_native.exe --restart-test "Z:\work\restart.ok"
        for _ in $(seq 1 50); do [ -f /work/restart.ok ] && break; sleep 0.1; done
        grep -q "restarted-ok" /work/restart.ok
        echo "PASS restart launched child process"

        echo "--- 4d. Missing WebView2 Runtime named error with download URL ---"
        set +e
        ERR_OUT=$(timeout 120 "$W64" /work/bezel_selftest.exe "Z:\work\selftest_out" 2>&1)
        ERR_RC=$?
        set -e
        test "$ERR_RC" -eq 1
        echo "$ERR_OUT" | grep -q "https://developer.microsoft.com/en-us/microsoft-edge/webview2/"
        echo "PASS missing WebView2 error: $(echo "$ERR_OUT" | grep "WebView2 Runtime" | head -n 1)"

        echo "--- 4e. WebView2 Registry discovery + COM Options4 custom scheme (tauri://localhost) ---"
        mkdir -p "/root/.wine/drive_c/MockWV2/125.0.0.1/EBWebView/x64"
        cp /work/EmbeddedBrowserWebView.dll "/root/.wine/drive_c/MockWV2/125.0.0.1/EBWebView/x64/EmbeddedBrowserWebView.dll"
        "$W64" reg add "HKCU\Software\Microsoft\EdgeUpdate\ClientState\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}" /v EBWebView /t REG_SZ /d "C:\MockWV2\125.0.0.1" /f >/dev/null
        rm -f /work/mock_wv2.log
        BEZEL_MOCK_WV2_LOG="Z:\work\mock_wv2.log" timeout 120 "$W64" /work/test_win_native.exe --wv2-loader 2>/dev/null || true
        test -f /work/mock_wv2.log
        grep -q "check=1 runtimeType=0" /work/mock_wv2.log
        grep -q "scheme=tauri secure=1 auth=1" /work/mock_wv2.log
        grep -q "origin=tauri://localhost" /work/mock_wv2.log
        "$W64" reg delete "HKCU\Software\Microsoft\EdgeUpdate\ClientState\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}" /f >/dev/null
        rm -rf /root/.wine/drive_c/MockWV2
        echo "PASS WebView2 Registry + COM Options4 verified:"
        cat /work/mock_wv2.log

        if [ "$HAS_CLACK_WIN" = "1" ]; then
            echo "--- 4f. Standalone Clack+Bezel Windows exe (--manifest & missing WV2) ---"
            MAN=$(timeout 120 "$W64" /work/BezelWinSample-plain.exe --manifest)
            echo "$MAN" | grep -q "name.:.BezelWinSample"
            echo "$MAN" | grep -q "os.:.windows"
            echo "$MAN" | grep -q "arch.:.x86_64"
            echo "PASS Clack+Bezel Windows --manifest verified"

            echo "--- 4g. Per-user NSIS setup.exe silent /S install, verify, and /S uninstall ---"
            timeout 120 wine /work/BezelWinSample-1.2.3-setup.exe /S
            APP_DIR="/root/.wine/drive_c/users/root/AppData/Local/BezelWinSample"
            test -f "$APP_DIR/BezelWinSample.exe"
            test -f "$APP_DIR/Uninstall.exe"
            test -f "$APP_DIR/resources/hello.txt"
            grep -q "resource payload" "$APP_DIR/resources/hello.txt"
            SM_LNK="/root/.wine/drive_c/users/root/AppData/Roaming/Microsoft/Windows/Start Menu/Programs/BezelWinSample/BezelWinSample.lnk"
            test -f "$SM_LNK"
            "$W64" reg query "HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\com.example.bezelwinsample" | grep -q "DisplayVersion.*1.2.3"
            MAN2=$(timeout 120 "$W64" "$APP_DIR/BezelWinSample.exe" --manifest)
            echo "$MAN2" | grep -q "name.:.BezelWinSample"
            echo "PASS NSIS silent /S install, resources, Start Menu .lnk, HKCU Uninstall key, and installed exe verified"

            # A file of the user stays; a program that is open is not half replaced.
            echo mine > "$APP_DIR/notes.txt"; echo mine > "$APP_DIR/resources/notes.txt"
            "$W64" /work/test_win_native.exe --hold "C:\users\root\AppData\Local\BezelWinSample\BezelWinSample.exe" 60 &
            HOLDER=$!
            sleep 3
            set +e; timeout 120 wine /work/BezelWinSample-1.2.3-setup.exe /S; HELD=$?; set -e
            [ "$HELD" = 3 ] || { echo "FAIL: an update over an open program says $HELD"; exit 1; }
            "$W64" taskkill /f /im test_win_native.exe >/dev/null 2>&1 || true; wait $HOLDER || true
            echo "PASS NSIS refuses to update a program that is open"

            timeout 120 wine "$APP_DIR/Uninstall.exe" /S
            for _ in $(seq 1 30); do [ ! -f "$APP_DIR/BezelWinSample.exe" ] && break; sleep 0.2; done
            test ! -f "$APP_DIR/BezelWinSample.exe"
            for _ in $(seq 1 30); do [ ! -f "$APP_DIR/Uninstall.exe" ] && break; sleep 0.2; done
            test ! -f "$APP_DIR/resources/hello.txt"; test ! -f "$APP_DIR/Uninstall.exe"
            test -f "$APP_DIR/notes.txt"; test -f "$APP_DIR/resources/notes.txt"
            test ! -f "$SM_LNK"
            if "$W64" reg query "HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\com.example.bezelwinsample" >/dev/null 2>&1; then
                echo "FAIL: Uninstall registry key still present"
                exit 1
            fi
            echo "PASS NSIS silent /S uninstall cleaned exe, shortcut, and registry key"
        fi
    '
echo "ALL WINDOWS TESTS PASSED"
