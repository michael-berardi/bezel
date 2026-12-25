#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Windows resource (.rc/manifest/.ico -> windres) and NSIS setup.exe helper
# invoked by `bezel build` / `bezel bundle` when targeting Windows x86_64.
set -eu

CMD="$1"; shift
SDK="$1"; shift

png_to_ico() {
    python3 - "$1" "$2" << 'PY'
import struct, sys
data = open(sys.argv[1], "rb").read()
if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n" or data[12:16] != b"IHDR":
    sys.exit(1)
w, h = struct.unpack(">II", data[16:24])
hdr = struct.pack("<HHHBBBBHHII", 0, 1, 1, 0 if w >= 256 else w, 0 if h >= 256 else h,
                  0, 0, 1, 32, len(data), 22)
open(sys.argv[2], "wb").write(hdr + data)
PY
}

ver_quad() {
    python3 - "$1" << 'PY'
import sys
parts = []
for p in sys.argv[1].split("."):
    if len(parts) < 4:
        try: parts.append(str(max(0, int(p))))
        except ValueError: parts.append("0")
while len(parts) < 4: parts.append("0")
print(",".join(parts))
PY
}

# Fills in a template. A value is text, written as the kind of file wants it;
# @ICON_LINE@ is a line of the file itself.
subst() {
    python3 - "$@" << 'PY'
import re, sys
from xml.sax.saxutils import escape
src, dst = sys.argv[1:3]
def nsi(v): return v.replace("$", "$$").replace('"', '$\\"')
def rc(v): return v.replace("\\", "\\\\").replace('"', '""')
def xml(v): return escape(v, {'"': "&quot;"})
write = nsi if dst.endswith(".nsi") else rc if dst.endswith(".rc") else xml
values = {}
for kv in sys.argv[3:]:
    k, v = kv.split("=", 1)
    values[k] = v if k == "@ICON_LINE@" else write(re.sub(r"[\x00-\x1f]+", " ", v))
text = open(src, encoding="utf-8").read()
text = re.sub(r"@[A-Z_]+@", lambda m: values[m.group()], text)
open(dst, "w", encoding="utf-8").write(text)
PY
}

case "$CMD" in
res)
    # Args: <tmp> <name> <version> <id> <exe> <copyright> <publisher> <icon_src>
    TMP="$1"; NAME="$2"; VER="$3"; ID="$4"; EXE="$5"; COPY="$6"; PUB="$7"; ICON="$8"
    DIR="$TMP/build"
    mkdir -p "$DIR"
    QUAD="$(ver_quad "$VER")"
    DOT="$(echo "$QUAD" | tr ',' '.')"
    [ -n "$ID" ] || ID="$NAME"
    [ -n "$EXE" ] || EXE="$NAME"
    case "$EXE" in *.exe) ;; *) EXE="${EXE}.exe" ;; esac
    [ -n "$PUB" ] || PUB="$NAME"

    subst "$SDK/platform/windows/app.manifest.in" "$DIR/app.manifest" \
        "@VER_DOT@=$DOT" "@ID@=$ID" "@NAME@=$NAME"

    ICON_LINE=""
    if [ -n "$ICON" ]; then
        case "$ICON" in
            *.ico) cp "$ICON" "$DIR/app.ico"; ICON_LINE='1 ICON "app.ico"
' ;;
            *.png) png_to_ico "$ICON" "$DIR/app.ico"; ICON_LINE='1 ICON "app.ico"
' ;;
        esac
    fi

    subst "$SDK/platform/windows/app.rc.in" "$DIR/app.rc" \
        "@ICON_LINE@=$ICON_LINE" "@VER_COMMA@=$QUAD" "@NAME@=$NAME" \
        "@VERSION@=$VER" "@EXE@=$EXE" "@COPYRIGHT@=$COPY" "@PUBLISHER@=$PUB"

    WR="${WINDRES:-x86_64-w64-mingw32-windres}"
    "$WR" -c 65001 -I "$DIR" -O coff -i "$DIR/app.rc" -o "$DIR/app.res.o"
    ;;
nsis)
    # Args: <work> <out> <program> <name> <version> <id> <exe> <publisher> <icon_src> <helpers_nl> <res_pairs_nl>
    WORK="$1"; OUT="$2"; PROG="$3"; NAME="$4"; VER="$5"; ID="$6"; EXE="$7"; PUB="$8"; ICON="$9"; HELPERS="${10}"; RES="${11}"
    STAGE="$WORK/stage"
    mkdir -p "$STAGE"
    [ -n "$EXE" ] || EXE="$NAME"
    case "$EXE" in *.exe) ;; *) EXE="${EXE}.exe" ;; esac
    [ -n "$PUB" ] || PUB="$NAME"
    cp "$PROG" "$STAGE/$EXE"

    if [ -n "$HELPERS" ]; then
        printf '%s\n' "$HELPERS" | while IFS= read -r h; do
            [ -n "$h" ] || continue
            cp -R "$h" "$STAGE/$(basename "$h")"
        done
    fi
    if [ -n "$RES" ]; then
        printf '%s\n' "$RES" | while IFS='	' read -r src dst; do
            [ -n "$src" ] || continue
            mkdir -p "$(dirname "$STAGE/resources/$dst")"
            cp -R "$src" "$STAGE/resources/$dst"
        done
    fi

    ICON_LINE=""
    if [ -n "$ICON" ]; then
        case "$ICON" in
            *.ico) cp "$ICON" "$WORK/installer.ico" ;;
            *.png) png_to_ico "$ICON" "$WORK/installer.ico" ;;
        esac
        [ ! -f "$WORK/installer.ico" ] || ICON_LINE='Icon "installer.ico"
UninstallIcon "installer.ico"'
    fi

    # What is installed, for the uninstaller and, with its own two files, for the next update.
    python3 - "$WORK" << 'PY'
import os, re, sys
stage, paths, seen = os.path.join(sys.argv[1], "stage"), [], set()
def stop(path, why): sys.exit(f"{path}: {why}")
for at, inner, names in os.walk(stage, followlinks=True):
    rel = os.path.relpath(at, stage)
    for n in inner + names:
        path = os.path.normpath(os.path.join(rel, n))
        # Windows refuses these names, and its Delete takes * and ? for a pattern.
        if re.search(r'[\x00-\x1f<>:"|?*\\]|[. ]$|^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\.|$)', n, re.I): stop(path, "Windows cannot have a file of this name")
        # The setup program would lack it, and then refuse to install.
        if not os.path.exists(os.path.join(at, n)): stop(path, "a link to nothing")
        above = [at] + [os.path.join(stage, *path.split("/")[:i]) for i in range(path.count("/") + 1)]
        if os.path.realpath(os.path.join(at, n)) in map(os.path.realpath, above):
            stop(path, "a link to a folder that it is in")
        if path.lower() in seen: stop(path, "on Windows this is the same name as another one here")
        seen.add(path.lower())
        if n in names: paths.append(path)
    if not inner and not names: paths.append(rel + "/")
paths = [p.replace("/", "\\") for p in sorted(paths)]
for name, more in ("uninstall.list", []), ("files.list", ["Uninstall.exe", "Uninstall.list"]):
    with open(os.path.join(sys.argv[1], name), "wb") as f:
        f.write("".join(p + "\n" for p in paths + more).encode("utf-16-le"))
PY

    subst "$SDK/platform/windows/installer.nsi.in" "$WORK/installer.nsi" \
        "@NAME@=$NAME" "@NAME_UI@=$(printf '%s' "$NAME" | sed 's/&/\&\&/g')" "@ID@=$ID" \
        "@EXE@=$EXE" "@VERSION@=$VER" "@PUBLISHER@=$PUB" "@ICON_LINE@=$ICON_LINE"

    # Paths in it are relative to its own folder.
    # Without a UTF-8 locale it can crash.
    case "$(uname -s)" in Darwin) utf8=en_US.UTF-8 ;; *) utf8=C.UTF-8 ;; esac
    LC_ALL="$utf8" "${MAKENSIS:-makensis}" -V2 -INPUTCHARSET UTF8 "$WORK/installer.nsi"
    mv -f "$WORK/setup.exe" "$OUT"
    ;;
*)
    echo "bundle.sh: unknown command: $CMD" >&2
    exit 2
    ;;
esac
