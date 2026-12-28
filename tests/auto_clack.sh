#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Serve a release-shaped copy of the test compiler, never a public download.
set -euo pipefail
cd "$(dirname "$0")/.."
B="$PWD/build/bezel"
app=examples/hello_desktop
tmp=$(mktemp -d "$PWD/build/auto-clack.XXXXXX")
server=''
trap 'if [[ -n $server ]]; then kill "$server" 2>/dev/null || true; wait "$server" 2>/dev/null || true; fi; rm -rf "$tmp"' EXIT
fail() { echo "FAIL auto Clack: $*" >&2; cat "$tmp/log" >&2; exit 1; }
missing() {
    if "$B" "$@" >"$tmp/log" 2>&1; then fail "unexpected success: $*"; fi
    grep -Fq 'https://github.com/michael-berardi/clack/releases/latest' "$tmp/log" || fail 'no install URL'
    [[ ! -e $HOME/.local/bin/clack && ! -e $HOME/.local/share/clack/runtime ]] || fail 'partial install'
}
clack=$(command -v "${CLACK:-clack}")
runtime=${CLACK_RUNTIME:-$HOME/.local/share/clack/runtime}
version=$("$clack" --version | awk '{print $2}')
http=$(command -v python3)
unset CLACK CLACK_RUNTIME BEZEL_NO_AUTO_CLACK BEZEL_CLACK_VERSION
export PATH=/usr/bin:/bin:/usr/sbin:/sbin HOME="$tmp/home" BEZEL_NO_UPDATE_CHECK=1
export BEZEL_CLACK_BASE_URL=http://127.0.0.1:1
mkdir "$HOME"
for cmd in build run; do
    BEZEL_NO_AUTO_CLACK=1 missing "$cmd" "$app"
    grep -Fq 'BEZEL_NO_AUTO_CLACK=1' "$tmp/log" || fail 'no opt-out diagnostic'
done
if [[ $(uname -sm) != 'Darwin arm64' ]]; then
    missing build "$app"
    grep -Fq unsupported "$tmp/log" || fail 'no unsupported platform diagnostic'
    echo 'PASS missing Clack: opt-out and unsupported platform'
    exit 0
fi
missing build "$app"
grep -Fq 'download failed' "$tmp/log" || fail 'no offline diagnostic'

pkg="clack-$version"
archive="$pkg-macos-arm64.tar.gz"
www="$tmp/release"
mkdir -p "$www" "$tmp/$pkg/bin" "$tmp/$pkg/share/clack"
cp "$clack" "$tmp/$pkg/bin/clack"
cp -R "$runtime" "$tmp/$pkg/share/clack/runtime"
COPYFILE_DISABLE=1 tar czf "$www/$archive" -C "$tmp" "$pkg"
(cd "$www" && shasum -a 256 "$archive" >SHA256SUMS)
"$http" -u -m http.server 0 --bind 127.0.0.1 --directory "$www" >"$tmp/http" 2>&1 &
server=$!
for _ in {1..100}; do
    port=$(awk '/Serving HTTP/ {print $6; exit}' "$tmp/http")
    [[ -n $port ]] && break
    sleep 0.05
done
[[ $port =~ ^[0-9]+$ ]] || fail 'fixture did not start'
export BEZEL_CLACK_BASE_URL="http://127.0.0.1:$port" BEZEL_CLACK_VERSION="$version"
"$B" doctor --json >"$tmp/log"
grep -Fq '"clack":"not found"' "$tmp/log" || fail 'doctor installed Clack'
! grep -q 'GET ' "$tmp/http" || fail 'doctor downloaded Clack'
cp "$www/$archive" "$tmp/good"
printf 'corrupt' >>"$www/$archive"
missing build "$app"
grep -Fq 'checksum mismatch' "$tmp/log" || fail 'no checksum diagnostic'
mv "$tmp/good" "$www/$archive"
"$B" build -o "$tmp/standalone" "$app"
cmp "$clack" "$HOME/.local/bin/clack"
diff -r "$runtime" "$HOME/.local/share/clack/runtime"
"$B" doctor --json | grep -Fq "\"clack\":\"$version\"" || fail 'doctor missed local Clack'
# On the run path, discover the latest version from SHA256SUMS alone.
export HOME="$tmp/another home"
mkdir "$HOME"
unset BEZEL_CLACK_VERSION
[[ $("$B" run "$app" --headless --eval '21 + 21' --auto-exit-ms 15000) == 42 ]] || fail 'run'
[[ -x $HOME/.local/bin/clack && -d $HOME/.local/share/clack/runtime ]] || fail 'run missed install'
BEZEL_NO_AUTO_CLACK=1 "$B" build -o "$tmp/reused" "$app"
echo 'PASS Clack opt-out, offline failure, checksum, auto-install on build and run, local discovery and doctor'
