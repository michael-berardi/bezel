#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# `bezel update` end to end, offline: a local fake release and a private home.
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ "$(uname -sm)" != 'Darwin arm64' ]]; then echo 'SKIP update install tests: no published download for this system'; exit 0; fi
export CLACK="${CLACK:-$(command -v clack)}"
export CLACK_CACHE_DIR="${CLACK_CACHE_DIR:-$HOME/.cache/clack/cas}"
version=$(awk -F'"' '/^version/ { print $2 }' clack.toml)
tmp=$(mktemp -d /tmp/bezel-update.XXXXXX)
tmp=$(cd "$tmp" && pwd -P)
trap 'chmod -R u+w "$tmp"; rm -rf "$tmp"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }
equal() { [[ $1 == "$2" ]] || fail "expected <$2>, got <$1>"; }
has() { grep -qF -- "$2" <<<"$1" || fail "expected <$2> in <$1>"; }
hasnt() { ! grep -qF -- "$2" <<<"$1" || fail "unexpected <$2> in <$1>"; }
code() { local want=$1 got=0; shift; "$@" >"$tmp/out" 2>&1 || got=$?; [[ $got == "$want" ]] || { cat "$tmp/out"; fail "exit $got, not $want: $*"; }; }
tree() { (cd "$1" && find . -type f -exec shasum -a 256 {} + | sort -k2; find . | sort; find . -type f -perm +111 | sort); }
same_tree() { diff <(tree "$1") <(tree "$2") || fail "$1 differs from $2"; }

# The real `make install` layout, and two releases: this version and 9.9.9,
# which also brings a platform file this version does not have.
make install PREFIX="$tmp/installed" CLACK="$CLACK" >/dev/null
equal "$("$tmp/installed/bin/bezel" --version)" "bezel $version"
mkdir -p "$tmp/src"
cp -R clack.toml src platform runtime docs PRIVACY.md LICENSE NOTICE README.md "$tmp/src/"
sums() { (cd "$tmp/release/v$1" && shasum -a 256 "bezel-$1-macos-arm64.tar.gz" >SHA256SUMS); }
release() {
    mkdir -p "$tmp/release/v$1"
    "$CLACK" build --release -o "$tmp/src/bezel" "$tmp/src"
    codesign --force --sign - --identifier bezel "$tmp/src/bezel" 2>/dev/null
    tar czf "$tmp/release/v$1/bezel-$1-macos-arm64.tar.gz" -C "$tmp/src" .
    sums "$1"
}
release "$version"
sed -i '' "s/{ \"$version\" }/{ \"9.9.9\" }/" "$tmp/src/src/main.cl"
sed -i '' "s/^version = .*/version = \"9.9.9\"/" "$tmp/src/clack.toml"
echo '/* new in 9.9.9 */' >"$tmp/src/platform/new_in_9.h"
release 9.9.9
answer() { printf '%s' "$1" >"$tmp/api.json"; }
new='{"tag_name":"v9.9.9","draft":false,"prerelease":false,"body":"## Notes\n\nFaster \u001b[31mred\u001b[0m builds"}'
answer "$new"

export HOME="$tmp/home" BEZEL_UPDATE_API="file://$tmp/api.json" BEZEL_RELEASE_BASE="file://$tmp/release" BEZEL_UPDATE_REQUIREMENT='identifier "bezel"'
unset XDG_CACHE_HOME XDG_CONFIG_HOME BEZEL_HOME CI BEZEL_NO_UPDATE_CHECK CLAUDECODE CODEX_SANDBOX GEMINI_CLI AI_AGENT
cache="$HOME/Library/Caches/bezel/update.json"
config="$HOME/.config/bezel/settings.json"
P="$tmp/prefix"
B="$P/bin/bezel"
fresh() { rm -rf "$P" "$HOME"; mkdir -p "$HOME"; cp -Rp "$tmp/installed" "$P"; }
# Run on a real terminal (a pty), typing the given answers.
tty() { python3 - "$@" <<'PY'
import os, pty, select, sys, time
typed, argv = sys.argv[1].encode().decode('unicode_escape').encode(), sys.argv[2:]
pid, fd = pty.fork()
if not pid: os.execv(argv[0], argv)
if typed: os.write(fd, typed)
out, end = b'', time.time() + 90
while time.time() < end:
    if select.select([fd], [], [], 1)[0]:
        try: data = os.read(fd, 65536)
        except OSError: break
        if not data: break
        out += data
sys.stdout.write(out.decode().replace('\r\n', '\n'))
sys.exit(os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]))
PY
}
wait_for() { for _ in $(seq 1 150); do if eval "$1" 2>/dev/null; then return 0; fi; sleep 0.2; done; fail "timed out: $1"; }
field() { python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))[sys.argv[2]])' "$cache" "$1"; }
put() { python3 - "$cache" "$@" <<'PY'
import json, os, sys
p = sys.argv[1]; d = json.load(open(p)); d.update(a.split('=', 1) for a in sys.argv[2:])
open(p + '.new', 'w').write(json.dumps(d)); os.replace(p + '.new', p)
PY
}
# Hold a folder's lock, as another running update would.
hold='import fcntl, os, subprocess, sys
fd = os.open(sys.argv[1], os.O_RDONLY); fcntl.flock(fd, fcntl.LOCK_EX)
sys.exit(subprocess.run(sys.argv[2:]).returncode)'
locked() { python3 -c "$hold" "$@"; }

# Checks and their exit codes.
fresh
code 10 "$B" update --check; has "$(cat "$tmp/out")" "Bezel 9.9.9 is available (you have $version)"
equal "$(stat -f %Lp "$cache")" 600
for tag in v0.0.1 "v$version" v9.9.9-beta.1 nightly; do
    put latest=9.9.9 # an old answer must not survive a new one
    answer "{\"tag_name\":\"$tag\",\"draft\":false,\"prerelease\":false,\"body\":\"\"}"
    code 0 "$B" update --check; has "$(cat "$tmp/out")" 'is the latest version'; code 0 "$B" update; same_tree "$tmp/installed" "$P"
done
for flag in draft prerelease; do put latest=9.9.9; answer "${new/\"$flag\":false/\"$flag\":true}"; code 0 "$B" update --check; done
answer 'not json'; code 1 "$B" update --check; has "$(cat "$tmp/out")" 'unreadable answer'
code 1 env BEZEL_UPDATE_API="file://$tmp/none" "$B" update --check
has "$(cat "$tmp/out")" 'release check failed: curl'; has "$(field error)" 'release check failed: curl'
code 1 env BEZEL_UPDATE_API=https://127.0.0.1:1/ "$B" update --check; has "$(cat "$tmp/out")" 'Protocol'
code 1 "$B" update --bogus; code 1 "$B" update --check extra
answer "$new"
echo 'PASS release check, exit codes, stable versions only, recorded cause'

# The notice: after the command, on stderr, on a terminal, once a day.
fresh
hasnt "$(tty '' "$B" doctor)" available
wait_for '[[ "$(field latest)" == 9.9.9 ]]'
out=$(tty '' "$B" doctor)
has "$(tail -2 <<<"$out")" "bezel 9.9.9 available (you have $version) · run: bezel update"
has "$(tail -1 <<<"$out")" 'turn on automatic updates: bezel update --auto on · skip: bezel update --skip'
hasnt "$(tty '' "$B" doctor)" available
again() { put shown_at=1 "checked=$(date +%s)"; }
again; tty '' /bin/sh -c '"$0" doctor 2>"$1"' "$B" "$tmp/err" >/dev/null; [[ ! -s "$tmp/err" ]] || fail 'notice without a terminal on stderr'
again; has "$(tty '' "$B" doctor)" 'bezel 9.9.9 available'
# No notice and no request.
quiet() { put shown_at=1 checked=1 latest=9.9.8; hasnt "$("${@:2}" 2>&1)" available; sleep 0.5; equal "$(field latest) $(field checked) ($1)" "9.9.8 1 ($1)"; }
for var in CI= CI=1 BEZEL_NO_UPDATE_CHECK=1 CLAUDECODE=1 CODEX_SANDBOX=1 GEMINI_CLI=1 AI_AGENT=1; do quiet "$var" tty '' /usr/bin/env "$var" "$B" doctor; done
quiet '--json' tty '' "$B" doctor --json
quiet 'no terminal' "$B" doctor
quiet mirror tty '' "$B" mirror examples/hello_desktop --eval 1
quiet '--mirror' tty '' "$B" run examples/hello_desktop --mirror --eval 1
quiet '--headless' tty '' "$B" run examples/hello_desktop --headless --eval 1
"$B" update --notify off >/dev/null; equal "$("$B" update --notify status)" off
quiet '--notify off' tty '' "$B" doctor; quiet 'helper with notices off' "$B" update --background
equal "$(stat -f %Lp "$config")" 600
chmod 555 "$(dirname "$config")"; code 1 "$B" update --notify on; has "$(cat "$tmp/out")" 'cannot change'; chmod 755 "$(dirname "$config")"
for damaged in '' '{"auto":"on","noti' '[]'; do printf '%s' "$damaged" >"$config"; quiet 'damaged settings' tty '' "$B" doctor; done
chmod 000 "$config"; quiet 'unreadable settings' tty '' "$B" doctor; chmod 600 "$config"
chmod 000 "$(dirname "$config")"; quiet 'unreadable settings folder' tty '' "$B" doctor; chmod 755 "$(dirname "$config")"
"$B" update --notify on >/dev/null; [[ ! -e "$config" ]] || fail 'default settings left a file'
# Skip hides the version the user saw, even if a newer one is out by now.
put shown=9.9.8 latest=9.9.9 "checked=$(date +%s)"; "$B" update --skip | grep -q 'Bezel 9.9.8 will not'; again
put latest=9.9.8
hasnt "$(tty '' "$B" doctor)" available; put latest=9.9.9; has "$(tty '' "$B" doctor)" 'bezel 9.9.9 available'
# A notice that cannot be recorded would come back after every command.
put shown_at=1; chmod 555 "$(dirname "$cache")"; hasnt "$(tty '' "$B" doctor)" available; chmod 755 "$(dirname "$cache")"
has "$(tty '' "$B" doctor)" 'bezel 9.9.9 available'
# Two commands in one day, a locked state and a dead server never cost time.
put "checked=$(date +%s)" latest=0.0.1; tty '' "$B" doctor >/dev/null; sleep 0.5; equal "$(field latest)" 0.0.1
mkfifo "$tmp/slow"; put checked=1
start=$(date +%s); tty '' "$(command -v python3)" -c "$hold" "$(dirname "$cache")" "$B" --version >/dev/null; equal "$(field checked)" 1; BEZEL_UPDATE_API="file://$tmp/slow" tty '' "$B" --version >/dev/null
(( $(date +%s) - start < 3 )) || fail 'the check delayed a command'
wait_for '[[ "$(field error)" == "release check failed: "*timeout* ]]' # and it gives up on its own
echo 'PASS notice text, placement, daily limits, skip, opt-outs, no delay'

# Install and go back, without and with a terminal.
fresh
code 0 "$B" update; has "$(cat "$tmp/out")" "Bezel $version → 9.9.9"; has "$(cat "$tmp/out")" 'Faster [31mred[0m builds'
! grep -q $'\x1b' "$tmp/out" || fail 'release notes reached the terminal with control codes'
equal "$(ls "$P/share")" $'bezel\nbezel.previous'; [[ -f "$P/share/bezel/platform/new_in_9.h" ]] || fail 'a new platform file is missing'
equal "$(ls "$P/share/bezel")" $'clack.toml\nplatform\nruntime\nsrc'
"$B" update --rollback | grep -q "Went back to Bezel $version"; same_tree "$tmp/installed" "$P"
again; hasnt "$(tty '' "$B" doctor)" available
code 1 "$B" update --rollback; has "$(cat "$tmp/out")" 'no earlier version'
code 0 "$B" update; code 1 "$B" inspect "$tmp/none"; [[ -d "$P/share/bezel.previous" ]] || fail 'a failed command removed the old version'
equal "$("$B" --version)" 'bezel 9.9.9'; equal "$(ls "$P/share")" bezel
"$B" new "$tmp/app" >/dev/null; "$B" build --release -o "$tmp/app-bin" "$tmp/app" >/dev/null; rm -rf "$tmp/app"
grep -qaF bezel-update-check "$B" || fail 'this test looks for the wrong text'
! grep -qaF bezel-update-check "$tmp/app-bin" || fail 'a built app contains the updater'
# The copy is gone, so going back downloads the old release.
code 0 "$B" update --rollback; equal "$("$B" --version)" "bezel $version"; equal "$(ls "$P/share")" bezel
[[ ! -e "$P/share/bezel/platform/new_in_9.h" ]] || fail 'rollback kept a file of the newer version'
fresh; code 0 "$B" update; touch -t 202001010000 "$P/share/bezel.previous/.bezel"; code 1 "$B" inspect "$tmp/none"; equal "$(ls "$P/share")" bezel
fresh; out=$(tty 'n\n' "$B" update); has "$out" 'Install 9.9.9 now? [Y/n]'; same_tree "$tmp/installed" "$P"
fresh; out=$(tty '\nn\n' "$B" update); has "$out" 'Install future updates automatically? [y/N]'; equal "$("$B" update --auto status)" off
equal "$(field asked)" yes
fresh; tty '\ny\n' "$B" update >/dev/null; equal "$("$B" update --auto status)" on
"$B" update --auto off >/dev/null; equal "$(find "$HOME" -type f)" ''; equal "$(ls "$P/share")" bezel
echo 'PASS install, prompts, rollback, cleanup'

# Only our own installation is ever changed.
D="$tmp/unpacked"; mkdir "$D"; tar xzf "$tmp/release/v$version/bezel-$version-macos-arm64.tar.gz" -C "$D"
mkdir "$D/.previous" "$D/.update"; for f in notes.txt src/mine.c docs/mine.md .previous/mine .update/mine; do echo mine >"$D/$f"; done
cp -Rp "$D" "$tmp/unpacked.before"
code 1 "$D/bezel" update; has "$(cat "$tmp/out")" 'unpack the new download into a new folder'; code 1 "$D/bezel" update --auto on; code 1 "$D/bezel" update --rollback
"$D/bezel" doctor >/dev/null; same_tree "$tmp/unpacked.before" "$D"
code 1 ./build/bezel update; has "$(cat "$tmp/out")" 'in your Bezel checkout run'; equal "$(./build/bezel --version)" "bezel $version"
fresh
for name in update previous; do
    mkdir "$P/share/bezel.$name"; echo mine >"$P/share/bezel.$name/mine"; touch -t 202001010000 "$P/share/bezel.$name"
    code 1 "$B" update; has "$(cat "$tmp/out")" "is not Bezel's"; code 1 "$B" update --rollback; "$B" doctor >/dev/null
    equal "$(cat "$P/share/bezel.$name/mine")" mine; rm -r "$P/share/bezel.$name"
    same_tree "$tmp/installed" "$P"
done
# Another installation does not share this one's history.
code 0 "$B" update; "$B" doctor >/dev/null; cp -Rp "$tmp/installed" "$tmp/other"
code 1 "$tmp/other/bin/bezel" update --rollback; has "$(cat "$tmp/out")" 'no earlier version'
"$tmp/other/bin/bezel" update --check >/dev/null || true; code 0 "$B" update --rollback; equal "$("$B" --version)" "bezel $version"
# A checkout that is its own prefix: only bin/bezel is an installed copy.
mkdir "$P/build"; cp build/bezel "$P/build/bezel"; code 1 "$P/build/bezel" update; has "$(cat "$tmp/out")" 'cannot update itself'
echo mine >"$P/share/bezel/.tried"; "$P/build/bezel" update --auto off >/dev/null; equal "$(cat "$P/share/bezel/.tried")" mine
echo 'PASS files and folders that are not ours stay untouched'

# Every failure leaves the installed files as they were, and says why.
broken() { code 1 "$B" update; has "$(cat "$tmp/out")" "$1"; has "$(cat "$tmp/out")" "Bezel $version is still installed"; chmod 755 "$P/bin" "$P/share"; same_tree "$tmp/installed" "$P"; }
sha="$tmp/release/v9.9.9/SHA256SUMS"
fresh; echo "$(shasum -a 256 </dev/null | cut -c1-64)  bezel-9.9.9-macos-arm64.tar.gz" >"$sha"; broken 'checksum mismatch'
: >"$sha"; broken 'no checksum'
rm "$sha"; broken 'download failed: curl'; sums 9.9.9
mv "$tmp/release/v9.9.9/bezel-9.9.9-macos-arm64.tar.gz" "$tmp/good.tar.gz"
bad() { rm -rf "$tmp/bad"; mkdir "$tmp/bad"; tar xzf "$tmp/good.tar.gz" -C "$tmp/bad"; (cd "$tmp/bad" && eval "$1"); tar czf "$tmp/release/v9.9.9/bezel-9.9.9-macos-arm64.tar.gz" -C "$tmp/bad" .; sums 9.9.9; }
bad 'ln -s /etc/hosts platform/link'; broken 'cannot unpack'
bad 'rm -r runtime'; broken 'no runtime in'
cp "$tmp/good.tar.gz" "$tmp/release/v9.9.9/bezel-9.9.9-macos-arm64.tar.gz"; sums 9.9.9
# Default macOS Developer ID + team check refuses an ad-hoc binary before running it.
saved_req=$BEZEL_UPDATE_REQUIREMENT; unset BEZEL_UPDATE_REQUIREMENT
broken 'code signature check failed'
export BEZEL_UPDATE_REQUIREMENT=$saved_req
# Unsigned script must be rejected before execution.
bad "printf '#!/bin/sh\ntouch "$tmp/ran"\necho bezel 9.9.9\n' >bezel; chmod +x bezel"; broken 'code signature check failed'
[[ ! -e "$tmp/ran" ]] || fail 'updater executed an unsigned binary'
# Wrong signing identifier and tampered signed binary must be rejected.
bad 'codesign --force --sign - --identifier wrong bezel 2>/dev/null'; broken 'code signature check failed'
bad 'printf x >>bezel'; broken 'code signature check failed'
# Signed binary that exits non-zero fails the run check after passing signature verification.
printf 'int main(void){return 1;}\n' >"$tmp/fail.c"
clang -o "$tmp/fail_bin" "$tmp/fail.c"
codesign --force --sign - --identifier bezel "$tmp/fail_bin" 2>/dev/null
bad "cp '$tmp/fail_bin' bezel"; broken 'does not run here'
mv "$tmp/good.tar.gz" "$tmp/release/v9.9.9/bezel-9.9.9-macos-arm64.tar.gz"; sums 9.9.9
printf '#!/bin/sh\n[ "$1" = --version ] && { echo "clack 0.0.1"; exit 0; }\nstat -f %%Lp "%s" >"%s"\nexit 1\n' "$P/share/bezel.update" "$tmp/mode" >"$tmp/old-clack"; chmod +x "$tmp/old-clack"
good=$CLACK; export CLACK="$tmp/old-clack"; broken 'cannot build an app with your Clack 0.0.1; update Clack first'; export CLACK=$good
equal "$(cat "$tmp/mode")" 700
chmod 555 "$P/share"; broken 'cannot write to'
chmod 555 "$P/bin"; broken 'cannot replace' # after the platform folder was traded, so this proves the undo
code 0 "$B" update; chmod 555 "$P/bin"; cp -Rp "$P" "$tmp/before"; code 1 "$B" update --rollback; same_tree "$tmp/before" "$P"; chmod 755 "$P/bin"; code 0 "$B" update --rollback; same_tree "$tmp/installed" "$P"
# Another update of this installation, even one with another cache folder.
for dir in "$(dirname "$cache")" "$P/share"; do code 1 locked "$dir" "$B" update; has "$(cat "$tmp/out")" 'another update is running'; done
echo 'PASS checksum, archive, download, lock, old Clack and read-only failures change nothing'

# Cut short at every point, with the exact files each one leaves behind.
trade() { mv "$1" "$tmp/x"; mv "$2" "$1"; mv "$tmp/x" "$2"; }
U="$P/share/bezel.update"; K="$P/share/bezel.previous"
staged() { # a complete new version, waiting for the first swap
    fresh; mkdir -p "$U/next/sdk"; touch "$U/.bezel" "$U/next/.bezel"
    cp "$tmp/src/bezel" "$U/next/bezel"; cp -R "$tmp/src/clack.toml" "$tmp/src/src" "$tmp/src/platform" "$tmp/src/runtime" "$U/next/sdk/"
}
fresh; mkdir -p "$U/new"; touch "$U/.bezel"; "$B" doctor >/dev/null; same_tree "$tmp/installed" "$P" # during the download
staged; "$B" doctor >/dev/null; same_tree "$tmp/installed" "$P"
staged; trade "$U/next/sdk" "$P/share/bezel"; "$B" doctor >/dev/null; same_tree "$tmp/installed" "$P" # between the swaps
staged; trade "$U/next/sdk" "$P/share/bezel"; "$B" new "$tmp/app" >/dev/null; "$B" build -o "$tmp/app-bin" "$tmp/app" >/dev/null; rm -r "$tmp/app"
! grep -qaF 9.9.9 "$tmp/app-bin" || fail 'built with the files of the other version'
staged; trade "$U/next/sdk" "$P/share/bezel"; code 1 env BEZEL_RELEASE_BASE="file://$tmp/none" "$B" update; same_tree "$tmp/installed" "$P"
staged; trade "$U/next/sdk" "$P/share/bezel"; trade "$U/next/bezel" "$B"; "$B" doctor >/dev/null; equal "$("$B" --version)" 'bezel 9.9.9'; equal "$(ls "$P/share")" bezel
grep -q 9.9.9 "$P/share/bezel/clack.toml" || fail 'the new program lost its platform files'
# The same for a rollback.
fresh; code 0 "$B" update; cp -Rp "$P" "$tmp/updated"; trade "$K/sdk" "$P/share/bezel"; code 0 "$B" update --rollback; same_tree "$tmp/installed" "$P"
rm -rf "$P"; cp -Rp "$tmp/updated" "$P"; trade "$K/sdk" "$P/share/bezel"; trade "$K/bezel" "$B"; cp -Rp "$P" "$tmp/back"; "$B" doctor >/dev/null; same_tree "$tmp/installed" "$P"
rm -rf "$P"; cp -Rp "$tmp/back" "$P"; code 0 "$B" update --rollback; same_tree "$tmp/installed" "$P"; equal "$(field skipped)" 9.9.9
# A bezel started before the update must not undo it when it ends.
fresh; "$B" run examples/hello_desktop --headless --eval 'await new Promise(done => setTimeout(done, 9000))' >/dev/null & running=$!
wait_for '[[ -x "$B" ]]'; sleep 1; code 0 "$B" update; kill -0 "$running" || fail 'the app closed before the update was done'
wait "$running"; [[ -d "$K" ]] || fail 'the old bezel removed the rollback copy'; equal "$("$B" --version)" 'bezel 9.9.9'; grep -q 9.9.9 "$P/share/bezel/clack.toml" || fail 'the update did not hold'
echo 'PASS an interrupted update or rollback repairs itself'

# Automatic updates: off by default, one try per version, failure recorded.
fresh; "$B" update --background; equal "$("$B" --version)" "bezel $version"
"$B" update --notify off >/dev/null; "$B" update --auto on >/dev/null; equal "$("$B" update --notify status)" on; put checked=1; tty '' "$B" doctor >/dev/null
wait_for '[[ "$("$B" --version)" == "bezel 9.9.9" ]]'
fresh; "$B" update --auto on >/dev/null; cp "$sha" "$tmp/sums"; : >"$sha"
code 1 "$B" update --background; has "$("$B" update --auto status)" 'Bezel 9.9.9 was not installed: the release has no checksum'
cp "$tmp/sums" "$sha"; code 0 "$B" update --background; equal "$("$B" --version)" "bezel $version"
out=$(tty '' "$B" doctor); has "$out" 'bezel 9.9.9 available'; hasnt "$out" 'turn on automatic'
"$B" update --notify off | grep -q 'Automatic updates: off'; equal "$("$B" update --auto status)" off; same_tree "$tmp/installed" "$P"
echo 'PASS automatic updates'
