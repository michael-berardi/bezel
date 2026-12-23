#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Pack dist/bezel-<version>-<os>-<arch>.tar.gz, then prove the unpacked copy
# can create, build and run an app with no checkout and no BEZEL_HOME.
# On macOS a release is signed: set BEZEL_SIGN_IDENTITY, or BEZEL_UNSIGNED=1 for a trial build.
set -euo pipefail
cd "$(dirname "$0")/.."
export BEZEL_NO_UPDATE_CHECK=1
case "$(uname -s)" in Darwin) os=macos ;; Linux) os=linux ;; *) echo "unsupported: $(uname -s)" >&2; exit 1 ;; esac
case "$(uname -m)" in arm64 | aarch64) arch=arm64 ;; *) arch=$(uname -m) ;; esac
tmp=$(mktemp -d /tmp/bezel-package.XXXXXX)
trap 'rm -rf "$tmp"' EXIT
min_macos=14.0
if [[ $os == macos && -z ${BEZEL_SIGN_IDENTITY:-} && ${BEZEL_UNSIGNED:-} != 1 ]]; then
    echo "package: set BEZEL_SIGN_IDENTITY, or BEZEL_UNSIGNED=1 for a trial build" >&2; exit 1
fi
rm -rf dist
mkdir -p dist "$tmp/pack"
# Clack records its cache path in the binary, so build with one outside $HOME.
# Without a target the binary only starts on the macOS version it was built on (0.4.5 needed macOS 27).
MACOSX_DEPLOYMENT_TARGET=$min_macos CLACK_CACHE_DIR="$tmp/cache" "${CLACK:-clack}" build --release -o "$tmp/pack/bezel" .
if LC_ALL=C grep -aFq -- "$HOME" "$tmp/pack/bezel"; then echo "FAIL: binary contains $HOME" >&2; exit 1; fi
if [[ $os == macos ]]; then
    got=$(vtool -show-build "$tmp/pack/bezel" | awk '$1 == "minos" { print $2; exit }')
    [[ $got == "$min_macos" ]] || { echo "FAIL: the binary needs macOS $got, not $min_macos" >&2; exit 1; }
    if [[ -n ${BEZEL_SIGN_IDENTITY:-} ]]; then
        codesign --force --options runtime --timestamp --identifier bezel --sign "$BEZEL_SIGN_IDENTITY" "$tmp/pack/bezel"
        codesign --verify --strict "$tmp/pack/bezel"
    fi
fi
name="bezel-$("$tmp/pack/bezel" --version | awk '{print $2}')-$os-$arch"
files=$(git ls-files clack.toml src platform runtime docs PRIVACY.md LICENSE NOTICE README.md)
# Do not publish the builder's account name as the owner of every file.
if tar --version | grep -q bsdtar; then owner="--uid 0 --gid 0 --uname root --gname root"; else owner="--owner=root:0 --group=root:0"; fi
# shellcheck disable=SC2086
tar cf - $files | tar xf - -C "$tmp/pack"
# shellcheck disable=SC2086
COPYFILE_DISABLE=1 tar czf "dist/$name.tar.gz" $owner -C "$tmp/pack" bezel $files
# Two names for one file: earlier releases used the second.
(cd dist && shasum -a 256 "$name.tar.gz" | tee bezel-SHA256SUMS >SHA256SUMS)

python3 - "dist/$name.tar.gz" <<'PY'
import sys, tarfile
bad = [m.name for m in tarfile.open(sys.argv[1]) if m.uid or m.gid or {m.uname, m.gname} - {"root", ""}]
sys.exit(f"FAIL: archive records the builder as owner of {bad}" if bad else 0)
PY

mkdir "$tmp/unpacked"
tar xzf "dist/$name.tar.gz" -C "$tmp/unpacked"
(
    unset BEZEL_HOME
    cd "$tmp"
    PATH="$tmp/unpacked:$PATH"
    bezel new app
    bezel build --release -o app-bin app
    got=$(./app-bin --headless --eval "await window.bezel.invoke('ping', {n: 21})")
    [[ $got == '{"pong":true,"echo":{"n":21}}' ]] || { echo "FAIL: packaged build answered $got" >&2; exit 1; }
)
echo "PASS dist/$name.tar.gz creates, builds and runs an app on its own"
