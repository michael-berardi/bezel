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

subst() {
    python3 - "$@" << 'PY'
import sys
src, dst = sys.argv[1], sys.argv[2]
text = open(src, "r", encoding="utf-8").read()
for kv in sys.argv[3:]:
    k, v = kv.split("=", 1)
    text = text.replace(k, v)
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
    "$WR" -I "$DIR" -O coff -i "$DIR/app.rc" -o "$DIR/app.res.o"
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
            *.ico) cp "$ICON" "$WORK/installer.ico"
                   ICON_LINE="$(printf 'Icon "%s"\nUninstallIcon "%s"\n' "$WORK/installer.ico" "$WORK/installer.ico")" ;;
            *.png) png_to_ico "$ICON" "$WORK/installer.ico"
                   ICON_LINE="$(printf 'Icon "%s"\nUninstallIcon "%s"\n' "$WORK/installer.ico" "$WORK/installer.ico")" ;;
        esac
    fi

    # What the uninstaller deletes, file by file, and then the folders that are empty.
    REMOVE="$(python3 - "$STAGE" << 'PY'
import os, sys
files, folders = [], []
for at, inner, names in os.walk(sys.argv[1], followlinks=True):
    rel = os.path.relpath(at, sys.argv[1])
    files += [os.path.normpath(os.path.join(rel, n)) for n in names]
    if rel != ".": folders.append(rel)
quoted = lambda p: '"$INSTDIR\\' + p.replace("$", "$$").replace("/", "\\") + '"'
print("\n".join(["  Delete " + quoted(p) for p in sorted(files)] + ["  RMDir " + quoted(p) for p in sorted(folders, reverse=True)]))
PY
)"

    SETUP="$WORK/setup.exe"
    subst "$SDK/platform/windows/installer.nsi.in" "$WORK/installer.nsi" \
        "@NAME@=$NAME" "@OUT@=$SETUP" "@ID@=$ID" "@EXE@=$EXE" \
        "@STAGE@=$STAGE" "@VERSION@=$VER" "@PUBLISHER@=$PUB" \
        "@ICON_LINE@=$ICON_LINE" "@REMOVE@=$REMOVE"

    "${MAKENSIS:-makensis}" -V2 "$WORK/installer.nsi"
    mv -f "$SETUP" "$OUT"
    ;;
*)
    echo "bundle.sh: unknown command: $CMD" >&2
    exit 2
    ;;
esac
