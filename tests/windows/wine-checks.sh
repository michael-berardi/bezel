#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# In the test container only. Both routes must run setup.sh and the sample NSIS checks.
set -euo pipefail
if [[ ${BEZEL_MOUNT_SMALL:-0} == 1 ]]; then
    mkdir -p /small
    mount -t tmpfs -o size=600k tmpfs /small
fi
Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
XPID=$!
export DISPLAY=:99
trap "wineserver -k >/dev/null 2>&1 || true; kill $XPID 2>/dev/null || true" EXIT
sleep 0.5
W64=/usr/lib/wine/wine64
[ -x "$W64" ] || W64=wine
wineserver -p 300

if [[ $WIN_RUNNER == wine ]]; then
    echo "--- 4a. Native Win32 120-check suite ---"
    timeout 120 "$W64" /work/test_win_native.exe

    echo "--- 4b. Two-process single-instance Named Pipe handoff ---"
    timeout 120 "$W64" /work/test_win_native.exe --si-test

    timeout 120 "$W64" /work/test_win_native.exe --si-squat
    timeout 120 "$W64" /work/test_win_native.exe --si-stall

    echo "--- 4b2. Windows, dialogs and shortcuts ---"
    timeout 120 "$W64" /work/test_win_native.exe --windows
fi
echo "--- 4b3. Setup: update all or nothing, uninstall only what was installed ---"
bash /work/setup.sh

if [[ $WIN_RUNNER == wine ]]; then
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
    BEZEL_MOCK_WV2_LOG="Z:\work\mock_wv2.log" timeout 120 "$W64" /work/test_win_native.exe --wv2-loader
    test -f /work/mock_wv2.log
    grep -q "check=1 runtimeType=0" /work/mock_wv2.log
    grep -q "scheme=tauri secure=1 auth=1" /work/mock_wv2.log
    grep -q "origin=tauri://localhost" /work/mock_wv2.log
    "$W64" reg delete "HKCU\Software\Microsoft\EdgeUpdate\ClientState\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}" /f >/dev/null
    rm -rf /root/.wine/drive_c/MockWV2
    echo "PASS WebView2 Registry + COM Options4 verified:"
    cat /work/mock_wv2.log

    echo "--- 4f. Standalone Clack+Bezel Windows exe (--manifest & missing WV2) ---"
    MAN=$(timeout 120 "$W64" /work/BezelWinSample-plain.exe --manifest)
    echo "$MAN" | grep -q "name.:.BezelWinSample"
    echo "$MAN" | grep -q "os.:.windows"
    echo "$MAN" | grep -q "arch.:.x86_64"
    echo "PASS Clack+Bezel Windows --manifest verified"
fi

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
