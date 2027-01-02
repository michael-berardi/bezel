#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# End-to-end: use the real native backend, never a browser or an HTTP server.
set -euo pipefail
cd "$(dirname "$0")/.."
export CLACK="${CLACK:-$HOME/.local/bin/clack}"
export BEZEL_NO_UPDATE_CHECK=1 # tests/update.sh turns it on again, offline
B="$PWD/build/bezel"
hello=examples/hello_desktop
notes=examples/notes_studio
tmp=$(mktemp -d /tmp/bezel-tests.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
new="$tmp/bezel_new_test"
shot="$tmp/bezel_hello.png"
bin="$tmp/hello_desktop_bin"
fail() { echo "FAIL: $*" >&2; exit 1; }
equal() { [[ $1 == "$2" ]] || fail "expected <$2>, got <$1>"; }
deny() {
    if "$B" "$@" >"$tmp/log" 2>&1; then fail "unexpected grant: $*"; fi
    grep -q 'capability denied' "$tmp/log" || { cat "$tmp/log"; fail "expected denial: $*"; }
}

mkdir -p build
"$CLACK" --version
"$CLACK" test .
"$CLACK" build --release -o build/bezel .
equal "$("$B" --version)" 'bezel 0.7.14'
grep -qx '#define BEZEL_VERSION "0.7.14"' platform/bezel_platform.h || fail 'bezel_platform.h names another version'
"$B" --help | grep -q 'ipc-call'
"$B" --help | grep -q 'bezel mirror <dir>'
"$B" doctor --json >"$tmp/doctor.json"
"$B" inspect "$hello" --json >"$tmp/inspect.json"
"$B" new "$new"
[[ -f "$new/web/index.html" && -f "$new/web/app.js" && -f "$new/web/style.css" ]] || fail 'scaffold missing files'
mkdir "$new/web/nested"
printf '\000\377\001\200\040' >"$new/web/nested/image.bin"
"$B" inspect "$new" --json >"$tmp/new.json"
python3 - "$tmp" "$hello" "$new" <<'PY'
import hashlib, json, os, pathlib, platform, subprocess, sys
tmp, hello, new = map(pathlib.Path, sys.argv[1:])
d = json.loads((tmp/'doctor.json').read_bytes())
print(d)
assert d['backend'] == {'Darwin':'AppKit + WKWebView', 'Linux':'GTK3 + WebKit2GTK', 'Windows':'Win32 + WebView2'}[platform.system()]
clack = subprocess.check_output([os.environ['CLACK'], '--version'], text=True).split()[1]
assert d['bezel'] == '0.7.14' and d['clack'] == clack and d['arch'] and d['capability_engine']
for base, file in [(hello, 'inspect.json'), (new, 'new.json')]:
    root = base/'web'
    data = json.loads((tmp/file).read_bytes())
    assert 'ping' in data['capabilities']
    expected = {str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in root.rglob('*') if p.is_file()}
    assert {a['path']:a['sha256'] for a in data['assets']} == expected
PY
CLACK=/nonexistent/clack "$B" doctor --json | grep -q '"clack":"not found"' || fail 'doctor must report a missing compiler'
echo 'PASS native CLI, doctor, scaffold, recursive binary manifest'
tests/update_notice.sh

payload='{"n":21}'
expected='{"pong":true,"echo":{"n":21}}'
expr="await window.bezel.invoke('ping', $payload)"
equal "$("$B" ipc-call "$hello" ping "$payload")" "$expected"
equal "$("$B" ipc-call "$hello" crypto.sha256 '{"text":"abc"}')" '"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"'
equal "$("$B" ipc-call "$hello" json.canonical '{"z":2,"a":1}')" '{"a":1,"z":2}'
"$B" ipc-call "$hello" app.info null | grep -q 'Hello Desktop'
deny ipc-call "$hello" fs.write '{"path":"notes/a.md","content":"no"}'
deny ipc-call "$notes" fs.read '{"path":"/etc/passwd"}'
deny ipc-call "$notes" fs.read '{"path":"notes/../bezel.toml"}'
deny ipc-call "$notes" fs.read '{"path":"notes-other/a.md"}'
deny ipc-call "$notes" fs.read '{"path":"notes/Welcome.md\u0000../etc"}'
deny ipc-call "$notes" fs.list '{"path":"."}'
deny ipc-call "$notes" made.up null
cp "$notes/bezel.toml" "$new/bezel.toml"
mkdir "$new/notes" "$new/outside"
equal "$("$B" ipc-call "$new" fs.write '{"path":"notes/a.md","content":"hello"}')" true
equal "$("$B" ipc-call "$new" fs.read '{"path":"notes/a.md"}')" '"hello"'
equal "$("$B" ipc-call "$new" fs.list '{"path":"notes"}')" '["a.md"]'
printf secret >"$new/outside/locked"
ln -s ../outside "$new/notes/link"
ln -s ../outside/locked "$new/notes/locked"
deny ipc-call "$new" fs.read '{"path":"notes/locked"}'
deny ipc-call "$new" fs.write '{"path":"notes/locked","content":"no"}'
deny ipc-call "$new" fs.write '{"path":"notes/link/new","content":"no"}'
deny ipc-call "$new" fs.list '{"path":"notes/link"}'
equal "$(cat "$new/outside/locked")" secret
[[ ! -e "$new/outside/new" ]] || fail 'write escaped root'
sed 's/"fs:write"/"app:info"/' "$notes/bezel.toml" >"$new/bezel.toml"
deny ipc-call "$new" fs.write '{"path":"notes/a.md","content":"no"}'
printf '\nunknown = true\n' >>"$new/bezel.toml"
if "$B" inspect "$new" >"$tmp/log" 2>&1; then fail 'invalid config accepted'; fi
echo 'PASS IPC, SHA-256, policy, scoped filesystem, traversal and symlink rejection'

equal "$("$B" run "$hello" --headless --eval "$expr" --screenshot "$shot" --auto-exit-ms 15000)" "$expected"
python3 - "$shot" <<'PY'
import pathlib, struct, sys, zlib
raw = pathlib.Path(sys.argv[1]).read_bytes()
assert len(raw) > 1024 and raw.startswith(b'\x89PNG\r\n\x1a\n')
assert raw[12:16] == b'IHDR' and raw[-8:-4] == b'IEND'
assert min(struct.unpack('>II', raw[16:24])) > 0
assert zlib.crc32(raw[12:29]) == struct.unpack('>I', raw[29:33])[0]
print(f'PASS headless WebView, exact ping, PNG ({len(raw)} bytes)')
PY
equal "$("$B" run "$notes" --headless --eval "(await window.bezel.invoke('fs.read',{path:'notes/Welcome.md'})).startsWith('# A quieter place')" --auto-exit-ms 15000)" true
"$B" build --release -o "$bin" "$hello"
(
    cd /tmp
    equal "$("$bin" --version)" 'Hello Desktop 1.0.0'
    equal "$("$bin" -V)" 'Hello Desktop 1.0.0'
    "$bin" --help | grep -q 'Hello Desktop 1.0.0'
    "$bin" --help | grep -q -- '--headless'
    "$bin" -h | grep -q -- '--mirror'
    equal "$("$bin" --headless --eval "'--help'" --auto-exit-ms 15000)" '"--help"'
    "$bin" --manifest >"$tmp/embedded.json"
    cmp "$tmp/inspect.json" "$tmp/embedded.json"
    equal "$("$bin" --headless --eval "$expr" --auto-exit-ms 15000)" "$expected"
    equal "$("$bin" --headless --eval "[location.protocol,document.title,await window.bezel.invoke('fs.list',{path:'notes'}).then(()=>true,()=>false)]" --auto-exit-ms 15000)" '["bezel:","Hello Desktop",false]'
)
echo 'PASS standalone native bundle, embedded manifest, origin and policy'

# Mirror: a hidden, non-persistent twin where every side effect is denied.
printf 'h1 { color: rgb(1, 2, 3) !important; letter-spacing: 3px !important; }\n' >"$tmp/hot.css"
printf 'document.title = "Hot title";\nwindow.hotPatched = await window.bezel.invoke("ping", {hot: true});\n' >"$tmp/hot.js"
probe="const no = e => JSON.parse(e.message), h1 = getComputedStyle(document.querySelector('h1'));
return {
  color: h1.color, spacing: h1.letterSpacing, tag: document.getElementById('__bezel_mirror_hot_css').tagName,
  title: document.title, patched: window.hotPatched, size: [innerWidth, innerHeight],
  focused: document.hasFocus(), stored: localStorage.getItem('mirror-test'),
  ping: await bezel.invoke('ping', {n: 21}), name: (await bezel.invoke('app.info')).name,
  sha: await bezel.invoke('crypto.sha256', {text: 'abc'}),
  write: await bezel.invoke('fs.write', {path: 'notes/a.md', content: 'no'}).catch(no),
  clipboard: await bezel.clipboard.write('no').catch(no),
  dialog: await bezel.dialog.saveFile().catch(no),
  retitle: await bezel.window.setTitle('no').catch(no),
  unknown: await bezel.invoke('made.up').catch(no),
  kept: localStorage.setItem('mirror-test', 'leaked')
};"
cat >"$tmp/mirror_check.py" <<'PY'
import json, pathlib, struct, sys
report, shot, name = json.loads(pathlib.Path(sys.argv[1]).read_text()), sys.argv[2], sys.argv[3]
assert report['ok'] is True and report['mirror'] is True and report['effect_denied'] is True, report
assert report['app'] == name and report['url'] == 'bezel://app/index.html', report
assert report['viewport'] == {'width': 375, 'height': 812}, report
assert report['screenshot'] == shot and report['denied_count'] == 5, report
got = report['eval']
assert got['color'] == 'rgb(1, 2, 3)' and got['spacing'] == '3px' and got['tag'] == 'STYLE', got
assert got['title'] == 'Hot title' and got['patched'] == {'pong': True, 'echo': {'hot': True}}, got
assert got['size'] == [375, 812] and got['focused'] is False and got['stored'] is None, got
assert got['ping'] == {'pong': True, 'echo': {'n': 21}} and got['name'] == name, got
assert got['sha'] == 'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad', got
commands = {'write': 'fs.write', 'clipboard': 'bezel.clipboard.write', 'dialog': 'bezel.dialog.saveFile',
            'retitle': 'bezel.window.setTitle', 'unknown': 'made.up'}
for key, command in commands.items():
    assert got[key] == {'ok': False, 'denied_by': 'mirror', 'command': command}, (key, got[key])
raw = pathlib.Path(shot).read_bytes()
assert len(raw) > 1024 and raw.startswith(b'\x89PNG\r\n\x1a\n') and raw[-8:-4] == b'IEND'
width, height = struct.unpack('>II', raw[16:24])
assert width % 375 == 0 and width * 812 == height * 375, (width, height)
print(f'  mirror report and {width}x{height} PNG ({len(raw)} bytes) verified')
PY
mirror_args=(--hot-css "$tmp/hot.css" --hot-js "$tmp/hot.js" --width 375 --height 812 --eval "$probe" --auto-exit-ms 15000 --json)
# Run twice: the second run proves the first left no localStorage behind.
for round in 1 2; do
    rm -f "$tmp/mirror.png"
    "$B" mirror "$hello" "${mirror_args[@]}" --screenshot "$tmp/mirror.png" >"$tmp/mirror.json"
    python3 "$tmp/mirror_check.py" "$tmp/mirror.json" "$tmp/mirror.png" 'Hello Desktop'
done
equal "$("$B" mirror "$hello" --eval 'document.title')" '"Hello Desktop"'
equal "$("$B" run "$hello" --headless --width 500 --height 400 --eval '[innerWidth, innerHeight]')" '[500,400]'
# A granted write stays denied in the mirror; reads still see the real files.
cp -R "$notes" "$tmp/notes_app"
before=$(cd "$tmp/notes_app" && find . -type f -exec shasum -a 256 {} + | sort | shasum -a 256)
# (Keep JS with braces and commas in variables: bash would brace-expand it inside "$(...)".)
reads="[(await bezel.invoke('fs.read', {path: 'notes/Welcome.md'})).startsWith('# A quieter place'), (await bezel.invoke('fs.list', {path: 'notes'})).includes('Welcome.md'), await bezel.invoke('fs.write', {path: 'notes/Welcome.md', content: 'no'}).catch(e => JSON.parse(e.message).denied_by), await bezel.invoke('fs.write', {path: 'notes/new.md', content: 'no'}).catch(e => JSON.parse(e.message).denied_by)]"
write="await bezel.invoke('fs.write', {path: 'notes/new.md', content: 'yes'})"
equal "$("$B" mirror "$tmp/notes_app" --eval "$reads")" '[true,true,"mirror","mirror"]'
[[ ! -e "$tmp/notes_app/notes/new.md" ]] || fail 'mirror wrote a file'
equal "$(cd "$tmp/notes_app" && find . -type f -exec shasum -a 256 {} + | sort | shasum -a 256)" "$before"
equal "$("$B" run "$tmp/notes_app" --headless --eval "$write")" true
equal "$(cat "$tmp/notes_app/notes/new.md")" yes
# Failures are reported, never hidden: bad options, a throwing patch, a deadline.
for bad in "--hot-css $tmp/hot.css" '--json' '--allow-mirror-read native:add'; do
    if "$B" run "$hello" --headless $bad --eval 1 >"$tmp/log" 2>&1; then fail "accepted without --mirror: $bad"; fi
    grep -q 'need --mirror' "$tmp/log" || fail "expected a mirror usage error: $bad"
done
if "$B" mirror "$hello" --hot-css "$tmp/missing.css" >"$tmp/log" 2>&1; then fail 'missing hot CSS accepted'; fi
if "$B" mirror "$hello" --width 0 >"$tmp/log" 2>&1; then fail 'invalid width accepted'; fi
if "$B" mirror "$hello" --bogus >"$tmp/log" 2>&1; then fail 'unknown option accepted'; fi
echo 'throw new Error("patch failed")' >"$tmp/bad.js"
if "$B" mirror "$hello" --hot-js "$tmp/bad.js" --json >"$tmp/mirror.json" 2>"$tmp/log"; then fail 'throwing hot JS passed'; fi
grep -q '"ok":false' "$tmp/mirror.json" && grep -q 'patch failed' "$tmp/log" || fail 'throwing hot JS not reported'
code=0
"$B" mirror "$hello" --eval 'await new Promise(() => {})' --auto-exit-ms 400 --json >"$tmp/mirror.json" 2>/dev/null || code=$?
equal "$code" 3
grep -q '"ok":false' "$tmp/mirror.json" || fail 'deadline not reported'
echo 'PASS bezel mirror: hidden, non-persistent, hot CSS and JS, viewport, effects denied, JSON report'

# Overlay traffic-light safe-area CSS vars and collision guard (macOS).
if [[ $(uname -s) == Darwin ]]; then
    ov="$tmp/overlay_app"
    mkdir -p "$ov/web"
    cat >"$ov/bezel.toml" <<'TOML'
[app]
name = "OverlayTest"
version = "0.1.0"

[window]
title = "OverlayTest"
width = 900
height = 600
title_bar = "overlay"
traffic_light_position = [16, 22]
TOML
    cat >"$ov/web/index.html" <<'HTML'
<!doctype html><meta charset="utf-8"><style>
html,body{margin:0;padding:0;height:100%;display:flex;font-family:-apple-system,sans-serif}
.rail{width:56px;border-right:1px solid #444;background:#111}
.side{flex:1;padding:10px 0 0 6px}
</style><div class="rail"></div><div class="side"><div class="title">Sample Workspace</div></div>
HTML
    # Colliding narrow rail + header text must fail mirror and report divider + text collisions.
    if "$B" mirror "$ov" --json >"$tmp/ov_bad.json" 2>"$tmp/ov_bad.log"; then fail 'colliding overlay app passed mirror'; fi
    grep -q 'traffic-light collision detected' "$tmp/ov_bad.log" || fail 'missing traffic-light collision diagnostic'
    python3 - "$tmp/ov_bad.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d['ok'] is False, d
cols = d['chrome']['collisions']
kinds = {c['kind'] for c in cols}
assert 'divider' in kinds and 'text' in kinds, cols
assert d['chrome']['trafficLights']['safeLeft'] >= 76, d['chrome']
PY
    # --allow-chrome-overlap lets mirror exit 0 while still reporting collisions.
    "$B" mirror "$ov" --allow-chrome-overlap --json >"$tmp/ov_allow.json" 2>/dev/null
    python3 - "$tmp/ov_allow.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d['ok'] is True and len(d['chrome']['collisions']) >= 2, d
PY
    # Reserving var(--bezel-safe-area-top) eliminates all collisions and passes mirror.
    cat >"$ov/web/index.html" <<'HTML'
<!doctype html><meta charset="utf-8"><style>
html,body{margin:0;padding:0;height:100%;font-family:-apple-system,sans-serif}
.side{width:240px;height:100%;border-right:1px solid #444}
.top{height:var(--bezel-safe-area-top)}
.title{padding:8px 14px}
</style><div class="side"><div class="top" data-bezel-drag-region></div><div class="title">Sample Workspace</div></div>
HTML
    "$B" mirror "$ov" --eval "({top:getComputedStyle(document.documentElement).getPropertyValue('--bezel-safe-area-top').trim(),left:getComputedStyle(document.documentElement).getPropertyValue('--bezel-safe-area-left').trim()})" --json >"$tmp/ov_ok.json"
    python3 - "$tmp/ov_ok.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d['ok'] is True, d
assert d['chrome']['collisions'] == [], d['chrome']
assert int(d['eval']['top'].replace('px','')) >= 32, d['eval']
assert int(d['eval']['left'].replace('px','')) >= 76, d['eval']
PY
    echo 'PASS overlay traffic-light safe-area CSS vars and collision guard'
fi

# The same mirror is built into every standalone app, at no cost in size.
(
    cd /tmp
    rm -f "$tmp/mirror.png"
    "$bin" --mirror "${mirror_args[@]}" --screenshot "$tmp/mirror.png" >"$tmp/mirror.json"
    python3 "$tmp/mirror_check.py" "$tmp/mirror.json" "$tmp/mirror.png" 'Hello Desktop'
    equal "$("$bin" --mirror --hot-css "$tmp/hot.css" --eval "getComputedStyle(document.querySelector('h1')).color")" '"rgb(1, 2, 3)"'
    plain="[getComputedStyle(document.querySelector('h1')).color, await bezel.invoke('fs.write', {path: 'a/b', content: ''}).catch(e => e.message)]"
    equal "$("$bin" --headless --eval "$plain")" '["rgb(242, 245, 252)","capability denied: fs:write"]'
)
for built in "$B" "$bin"; do
    cp "$built" "$tmp/stripped"
    strip "$tmp/stripped"
    size=$(wc -c <"$tmp/stripped" | tr -d ' ')
    echo "  stripped $(basename "$built"): $size bytes"
    # Built apps: 256 KiB on macOS arm64 (249 now). They are compiled for size and
    # leave out a tray they never use. The bezel command also has the updater and
    # the bundler, and the verified Clack installer (one additional 16 KiB
    # page on arm64; CLI now 538 KiB). Previously 505 KiB; Clack 0.8.0 added 21 KB of code for its faster memory, maps and JSON. (The file grows by 16 KiB at a time; it was 40 bytes
    # below a step when `center` and `level` added 662.) An app: 304 KiB; 0.4.9 made
    # one of 317 KB. 14 KB of it is the table that reads decimal numbers exactly.
    limit=327680 # 320 KiB: BZButtonStep + BZDimButtonsView + embedded --version (1 page)
    [[ $built != "$B" ]] || limit=573440 # 560 KiB: BZButtonStep + BZDimButtonsView + embedded --version (1 page)
    [[ $(uname -s) != Darwin || $size -le $limit ]] || fail "stripped $(basename "$built") grew to $size bytes"
done
echo 'PASS standalone mirror: hot CSS and JS, effects denied, screenshot, binary size'
# Build the plugin into the executable, then run without the source tree.
(
    plugin_tmp=$(mktemp -d /tmp/bezel-plugin.XXXXXX)
    trap 'rm -rf "$plugin_tmp"' EXIT
    mkdir -p "$plugin_tmp/app/web"
    echo '<!doctype html><title>Native test</title>' >"$plugin_tmp/app/web/index.html"
    cat >"$plugin_tmp/app/bezel.toml" <<'TOML'
[app]
name = "Native test"
[security]
capabilities = ["native:add"]
[native]
c_sources = ["plugin.c"]
macos_frameworks = ["CoreGraphics"]
TOML
    if [ "$(uname -s)" = Darwin ]; then
        echo 'link_libs = ["sqlite3"]' >>"$plugin_tmp/app/bezel.toml"
    fi
    cat >"$plugin_tmp/app/plugin.c" <<'C'
#include "bezel_platform.h"
#ifdef __APPLE__
#include <sqlite3.h>
#include <CoreGraphics/CoreGraphics.h>
#endif
#include <stdio.h>
#include <string.h>
#ifndef BEZEL_HAS_APP_PLUGIN
#error missing plugin flag
#endif
extern int bezel_plugin_emit_event(const char *, const char *);
char *bezel_app_ipc(const char *cmd, const char *payload) {
    int a, b;
#ifdef __APPLE__
    if (!sqlite3_libversion_number() || !CGRectIsEmpty(CGRectZero))
        return bezel_ipc_error("native dependency check failed");
#endif
    if (strcmp(cmd, "native.add") ||
        sscanf(payload, "{\"a\":%d,\"b\":%d}", &a, &b) != 2)
        return bezel_ipc_error("unexpected input");
    char *out = bezel_alloc(32);
    snprintf(out, 32, "%d", a + b);
    bezel_plugin_emit_event("sum", out);
    return out;
}
void bezel_app_shutdown(void) { fputs("shutdown\n", stderr); }
C
    ./build/bezel build -o "$plugin_tmp/standalone" "$plugin_tmp/app"
    rm -rf "$plugin_tmp/app"
    result=$("$plugin_tmp/standalone" --headless --eval "await window.bezel.invoke('native.add', {a: 19, b: 23})" 2>"$plugin_tmp/log")
    test "$result" = '42'
    grep -qx shutdown "$plugin_tmp/log"
    event=$("$plugin_tmp/standalone" --headless --auto-exit-ms 5000 --eval "await new Promise(resolve => { window.bezel.on('sum', resolve); window.bezel.invoke('native.add', {a: 4, b: 5}) })" 2>"$plugin_tmp/log")
    test "$event" = '9'
    denied=$("$plugin_tmp/standalone" --headless --eval "await window.bezel.invoke('native.ad').catch(e => e.message)" 2>"$plugin_tmp/log")
    test "$denied" = '"capability denied: native:ad"'
    # A mirror denies native commands unless the operator declares one read-only.
    add="await window.bezel.invoke('native.add', {a: 19, b: 23}).catch(e => JSON.parse(e.message))"
    mirrored=$("$plugin_tmp/standalone" --mirror --eval "$add" 2>"$plugin_tmp/log")
    test "$mirrored" = '{"ok":false,"denied_by":"mirror","command":"native.add"}'
    grep -qx shutdown "$plugin_tmp/log"
    test "$("$plugin_tmp/standalone" --mirror --allow-mirror-read native:ad --eval "$add" 2>/dev/null)" = "$mirrored"
    test "$("$plugin_tmp/standalone" --mirror --allow-mirror-read native:add --eval "$add" 2>/dev/null)" = '42'
    test "$("$plugin_tmp/standalone" --mirror --allow-mirror-read native:ad --eval "await window.bezel.invoke('native.ad').catch(e => e.message)" 2>/dev/null)" = '"capability denied: native:ad"'
    echo 'PASS standalone native plugin, exact sum, events, command policy, mirror gate and shutdown'
)
# Installed and found on PATH, `bezel build` must find its own platform sources.
(
    make install CLACK="$CLACK" PREFIX="$tmp/prefix" >/dev/null
    unset BEZEL_HOME
    mkdir "$tmp/elsewhere"
    cd "$tmp/elsewhere"
    export PATH="$tmp/prefix/bin:$PATH"
    bezel new app >/dev/null
    bezel build -o app-bin app >/dev/null
    [[ $(./app-bin --headless --eval "await window.bezel.invoke('ping', {n: 21})") == "$expected" ]] || fail 'installed build'
    ln -s "$tmp/prefix/bin/bezel" "$tmp/elsewhere/linked"
    ./linked build -o linked-bin app >/dev/null
)
echo 'PASS installed bezel builds from any directory, by name and through a symlink'
cc -g -O1 -fsanitize=address,undefined -Wall -Wextra -Wno-unused-parameter -Iplatform -o "$tmp/single_window" tests/single_window.c
"$tmp/single_window"
./tests/launch.sh
./tests/origin.sh
./tests/desktop.sh
./tests/bundle.sh
./tests/auto_clack.sh
./tests/update.sh
echo '100% PASS'
