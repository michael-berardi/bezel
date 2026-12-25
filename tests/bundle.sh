#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# An app with native Clack code, a large frontend and a macOS bundle. Runs
# headless and signs ad hoc: no window, no keychain, no network.
set -euo pipefail
cd "$(dirname "$0")/.."
B="$PWD/build/bezel"
tmp=$(mktemp -d /tmp/bezel-bundle.XXXXXX)
tmp=$(cd "$tmp" && pwd -P)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }
app="$tmp/app"
unset BEZEL_SIGN_IDENTITY

# ---- native Clack code, from the first moment of a launch
mkdir -p "$app/dist/assets" "$app/native"
cat >"$app/bezel.toml" <<'TOML'
[app]
name = "Big & Small"
version = "1.2.3"
web = "dist"
origin = "tauri://localhost"
dock_icon = false
[security]
capabilities = ["native:later", "native:seen", "native:where", "native:typed", "native:bytes", "native:big", "native:push", "native:app", "window:all", "window:control", "fs:list", "fs:write"]
fs_roots = ["notes"]
csp = "default-src 'self'; connect-src 'self' https://api.example.com"
[native]
clack_sources = ["native/app.cl", "native/jobs.cl"]
[updates]
repo = "some-one/big"
[window]
vibrancy = "sidebar"
traffic_light_position = [14, 25]
TOML
cat >"$app/native/app.cl" <<'CL'
#[axiom] extern "C" fn getpid() -> i32;
#[no_mangle]
pub extern "C" fn bezel_clack_start() -> i64 {
    let refuse = std::env::var("TEST_REFUSE").unwrap_or("");
    if refuse != "" { return refuse.parse_i64().unwrap_or(1); }
    crate::desktop::window_options("{\"width\":640,\"height\":480}");
    let opened = crate::desktop::window("status", "open", "{\"url\":\"index.html?status\",\"width\":300}");
    if opened != "null" { return 9; }
    let taken = crate::desktop::window("status", "open", "{}");
    if !taken.starts_with("!") { return 10; }
    std::thread::spawn(crate::jobs::greet, 0);
    0
}
#[no_mangle]
pub extern "C" fn bezel_clack_ipc(cmd: String, payload: String) -> String {
    if cmd == "native.later" { std::thread::spawn(crate::jobs::answer, crate::desktop::defer()); return "null"; }
    if cmd == "native.seen" { return std::json::stringify(std::json::parse("[\"" + std::env::var("TEST_SEEN").unwrap_or("") + "\"]").unwrap()); }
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
pub extern "C" fn bezel_clack_window_event(window: String, event: String, json: String) -> i64 {
    if event == "resize" && window == "main" { std::env::set_var("TEST_SEEN", window + ":" + event); }
    0
}
#[no_mangle]
pub extern "C" fn bezel_clack_stop() { eprintln!("clack stopped"); }
CL
cat >"$app/native/jobs.cl" <<'CL'
pub fn answer(ticket: i64) -> i64 { crate::desktop::resolve(ticket, "\"from a Clack thread\"") }
// Starts long before the page does, so it waits for the main window.
pub fn greet(n: i64) -> i64 {
    let state = crate::desktop::window("", "state", "{}");
    crate::desktop::window("", "setTitle", "{\"title\":\"greeted\"}");
    n
}
CL
python3 - "$app/dist" <<'PY'
import pathlib, random, sys
web, r = pathlib.Path(sys.argv[1]), random.Random(1)
(web / "index.html").write_text("<!doctype html><title>Big</title><p>text</p>")
for i in range(300):
    (web / f"assets/chunk-{i}.js").write_text("export const x='" + "".join(r.choices("abc \\\"?/*%", k=20000)).replace("\\", "\\\\").replace("'", "") + "';\n")
for i in range(6):
    (web / f"assets/f{i}.woff2").write_bytes(r.randbytes(1 << 20))
(web / "assets/every byte.bin").write_bytes(bytes(range(256)) * 9)
(web / "assets/empty.css").write_text("")
(web / "app.webmanifest").write_text("{}")
PY
"$B" build --release -o "$tmp/plain" "$app" >/dev/null
[[ -f "$tmp/plain" ]] || fail 'an app that asks for no bundle gets a program'
run() { "$@" --headless --auto-exit-ms 20000 --eval "$js" 2>"$tmp/log" || { cat "$tmp/log" >&2; return 1; }; }
js="const w = (o, a) => bezel.invoke('bezel.window.' + o, a), before = await w('state');
for (let i = 0; i < 100 && (await w('state')).title !== 'greeted'; i++) await new Promise(r => setTimeout(r, 20));
await w('setSize', {width: 700, height: 500}); await new Promise(r => setTimeout(r, 200));
return [await w('list'), before.width, (await w('state')).title, await bezel.invoke('native.later'), await bezel.invoke('native.seen')]"
got=$(run "$tmp/plain")
if [[ $(uname -s) == Darwin ]]; then
    [[ $got == '[["main","status"],640,"greeted","from a Clack thread",["main:resize"]]' ]] || fail "clack app gave <$got>"
fi
grep -qx 'clack stopped' "$tmp/log" || fail 'bezel_clack_stop did not run'
if [[ $(uname -s) == Darwin ]]; then
    # The system asks what kind of app it is when AppKit starts: no Dock icon, not for a moment either.
    mkdir -p "$tmp/Early.app/Contents/MacOS"; cp "$tmp/plain" "$tmp/Early.app/Contents/MacOS/Early"
    printf '<?xml version="1.0"?><plist version="1.0"><dict><key>CFBundleExecutable</key><string>Early</string><key>CFBundleIdentifier</key><string>test.bezel.early</string><key>CFBundlePackageType</key><string>APPL</string></dict></plist>' >"$tmp/Early.app/Contents/Info.plist"
    "$tmp/Early.app/Contents/MacOS/Early" --headless --auto-exit-ms 4000 >/dev/null 2>&1 & early=$!
    kinds=; while kill -0 $early 2>/dev/null; do
        asn=$(lsappinfo find "pid=$early" | grep -o 'ASN:[0-9a-fx-]*[0-9a-f]' || true)
        [[ -z $asn ]] || kinds+=$(lsappinfo info "$asn" | grep -o 'type="[A-Za-z]*"' || true)
    done
    wait $early || true
    [[ $kinds == *UIElement* && $kinds != *Foreground* ]] || fail "a headless app is listed as <${kinds:0:200}>"
fi
code=0; TEST_REFUSE=5 "$tmp/plain" --headless --eval 1 >"$tmp/out" 2>"$tmp/log" || code=$?
[[ $code == 5 && ! -s "$tmp/out" ]] && grep -q 'refused to start (5)' "$tmp/log" || fail "a refused start gave $code"
code=0; TEST_REFUSE=256 "$tmp/plain" --headless --eval 1 >"$tmp/out" 2>/dev/null || code=$?
[[ $code == 1 ]] || fail "a refused start must not look like success: $code"
echo 'PASS native Clack code: start hook, window, handler, thread, deferred answer, refusal, stop'
if [[ $(uname -s) == Darwin ]]; then
    js="const why = p => p.then(() => 'allowed', e => e);
const data = new Promise(r => bezel.on('data', r));
await bezel.invoke('native.push');
return [location.origin, bezel.window.label, await why(bezel.invoke('native.typed')), await why(bezel.invoke('native.bytes', 1)),
  [...new Uint8Array(await bezel.invoke('native.bytes'))], (await bezel.invoke('native.big')).length,
  [...new Uint8Array(await data)], await bezel.invoke('native.app')]"
    got=$(run "$tmp/plain")
    [[ $got == '["tauri://localhost","main",{"code":"expired"},{"code":"later"},[97,10,98],917504,[120,121,122],[0,-1,0,0,0,0]]' ]] || fail "clack desktop calls gave <$got>"
    echo 'PASS bezel.toml and Clack: page origin, material and window buttons, errors with values, bytes, large replies, tray and app calls'
fi

js="const h = async p => { const r = await fetch(p), d = new Uint8Array(await crypto.subtle.digest('SHA-256', await r.arrayBuffer()));
  return [r.headers.get('content-type'), [...d].map(x => x.toString(16).padStart(2, '0')).join(''), r.headers.get('content-security-policy')]; };
const part = await fetch('assets/f1.woff2', {headers: {Range: 'bytes=100-299'}});
return {bin: await h('assets/every byte.bin'), js: await h('assets/chunk-7.js'), font: await h('assets/f3.woff2'), css: await h('assets/empty.css'), man: await h('app.webmanifest'),
  part: [part.status, (await part.arrayBuffer()).byteLength], gone: (await fetch('assets/none.js')).status}"
run "$tmp/plain" >"$tmp/served.json"
python3 - "$tmp" <<'PY'
import hashlib, json, pathlib, sys
tmp = pathlib.Path(sys.argv[1]); web = tmp / "app/dist"; got = json.loads((tmp / "served.json").read_text())
for key, file, kind in (("bin", "assets/every byte.bin", "application/octet-stream"), ("js", "assets/chunk-7.js", "text/javascript; charset=utf-8"),
                        ("font", "assets/f3.woff2", "font/woff2"), ("css", "assets/empty.css", "text/css; charset=utf-8"),
                        ("man", "app.webmanifest", "application/manifest+json; charset=utf-8")):
    want = [kind, hashlib.sha256((web / file).read_bytes()).hexdigest(), "default-src 'self'; connect-src 'self' https://api.example.com"]
    assert got[key] == want, (key, got[key], want)
assert got["part"] == [206, 200] and got["gone"] == 404, got
PY
echo 'PASS large frontend: every byte, type and page rule as built, from another folder than web/'
[[ $(uname -s) == Darwin ]] || exit 0

# ---- the bundle
cat >"$tmp/tool.c" <<'C'
#include <stdio.h>
int main(void) { puts("tool"); return 0; }
C
mkdir -p "$app/res/node/lib/bin" "$app/res/Mini.app/Contents/MacOS" "$app/bin"
clang -o "$app/bin/helper" "$tmp/tool.c"
cp "$app/bin/helper" "$app/res/node/node"
cp "$app/bin/helper" "$app/res/node/lib/kept"
cp "$app/bin/helper" "$app/res/Mini.app/Contents/MacOS/mini"
clang -dynamiclib -o "$app/res/node/lib/addon.dylib" "$tmp/tool.c"
printf '\312\376\272\276\000\000\000\064class' >"$app/res/node/lib/Java.class"
printf '#!/bin/sh\necho script\n' >"$app/res/run me.sh"
chmod 700 "$app/res/run me.sh"
ln -s ../kept "$app/res/node/lib/bin/kept"
echo words >"$app/res/words.txt"; chmod 600 "$app/res/words.txt"
xattr -w com.apple.FinderInfo "$(printf '%032d' 1)" "$app/res/words.txt"
plist() { printf '<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict>%s</dict></plist>\n' "$1"; }
plist '<key>CFBundleIdentifier</key><string>com.example.mini</string><key>CFBundleExecutable</key><string>mini</string><key>CFBundlePackageType</key><string>APPL</string>' >"$app/res/Mini.app/Contents/Info.plist"
plist '<key>NSScreenCaptureUsageDescription</key><string>To show &amp; tell.</string>' >"$app/Extra.plist"
plist '<key>com.apple.security.cs.allow-jit</key><true/>' >"$app/node.entitlements"
plist '<key>com.apple.security.cs.disable-library-validation</key><true/>' >"$app/app.entitlements"
codesign --force --sign - --entitlements "$app/node.entitlements" "$app/res/node/lib/kept"
cp /System/Library/CoreServices/CoreTypes.bundle/Contents/Resources/GenericApplicationIcon.icns "$tmp/icon.icns"
sips -s format png -z 512 512 "$tmp/icon.icns" --out "$app/icon.png" >/dev/null
cp "$app/bezel.toml" "$tmp/base.toml"
cat >>"$app/bezel.toml" <<'TOML'
[bundle]
identifier = "com.example.bezel-bundle-test"
executable = "big"
icon = "icon.png"
category = "developer-tools"
copyright = "Copyright <2026> A & B"
minimum_macos = "13.0"
build = "45"
info_plist = "Extra.plist"
entitlements = "app.entitlements"
helpers = ["bin/helper"]
[bundle.resources]
"res/node/" = "node/"
"res/words.txt"   = "data/words.txt"
"res/run me.sh" = "run me.sh"
"res/Mini.app" = "Mini.app"
[bundle.entitlements]
"Resources/node/node" = "node.entitlements"
TOML
(cd "$tmp" && "$B" build --release "$app" >"$tmp/out")
made="$tmp/Big & Small.app"
[[ $(cat "$tmp/out") == "Built $made" ]] || fail "build said <$(cat "$tmp/out")>"
c="$made/Contents"
codesign --verify --strict --deep "$made"
python3 - "$c" <<'PY'
import os, pathlib, plistlib, re, subprocess, sys
c = pathlib.Path(sys.argv[1])
info = plistlib.loads((c / "Info.plist").read_bytes())
want = {"CFBundleName": "Big & Small", "CFBundleIdentifier": "com.example.bezel-bundle-test", "CFBundleExecutable": "big",
        "CFBundleShortVersionString": "1.2.3", "CFBundleVersion": "45", "CFBundlePackageType": "APPL", "CFBundleIconFile": "AppIcon",
        "LSMinimumSystemVersion": "13.0", "LSApplicationCategoryType": "public.app-category.developer-tools", "NSHighResolutionCapable": True,
        "NSHumanReadableCopyright": "Copyright <2026> A & B", "NSScreenCaptureUsageDescription": "To show & tell.",
        "NSPrincipalClass": "NSApplication", "CFBundleDevelopmentRegion": "en", "LSUIElement": True}
assert {k: info.get(k) for k in want} == want, info
assert (c / "Resources/AppIcon.icns").read_bytes()[:4] == b"icns"
assert not (c / "Resources/data/words.txt").stat().st_mode & 0o022 and (c / "Resources/data/words.txt").stat().st_mode & 0o044
assert os.access(c / "Resources/run me.sh", os.X_OK) and (c / "Resources/node/lib/bin/kept").is_symlink()
build = subprocess.run(["vtool", "-show-build", c / "MacOS/big"], capture_output=True, text=True).stdout
assert "minos 13.0" in build, build
def signed(path):
    text = subprocess.run(["codesign", "-dv", path], capture_output=True, text=True).stderr
    rights = subprocess.run(["codesign", "-d", "--entitlements", "-", "--xml", path], capture_output=True).stdout
    assert "runtime" in re.search(r"flags=\S+", text)[0], (path, text)
    return re.search(r"^Identifier=(.*)$", text, re.M)[1], sorted(plistlib.loads(rights)) if rights else []
jit = ["com.apple.security.cs.allow-jit"]
base = "com.example.bezel-bundle-test"
for path, name, rights in ((c / "MacOS/helper", base + ".helper", []), (c / "Resources/node/node", base + ".node", jit),
                           (c / "Resources/node/lib/kept", base + ".kept", jit), (c / "Resources/node/lib/addon.dylib", base + ".addon.dylib", []),
                           (c / "Resources/Mini.app", "com.example.mini", []), (c.parent, base, ["com.apple.security.cs.disable-library-validation"])):
    assert signed(path) == (name, rights), (path, signed(path))
PY
echo 'PASS bundle: Info.plist, icon, resources, helper, minimum version, and nested signatures with their own entitlements'

home="$tmp/home"; mkdir "$home"
got=$(cd / && HOME="$home" "$c/MacOS/big" --mirror --auto-exit-ms 20000 --eval "1" 2>"$tmp/log") || { cat "$tmp/log" >&2; exit 1; }
[[ $got == 1 ]] || fail "mirror on fresh bundle gave <$got>"
[[ ! -e "$home/Library/Application Support/com.example.bezel-bundle-test" ]] || fail "mirror created Application Support"
js="return [await bezel.invoke('native.where'), await bezel.invoke('fs.write', {path: 'notes/a.txt', content: 'x'}), await bezel.invoke('fs.list', {path: 'notes'})]"
got=$(cd / && HOME="$home" run "$c/MacOS/big")
[[ $got == "[\"$c/Resources/data/words.txt|main\",true,[\"a.txt\"]]" ]] || fail "in the bundle: <$got>"
[[ $(cat "$home/Library/Application Support/com.example.bezel-bundle-test/notes/a.txt") == x ]] || fail 'fs_roots of a bundle'
if grep -aq 'bundle.entitlements\|node.entitlements' "$c/MacOS/big"; then fail 'the app holds its build settings'; fi
echo 'PASS bundle: runs from /, finds its resources and keeps its files in Application Support'

# ---- what must be refused, and what a failure leaves behind
before=$(codesign -dvvv "$made" 2>&1 | grep CDHash=)
refuse() { # <message> <toml to add to the base>
    { cat "$tmp/base.toml"; printf '%b\n' "$2"; } >"$app/bezel.toml"
    if (cd "$tmp" && "$B" build "$app") >"$tmp/log" 2>&1; then fail "accepted: $2"; fi
    grep -qF -- "$1" "$tmp/log" || { cat "$tmp/log"; fail "expected <$1>"; }
}
id='[bundle]\nidentifier = "com.example.x"\n'
refuse 'identifier is' '[bundle]\nidentifier = "x"'
refuse 'expected key = value' "$id[bundle.resources]\n\"bad\""
refuse 'missing or unsafe file: gone' "$id[bundle.resources]\n\"gone\" = \"gone\""
refuse 'without ".."' "$id[bundle.resources]\n\"res\" = \"../../up\""
refuse 'put scripts in' "${id}helpers = [\"res/run me.sh\"]"
refuse 'comes from bezel.toml' "${id}info_plist = \"res/Mini.app/Contents/Info.plist\""
refuse 'names no program' "$id[bundle.entitlements]\n\"Resources/x\" = \"node.entitlements\""
refuse 'two resources with one name' "$id[bundle.resources]\n\"res/words.txt\" = \"a\"\n\"icon.png\" = \"a\""
ln -s /etc/hosts "$app/res/node/lib/out"
refuse 'outside the bundle' "$id[bundle.resources]\n\"res/node\" = \"node\""
rm "$app/res/node/lib/out"
sed 's/^\[security\]/[security]\nmedia = ["microphone"]/' "$tmp/base.toml" >"$tmp/media.toml"
cp "$tmp/base.toml" "$tmp/keep.toml"; cp "$tmp/media.toml" "$tmp/base.toml"
refuse 'NSMicrophoneUsageDescription' "$id"
cp "$tmp/keep.toml" "$tmp/base.toml"
export BEZEL_SIGN_IDENTITY='Developer ID Application: Nobody Real (ZZZZZZZZZZ)'
refuse '<identity>' "$id"
if grep -q 'Nobody' "$tmp/log"; then fail 'the signing identity was printed'; fi
unset BEZEL_SIGN_IDENTITY
[[ $(codesign -dvvv "$made" 2>&1 | grep CDHash=) == "$before" ]] || fail 'a failed build changed the last good app'
if "$B" build -o "$tmp/plain2" "$app" >"$tmp/log" 2>&1; then fail 'a bundle needs a name that ends in .app'; fi
"$B" build --no-bundle -o "$tmp/plain2" "$app" >/dev/null
[[ -f "$tmp/plain2" ]] || fail '--no-bundle'
mkdir "$tmp/other.app"
if "$B" build -o "$tmp/other.app" "$app" >"$tmp/log" 2>&1; then fail 'replaced a folder that is no app'; fi
"$B" build -o "$made" "$app" >/dev/null
codesign --verify --strict "$made"
[[ ! -e "$made/Contents/Resources/node" ]] || fail 'an old app was merged with the new one'
echo 'PASS bundle: bad settings are refused, a failure leaves the last app alone, and no identity is printed'
