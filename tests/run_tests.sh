#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# End-to-end: use the real native backend, never a browser or an HTTP server.
set -euo pipefail
cd "$(dirname "$0")/.."
export CLACK="${CLACK:-$HOME/.local/bin/clack}"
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
equal "$("$B" --version)" 'bezel 0.1.0'
"$B" --help | grep -q 'ipc-call'
"$B" doctor --json >"$tmp/doctor.json"
"$B" inspect "$hello" --json >"$tmp/inspect.json"
"$B" new "$new"
[[ -f "$new/web/index.html" && -f "$new/web/app.js" && -f "$new/web/style.css" ]] || fail 'scaffold missing files'
mkdir "$new/web/nested"
printf '\000\377\001\200\040' >"$new/web/nested/image.bin"
"$B" inspect "$new" --json >"$tmp/new.json"
python3 - "$tmp" "$hello" "$new" <<'PY'
import hashlib, json, pathlib, platform, sys
tmp, hello, new = map(pathlib.Path, sys.argv[1:])
d = json.loads((tmp/'doctor.json').read_bytes())
print(d)
assert d['backend'] == {'Darwin':'AppKit + WKWebView', 'Linux':'GTK3 + WebKit2GTK', 'Windows':'Win32 + WebView2'}[platform.system()]
assert d['clack'] == '0.2.0' and d['arch'] and d['capability_engine']
for base, file in [(hello, 'inspect.json'), (new, 'new.json')]:
    root = base/'web'
    data = json.loads((tmp/file).read_bytes())
    assert 'ping' in data['capabilities']
    expected = {str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in root.rglob('*') if p.is_file()}
    assert {a['path']:a['sha256'] for a in data['assets']} == expected
PY
echo 'PASS native CLI, doctor, scaffold, recursive binary manifest'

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
    "$bin" --manifest >"$tmp/embedded.json"
    cmp "$tmp/inspect.json" "$tmp/embedded.json"
    equal "$("$bin" --headless --eval "$expr" --auto-exit-ms 15000)" "$expected"
    equal "$("$bin" --headless --eval "[location.protocol,document.title,await window.bezel.invoke('fs.list',{path:'notes'}).then(()=>true,()=>false)]" --auto-exit-ms 15000)" '["bezel:","Hello Desktop",false]'
)
echo 'PASS standalone native bundle, embedded manifest, origin and policy'
echo '100% PASS'
