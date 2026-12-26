#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Full Linux test suite for Bezel (Ubuntu 22.04 x86_64 baseline, GTK3 + WebKit2GTK 4.1).
# Runs directly on Linux. Elsewhere it runs in Linack or Docker: in the image
# `bezel-linux` (`docker build -t bezel-linux tests/linux`, with clack.tar there),
# or with Linack in ubuntu:22.04, installing from BEZEL_CLACK_TAR.
# On Apple silicon, Linack's x86-64 programs lose a custom argv[0], so the
# single instance check fails there; BEZEL_LINUX_PLATFORM=linux/arm64 passes it.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"

if [[ $(uname -s) != Linux ]]; then
    PLAT="${BEZEL_LINUX_PLATFORM:-linux/amd64}"
    IMG="${BEZEL_LINUX_IMAGE:-bezel-linux}"
    EXTRA_ENV=()
    # Rosetta 2 x86_64 emulation has a tighter virtual-address ceiling than native
    # Linux for ASan's 16 TB shadow map and multi-process WebKit GigaCage arenas.
    if [[ "$PLAT" == "linux/amd64" && "$(uname -m)" == "arm64" ]]; then
        EXTRA_ENV+=(-e GIGACAGE_ENABLED=0 -e BEZEL_NO_ASAN=1)
    fi
    CTR="${BEZEL_LINUX_RUNTIME:-$(command -v linack || command -v docker)}"
    inner='cp -a /work /tmp/bezel && cd /tmp/bezel && rm -rf build .clack-out && ./tests/linux/run.sh'
    RUN=("$CTR" run --rm --platform "$PLAT" ${EXTRA_ENV[@]+"${EXTRA_ENV[@]}"} -v "$ROOT:/work:ro")
    # Linack cannot commit an image with this many files, so without one the
    # packages are installed in the test container itself.
    if [[ ${CTR##*/} == linack ]]; then
        RUN+=(--cpus "${BEZEL_LINUX_CPUS:-6}" --memory "${BEZEL_LINUX_MEMORY:-8G}")
        if [[ -n ${BEZEL_LINUX_PROFILE:-} ]]; then RUN+=(--profile "$BEZEL_LINUX_PROFILE"); fi
        images=$("$CTR" images)
        if ! grep -q "^$IMG[: ]" <<<"$images"; then
            if [[ ! -f ${BEZEL_CLACK_TAR:-} ]]; then
                echo "FAIL: no image $IMG; set BEZEL_CLACK_TAR to a Clack source archive (git archive)" >&2
                exit 1
            fi
            IMG=ubuntu:22.04
            RUN+=(-v "$BEZEL_CLACK_TAR:/clack.tar:ro" -e CLACK=/usr/local/bin/clack)
            inner="sh /work/tests/linux/provision.sh /clack.tar && $inner"
        fi
    fi
    exec "${RUN[@]}" "$IMG" bash -c "$inner"
fi

cd "$ROOT"
export CLACK="${CLACK:-$(command -v clack)}"
export CLACK_RUNTIME="${CLACK_RUNTIME:-/usr/local/share/clack/runtime}"
export BEZEL_NO_UPDATE_CHECK=1
export NO_AT_BRIDGE=1

fail() { echo "FAIL: $*" >&2; exit 1; }

tmp=$(mktemp -d /tmp/bezel-linux-tests.XXXXXX)
xpid=0
cleanup() {
    if [[ $xpid -gt 0 ]]; then kill "$xpid" 2>/dev/null || true; fi
    rm -rf "$tmp"
}
trap cleanup EXIT

if [[ -z ${DISPLAY:-} ]]; then
    Xvfb :99 -screen 0 1280x800x24 >/dev/null 2>&1 &
    xpid=$!
    export DISPLAY=:99
    sleep 1
fi

echo "=== 1. Strict C11 compile check (-Wall -Wextra -Werror) ==="
cc -std=c11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -Iplatform \
    -c platform/linux/bezel_linux.c -o "$tmp/bezel_linux.o" \
    $(pkg-config --cflags gtk+-3.0 webkit2gtk-4.1)
echo "PASS C11 strict compile"

echo "=== 2. Core Bezel test suite (tests/run_tests.sh) ==="
cp -a "$ROOT" "$tmp/core"
if ! command -v clang >/dev/null 2>&1; then
    sed -i 's/^clang /cc /' "$tmp/core/tests/launch.sh"
fi
if [[ ${BEZEL_NO_ASAN:-0} == 1 ]]; then
    # Under Rosetta 2 x86_64 emulation, ASan's 16 TB shadow map is SIGKILLed.
    sed -i 's/-fsanitize=address,undefined//g' "$tmp/core/tests/update_notice.sh" "$tmp/core/tests/run_tests.sh" "$tmp/core/tests/launch.sh"
fi
(cd "$tmp/core" && ./tests/run_tests.sh)
mkdir -p build
cp "$tmp/core/build/bezel" build/bezel
B="$PWD/build/bezel"

echo "=== 3. Desktop Linux C test suite (tests/linux/desktop_linux.c) ==="
cc -g -O1 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-overlength-strings -Iplatform \
    -o "$tmp/desktop_linux" tests/linux/desktop_linux.c \
    $(pkg-config --cflags --libs gtk+-3.0 webkit2gtk-4.1) -lpthread

checks=$("$tmp/desktop_linux" api "$tmp/api_shot.png" 2>"$tmp/api.err") || { cat "$tmp/api.err" >&2; fail "desktop_linux api"; }
echo "PASS desktop_linux api: $checks page checks"

python3 - "$tmp/api_shot.png" <<'PY'
import pathlib, struct, sys, zlib
raw = pathlib.Path(sys.argv[1]).read_bytes()
assert raw[:8] == b'\x89PNG\r\n\x1a\n' and raw[-8:-4] == b'IEND'
w, h = struct.unpack('>II', raw[16:24])
pos = 8; idat = bytearray()
while pos < len(raw):
    ln, typ = struct.unpack('>I4s', raw[pos:pos+8])
    if typ == b'IDAT': idat += raw[pos+8:pos+8+ln]
    pos += 12 + ln
pix = zlib.decompress(bytes(idat))
stride = 1 + w * 3
uniq = {pix[y*stride + 1 + x : y*stride + 4 + x] for y in range(0, h, 4) for x in range(0, w*3, 3)}
assert len(uniq) > 20, f"screenshot too uniform: {len(uniq)} colors"
print(f"PASS screenshot verified: {w}x{h} PNG ({len(raw)} bytes, {len(uniq)} unique RGB colors)")
PY

got=$("$tmp/desktop_linux" start 2>"$tmp/start.log")
[[ $got == '[["main","early"],500,410,"from start"]' ]] || fail "start: <$got>"
grep -qx joined "$tmp/start.log" || fail "start thread did not join"
got=$("$tmp/desktop_linux" refuse)
[[ $got == '"and runs again"' ]] || fail "refuse: <$got>"
echo "PASS start handler, background thread, refused start"

got=$("$tmp/desktop_linux" single "bezel.linux.test.$$")
[[ $got == '["single","bezel.linux.test.'$$'","--open","a file \"x\".txt"]' ]] || fail "single: <$got>"
echo "PASS single instance handover"

got=$("$tmp/desktop_linux" restart "$tmp/restart.marker" | cat)
[[ $got == restarted ]] || fail "restart: <$got>"
"$tmp/desktop_linux" restarts "$tmp/restarts.count" | cat || true
[[ $(cat "$tmp/restarts.count") == 00 ]] || fail "restarts cap: <$(cat "$tmp/restarts.count")>"
echo "PASS restart and headless once-only cap"

mkdir -p "$tmp/origin_home"
w=$(HOME="$tmp/origin_home" BEZEL_BUNDLE_ID=com.example.origin-test "$tmp/desktop_linux" origin-write)
[[ $w == '["tauri://localhost","written"]' ]] || fail "origin-write: <$w>"
r=$(HOME="$tmp/origin_home" BEZEL_BUNDLE_ID=com.example.origin-test "$tmp/desktop_linux" origin-read)
[[ $r == '["tauri://localhost","midnight",{"v":42}]' ]] || fail "origin-read: <$r>"
echo "PASS tauri://localhost persistent localStorage and IndexedDB"

t=$("$tmp/desktop_linux" tray-win)
[[ $t == '"main"' ]] || fail "tray-win: <$t>"
echo "PASS windowed tray"

# Freed memory is filled with 0xaa, so a use after free fails without ASan too.
asan=()
[[ ${BEZEL_NO_ASAN:-0} == 1 ]] || asan=(-fsanitize=address -fno-omit-frame-pointer)
cc -g -O1 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-overlength-strings -Iplatform \
    ${asan[@]+"${asan[@]}"} -o "$tmp/desktop_asan" tests/linux/desktop_linux.c \
    $(pkg-config --cflags --libs gtk+-3.0 webkit2gtk-4.1) -lpthread
for last in quit-requested second-instance; do
    got=$(ASAN_OPTIONS=detect_leaks=0 MALLOC_PERTURB_=85 "$tmp/desktop_asan" closing "$last" 2>"$tmp/closing.err") ||
        { head -40 "$tmp/closing.err" >&2; fail "closing, $last"; }
    [[ $got == "blur menu close-requested close drag-leave move web-process-gone $last " ]] || fail "closing: <$got>"
done
echo "PASS a window handler closes its own window: $got(${asan[*]:-no ASan})"

got=$(timeout -k 1 30 "$tmp/desktop_linux" quit-dialog 2>"$tmp/dialog.err") || { cat "$tmp/dialog.err" >&2; fail "quit with open dialogs"; }
[[ $got == "closed closed " ]] || fail "quit-dialog: <$got>"
echo "PASS quitting closes two open file dialogs"

got=$("$tmp/desktop_linux" menu-order)
[[ $got == "Tools,Edit,File Tools,File,Edit File,Edit,Tools " ]] || fail "menu order: <$got>"
echo "PASS menu order: $got"

got=$("$tmp/desktop_linux" media ask)
want='[Allow "Recorder" to use the microphone?] [Allow "Recorder" to use the camera?] ["yes","yes","yes","NotAllowedError","NotAllowedError","NotAllowedError"]'
[[ $got == "$want" ]] || fail "media: <$got>"
for quiet in headless mirror; do
    got=$("$tmp/desktop_linux" media $quiet 2>"$tmp/media.err")
    [[ $got != *Allow\ * && $got != *yes* ]] || fail "media $quiet: <$got>"
done
echo "PASS one question each for microphone and camera, none headless or in a mirror"

got=$("$tmp/desktop_linux" late-call)
[[ $got == "refused 1, left behind 0" ]] || fail "late call: <$got>"
echo "PASS a waiting thread is refused at the end, and nothing of it stays queued"

# Variables of another AppImage are not used; the program's own are.
own="$tmp/own"; other="$tmp/other"
for d in "$own" "$other"; do
    mkdir -p "$d/usr/share/resources" "$d/usr/lib/app"
    echo "$d" >"$d/usr/share/resources/who.txt"
    printf '#!/bin/sh\necho "image %s"\n' "${d##*/}" >"$d/image"
    chmod 755 "$d/image"
done
cp "$tmp/desktop_linux" "$own/usr/lib/app/"
foreign=(env APPDIR="$other" BEZEL_RESOURCE_DIR="$other/usr/share/resources" APPIMAGE="$other/image")
ours=(env APPDIR="$own" APPIMAGE="$own/image")
got="$("${foreign[@]}" "$tmp/desktop_linux" resource who.txt) $("${ours[@]}" "$own/usr/lib/app/desktop_linux" resource who.txt)"
[[ $got == "none $own/usr/share/resources/who.txt" ]] || fail "resource folder: <$got>"
got="$("${foreign[@]}" "$tmp/desktop_linux" restart "$tmp/foreign.marker" | cat) $("${ours[@]}" "$own/usr/lib/app/desktop_linux" restart "$tmp/own.marker" | cat)"
[[ $got == "restarted image own" ]] || fail "restart in an AppImage: <$got>"
echo "PASS only the program's own AppImage gives resources and is restarted"

echo "=== 4. Clack desktop bindings + Linux AppImage bundle ==="
app="$tmp/app"
mkdir -p "$app/web" "$app/bin" "$app/res/data" "$app/native"
cat >"$app/bezel.toml" <<'TOML'
[app]
name = "Linux Bundle"
version = "1.2.3"
origin = "tauri://localhost"
dock_icon = false
[security]
capabilities = ["ping", "app:info", "fs:write", "fs:list", "window:control", "window:all", "native:later", "native:where", "native:typed", "native:bytes", "native:big", "native:push", "native:app"]
fs_roots = ["notes"]
csp = "default-src 'self' 'unsafe-inline'; connect-src 'self'"
[native]
clack_sources = ["native/app.cl", "native/jobs.cl"]
[bundle]
identifier = "com.example.linux-bundle"
executable = "linux-bundle"
icon = "icon.png"
category = "developer-tools"
helpers = ["bin/helper"]
[bundle.resources]
"res/data/words.txt" = "data/words.txt"
"res/run.sh" = "run.sh"
TOML
cat >"$app/web/index.html" <<'HTML'
<!doctype html><html lang="en"><head><meta charset="utf-8"><title>Linux Bundle</title>
<style>body{margin:0;height:100vh;display:grid;place-items:center;background:#0f172a;color:#f8fafc;font:26px DejaVu Sans,sans-serif}h1{color:#38bdf8}</style>
</head><body><main><h1>Bezel Linux AppImage</h1><p>GTK3 + WebKit2GTK 4.1</p></main></body></html>
HTML
cat >"$app/native/app.cl" <<'CL'
#[no_mangle]
pub extern "C" fn bezel_clack_start() -> i64 {
    crate::desktop::window_options("{\"width\":640,\"height\":480}");
    let opened = crate::desktop::window("status", "open", "{\"url\":\"index.html?status\",\"width\":300}");
    if opened != "null" { return 9; }
    std::thread::spawn(crate::jobs::greet, 0);
    0
}
#[no_mangle]
pub extern "C" fn bezel_clack_ipc(cmd: String, payload: String) -> String {
    if cmd == "native.later" { std::thread::spawn(crate::jobs::answer, crate::desktop::defer()); return "null"; }
    if cmd == "native.where" { return "\"" + crate::desktop::resource("data/words.txt") + "|" + crate::desktop::caller() + "\""; }
    if cmd == "native.typed" { return crate::desktop::error("{\"code\":\"expired\"}"); }
    if cmd == "native.bytes" {
        let ticket = crate::desktop::defer();
        if payload == "1" { crate::desktop::reject_json(ticket, "{\"code\":\"later\"}"); }
        else { crate::desktop::resolve_bytes(ticket, "a\nb"); }
        return "null";
    }
    if cmd == "native.big" {
        let mut text = "a clack reply ".to_string();
        while text.len() < 600000 { text = text.clone() + text; }
        return "\"" + text + "\"";
    }
    if cmd == "native.push" { return crate::desktop::emit_bytes("", "data", "xyz").to_string(); }
    if cmd == "native.app" {
        let tray = crate::desktop::tray("{\"title\":\"t\",\"menu\":[{\"id\":\"a\",\"title\":\"A\"}]}");
        let bad = crate::desktop::tray("{\"icon\":\"no.png\"}");
        let gone = crate::desktop::tray("");
        return format!("[{},{},{},{},{},{}]", tray, bad, gone, crate::desktop::activate(), crate::desktop::hide_app(), crate::desktop::dock_icon(false));
    }
    ""
}
#[no_mangle]
pub extern "C" fn bezel_clack_stop() { eprintln!("clack stopped"); }
CL
cat >"$app/native/jobs.cl" <<'CL'
pub fn answer(ticket: i64) -> i64 { crate::desktop::resolve(ticket, "\"from a Clack thread\"") }
pub fn greet(n: i64) -> i64 {
    let state = crate::desktop::window("", "state", "{}");
    crate::desktop::window("", "setTitle", "{\"title\":\"greeted\"}");
    n
}
CL
cat >"$tmp/helper.c" <<'C'
#include <stdio.h>
int main(void) { puts("helper-ok"); return 0; }
C
cc -O2 "$tmp/helper.c" -o "$app/bin/helper"
echo "words" >"$app/res/data/words.txt"
printf '#!/bin/sh\necho script\n' >"$app/res/run.sh"
chmod 755 "$app/res/run.sh"
python3 - "$app/icon.png" <<'PY'
import struct, sys, zlib
def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t+d) & 0xffffffff)
raw = b"".join(b"\x00" + b"\x38\xbd\xf8" * 32 for _ in range(32))
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 32, 32, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")
open(sys.argv[1], "wb").write(png)
PY

img="$tmp/Linux Bundle.AppImage"
(cd "$tmp" && "$B" build --release "$app" >"$tmp/build.out")
[[ $(cat "$tmp/build.out") == "Built $img" ]] || fail "build output: $(cat "$tmp/build.out")"
[[ -x "$img" ]] || fail "AppImage not executable"

arch=$(uname -m)
case "$arch" in
    x86_64)  rlen=944632; rsha=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d ;;
    aarch64) rlen=936456; rsha=00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444 ;;
    *) fail "unsupported arch $arch" ;;
esac
python3 - "$img" "$rlen" "$rsha" <<'PY'
import hashlib, pathlib, sys
d = pathlib.Path(sys.argv[1]).read_bytes()
rlen, rsha = int(sys.argv[2]), sys.argv[3]
assert d[:11] == b'\x7fELF\x02\x01\x01\x00AI\x02', d[:16]
assert hashlib.sha256(d[:rlen]).hexdigest() == rsha
assert d[rlen:rlen+4] == b'hsqs', d[rlen:rlen+8]
print(f"PASS AppImage header: AI\\x02 type-2 runtime ({rlen} bytes, SHA-256 verified) + squashfs ({len(d)-rlen} bytes)")
PY

unsquashfs -o "$rlen" -d "$tmp/AppDir" "$img" >/dev/null
desktop-file-validate "$tmp/AppDir/com.example.linux-bundle.desktop"
[[ -x "$tmp/AppDir/AppRun" && -x "$tmp/AppDir/usr/bin/linux-bundle" && -x "$tmp/AppDir/usr/bin/helper" ]] || fail "AppDir missing executables"
[[ $("$tmp/AppDir/usr/bin/helper") == helper-ok ]] || fail "helper failed"
[[ -f "$tmp/AppDir/com.example.linux-bundle.png" && -f "$tmp/AppDir/.DirIcon" ]] || fail "missing icon"
[[ -f "$tmp/AppDir/usr/share/resources/data/words.txt" && -x "$tmp/AppDir/usr/share/resources/run.sh" ]] || fail "missing resources"

# A system without WebKitGTK: the person is told what to install, and an update gives the version before back.
mkdir "$tmp/without"
printf '#!/bin/sh\n' >"$tmp/without/ldconfig"
printf '#!/bin/sh\necho "	libwebkit2gtk-4.1.so.0 => not found"\n' >"$tmp/without/ldd"
printf '#!/bin/sh\nfor a; do printf "%%s\\n" "$a"; done >"%s"\n' "$tmp/told" >"$tmp/without/zenity"
printf '#!/bin/sh\necho "before $* ${APPDIR-none}"\n' >"$tmp/old.AppImage.previous"
chmod +x "$tmp/without/"* "$tmp/old.AppImage.previous"
echo new >"$tmp/old.AppImage"
told=$(env PATH="$tmp/without:$PATH" DISPLAY=:0 APPDIR="$tmp/AppDir" APPIMAGE="$tmp/old.AppImage" "$tmp/AppDir/AppRun" --x "a b" 2>"$tmp/log") || fail "AppRun did not give the version before back"
[[ $told == 'before --x a b none' && ! -e "$tmp/old.AppImage.previous" ]] || fail "AppRun gave <$told>"
grep -q 'apt install libwebkit2gtk-4.1-0' "$tmp/log" && grep -q 'version you had before is back' "$tmp/told" || fail "AppRun does not say what is missing"
if env PATH="$tmp/without:$PATH" DISPLAY= WAYLAND_DISPLAY= APPIMAGE="$tmp/old.AppImage" "$tmp/AppDir/AppRun" 2>"$tmp/log"; then fail "AppRun started without a web view"; fi
# A new download beside what an old update left: both have to be new.
printf '#!/bin/sh\ncase "$1" in *.previous) ;; *) echo "$1" ;; esac\n' >"$tmp/without/find"; chmod +x "$tmp/without/find"
echo old >"$tmp/old.AppImage.previous"; chmod +x "$tmp/old.AppImage.previous"; echo new >"$tmp/old.AppImage"
if env PATH="$tmp/without:$PATH" DISPLAY= WAYLAND_DISPLAY= APPDIR="$tmp/AppDir" APPIMAGE="$tmp/old.AppImage" "$tmp/AppDir/AppRun" 2>"$tmp/log"; then fail "AppRun started without a web view"; fi
[[ $(cat "$tmp/old.AppImage") == new ]] || fail "AppRun put an old version over a new download"
# A file left over from an update long ago stays, and so does the version in use; "find" plays the clock.
printf '#!/bin/sh\n' >"$tmp/without/find"; chmod +x "$tmp/without/find"
echo old >"$tmp/old.AppImage.previous"; echo new >"$tmp/old.AppImage"
if env PATH="$tmp/without:$PATH" DISPLAY= WAYLAND_DISPLAY= APPDIR="$tmp/AppDir" APPIMAGE="$tmp/old.AppImage" "$tmp/AppDir/AppRun" 2>"$tmp/log"; then fail "AppRun started without a web view"; fi
[[ $(cat "$tmp/old.AppImage") == new && $(cat "$tmp/old.AppImage.previous") == old ]] || fail "AppRun put an old version over the one in use"
# Without ldd nobody knows what is missing: the app is started.
mkdir "$tmp/noldd"
for t in sh dirname env sed grep find mv; do ln -s "$(command -v $t)" "$tmp/noldd/$t"; done
printf '#!/bin/sh\n' >"$tmp/noldd/ldconfig"; chmod +x "$tmp/noldd/ldconfig"
cp -a "$tmp/AppDir" "$tmp/AppDir2"
printf '#!/bin/sh\necho "$APPIMAGE"\n' >"$tmp/AppDir2/usr/bin/linux-bundle"
sed -i 's|:/usr/sbin:/sbin||; s|:-/usr/bin:/bin||' "$tmp/AppDir2/AppRun"
told=$(PATH="$tmp/noldd" APPDIR="$tmp//AppDir2/" APPIMAGE="$tmp/old.AppImage" "$tmp/AppDir2/AppRun")
[[ $told == "$tmp/old.AppImage" ]] || fail "AppRun without ldd, or with another spelling of its folder: <$told>"
echo "PASS AppRun says what is missing, and an update gives the version before back"

# An update is started by the version before: what points into its folder is gone, everything else stays.
mkdir -p "$tmp/.mount_new/usr/bin"
cp "$tmp/AppDir/AppRun" "$tmp/.mount_new/AppRun"
printf '#!/bin/sh\nprintf "%%s|" "$APPDIR" "$XDG_DATA_DIRS" "$LD_LIBRARY_PATH" "${GTK_PATH-none}" "${GTK_THEME-none}" "$OWN" "$1"\n' >"$tmp/.mount_new/usr/bin/linux-bundle"
chmod +x "$tmp/.mount_new/usr/bin/linux-bundle"
told=$(env APPDIR=/tmp/.mount_old XDG_DATA_DIRS="/tmp/.mount_old/usr/share:/usr/share:/a b/*" LD_LIBRARY_PATH=/tmp/.mount_old/usr/lib:/opt/lib \
    GTK_PATH=/tmp/.mount_old/usr/lib/gtk-3.0 GTK_EXE_PREFIX=/tmp/.mount_old/usr GTK_THEME=Adwaita:light OWN="$tmp/.mount_new/x" "$tmp/.mount_new/AppRun" "a  b")
[[ $told == "$tmp/.mount_new|/usr/share:/a b/*|/opt/lib|none|none|$tmp/.mount_new/x|a  b|" ]] || fail "AppRun keeps what points to the version before: <$told>"
echo "PASS AppRun lets go of the version before"

# On native Linux (non-Rosetta), execute the AppImage binary itself via --appimage-extract-and-run.
# Under Rosetta 2 x86_64 emulation, binfmt_misc rejects AI\x02 in EI_PAD, so run AppDir/AppRun directly.
runner=("$tmp/AppDir/AppRun")
if [[ ${BEZEL_NO_ASAN:-0} != 1 ]]; then
    runner=("$img" "--appimage-extract-and-run")
fi

mkdir -p "$tmp/bundle_home"
eval_js="const why = p => p.then(() => 'allowed', e => e);
for (let i = 0; i < 100 && (await bezel.invoke('bezel.window.state')).title !== 'greeted'; i++) await new Promise(r => setTimeout(r, 20));
const data = new Promise(r => bezel.on('data', r));
await bezel.invoke('native.push');
return [location.origin, await bezel.invoke('bezel.window.list'), (await bezel.invoke('bezel.window.state')).title,
  await bezel.invoke('native.later'), (await bezel.invoke('native.where')).endsWith('/usr/share/resources/data/words.txt|main'),
  await why(bezel.invoke('native.typed')), await why(bezel.invoke('native.bytes', 1)),
  [...new Uint8Array(await bezel.invoke('native.bytes'))], (await bezel.invoke('native.big')).length,
  [...new Uint8Array(await data)], await bezel.invoke('native.app'),
  await bezel.invoke('fs.write', {path:'notes/a.txt', content:'ok'}), await bezel.invoke('fs.list', {path:'notes'}), (await bezel.invoke('app.info')).identifier]"
got=$(cd / && HOME="$tmp/bundle_home" "${runner[@]}" --headless --auto-exit-ms 25000 --screenshot "$tmp/bundle_shot.png" --eval "$eval_js" 2>"$tmp/bundle.err") || { cat "$tmp/bundle.err" >&2; fail "AppImage run failed"; }
want='["tauri://localhost",["main","status"],"greeted","from a Clack thread",true,{"code":"expired"},{"code":"later"},[97,10,98],917504,[120,121,122],[0,-1,0,0,0,0],true,["a.txt"],"com.example.linux-bundle"]'
[[ $got == "$want" ]] || fail "AppImage eval gave <$got>"
grep -qx 'clack stopped' "$tmp/bundle.err" || fail "bezel_clack_stop did not run"
[[ $(cat "$tmp/bundle_home/.local/share/com.example.linux-bundle/notes/a.txt") == ok ]] || fail "XDG fs_roots"
python3 - "$tmp/bundle_shot.png" <<'PY'
import pathlib, struct, sys
raw = pathlib.Path(sys.argv[1]).read_bytes()
assert len(raw) > 1024 and raw[:8] == b'\x89PNG\r\n\x1a\n'
w, h = struct.unpack('>II', raw[16:24])
assert (w, h) == (640, 480), (w, h)
print(f"PASS AppImage screenshot: {w}x{h} PNG ({len(raw)} bytes)")
PY

# Validation & atomic replacement checks
if "$B" build -o "$tmp/wrong_ext" "$app" >"$tmp/log" 2>&1; then fail "accepted missing .AppImage suffix"; fi
grep -q '.AppImage' "$tmp/log" || fail "expected .AppImage error"
"$B" build --no-bundle -o "$tmp/plain_bin" "$app" >/dev/null
[[ -x "$tmp/plain_bin" ]] || fail "--no-bundle"
echo "not an appimage" >"$tmp/fake.AppImage"
if "$B" build -o "$tmp/fake.AppImage" "$app" >"$tmp/log" 2>&1; then fail "replaced non-AppImage file"; fi
grep -q 'not an AppImage' "$tmp/log" || fail "expected not an AppImage error"
# Rebuild in place (atomic replacement of existing AppImage)
"$B" build -o "$img" "$app" >/dev/null
# Script in helpers must be refused
sed -i 's|helpers = \["bin/helper"\]|helpers = ["res/run.sh"]|' "$app/bezel.toml"
if "$B" build -o "$img" "$app" >"$tmp/log" 2>&1; then fail "accepted script as helper"; fi
grep -q 'put scripts in' "$tmp/log" || fail "expected helper rejection"
# Escaping symlink in resources must be refused
sed -i 's|helpers = \["res/run.sh"\]|helpers = ["bin/helper"]|' "$app/bezel.toml"
ln -s /etc/hosts "$app/res/data/escape"
sed -i 's|"res/data/words.txt" = "data/words.txt"|"res/data" = "data"|' "$app/bezel.toml"
if "$B" build -o "$img" "$app" >"$tmp/log" 2>&1; then fail "accepted escaping symlink"; fi
grep -q 'outside the bundle' "$tmp/log" || fail "expected escaping symlink rejection"
echo "PASS AppImage validation, helper ELF check, symlink check, atomic replacement, --no-bundle"

echo "100% LINUX PASS"
