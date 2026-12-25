#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Install, update and uninstall in Wine; run.sh starts it in the container.
# /work/setups has setup programs of two versions, made by run.sh:
# app1/app2 with the name "Rev", odd1/odd2 with a name full of special characters.
set -u
W64=/usr/lib/wine/wine64
[ -x "$W64" ] || W64=wine
S=/work/setups
C=/root/.wine/drive_c
LOCAL="$C/users/root/AppData/Local"
APP="$LOCAL/Rev"
WAPP='C:\users\root\AppData\Local\Rev'
KEY='HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\com.example.rev'
FAILED=0

check() { # <what> <command...>
    local what="$1"; shift
    if "$@"; then echo "PASS setup: $what"; else echo "FAIL setup: $what"; FAILED=1; fi
}
code() { timeout 100 wine "$@" >/dev/null 2>&1; echo $?; }
tree() { (cd "$1" && find . | sort && find . -type f | sort | tr '\n' '\0' | xargs -0 md5sum); }
version() { "$W64" reg query "$KEY" /v DisplayVersion 2>/dev/null | grep -o '[0-9]\.0\.0'; }
quit() { for p in "$@"; do "$W64" taskkill /f /im "$p" >/dev/null 2>&1; done; sleep 1; }
gone() { for _ in $(seq 1 50); do [ -e "$1" ] || return 0; sleep 0.2; done; return 1; }

# refused <what> <program that holds a file...>: exit code 3, and nothing is different.
refused() {
    local what="$1" rc; shift
    tree "$APP" > /tmp/before
    "$@" >/dev/null 2>&1 &
    sleep 3
    rm -f "$C/ran.txt"
    rc=$(code $S/app2.exe /S /LAUNCH)
    tree "$APP" > /tmp/after
    sleep 1
    check "$what: refused with 3 (is $rc)" [ "$rc" = 3 ]
    check "$what: no file is different" cmp /tmp/before /tmp/after
    check "$what: the old version stays registered" [ "$(version)" = 1.0.0 ]
}
relaunched() { grep -q "$1" "$C/ran.txt" 2>/dev/null; }

check "installs" [ "$(code $S/app1.exe /S)" = 0 ]
echo mine > "$APP/notes.txt"
echo mine > "$APP/resources/sub/dir1/mine.txt"
echo mine > "$LOCAL/outside.txt"

refused "a helper program runs" "$W64" "$APP/helper.exe" wait
check "the app that quit for the update is started again" relaunched "App.exe v1"
quit helper.exe
refused "the app does not quit" "$W64" "$APP/App.exe" wait
quit App.exe
refused "a file only the old version has is in use" \
    "$W64" /work/test_win_native.exe --hold "$WAPP\\resources\\sub\\dir1\\only1.txt" 90
quit test_win_native.exe
refused "a file that can be written but not moved" \
    "$W64" /work/test_win_native.exe --hold "$WAPP\\resources\\data.txt" 90 shared
quit test_win_native.exe

# An update that was cut off, by a power failure or so: the old version is whole again, even if the next update is refused.
tree "$APP" > /tmp/whole
U="$APP/.update"
mkdir -p "$U/old/resources/sub/dir1" "$U/new/resources/sub/dir2" "$APP/resources/sub/dir2"
cp "$APP/Uninstall.list" "$U/list-old"
printf '%s\n' App.exe helper.exe 'resources\data.txt' 'resources\sub\dir2\empty\' 'resources\sub\dir2\only2.txt' Uninstall.exe Uninstall.list |
    iconv -t UTF-16LE > "$U/list-new"
# helper.exe is still where it was, and runs.
mv "$APP/App.exe" "$APP/Uninstall.exe" "$APP/Uninstall.list" "$U/old/"
mv "$APP/resources/data.txt" "$U/old/resources/"
mv "$APP/resources/sub/dir1/only1.txt" "$U/old/resources/sub/dir1/"
echo new > "$APP/App.exe"
echo new > "$APP/resources/data.txt"
chmod a-w "$APP/resources/data.txt"
echo new > "$APP/resources/sub/dir2/only2.txt"
for f in helper.exe Uninstall.exe Uninstall.list; do echo new > "$U/new/$f"; done
touch "$U/busy"
"$W64" "$APP/helper.exe" wait >/dev/null 2>&1 &
sleep 3
check "after one that was cut off: refused with 3" [ "$(code $S/app2.exe /S)" = 3 ]
tree "$APP" > /tmp/after
check "after one that was cut off: the old version is whole" cmp /tmp/whole /tmp/after
# Without its lists nobody knows what to put back: nothing is touched.
mkdir -p "$U/old"
mv "$APP/App.exe" "$U/old/"
touch "$U/busy"
tree "$APP" > /tmp/before
check "a cut-off update without its lists: refused with 3" [ "$(code $S/app2.exe /S)" = 3 ]
tree "$APP" > /tmp/after
check "a cut-off update without its lists: what was set aside stays" cmp /tmp/before /tmp/after
mv "$U/old/App.exe" "$APP/"
rm -r "$U"
quit helper.exe # it ends by itself after two minutes
"$W64" "$APP/helper.exe" wait >/dev/null 2>&1 &
sleep 3
# What an update that ended well could not delete is not the version before.
mkdir -p "$APP/.update/old"
echo ancient > "$APP/.update/old/App.exe"
check "with leftovers: refused with 3" [ "$(code $S/app2.exe /S)" = 3 ]
tree "$APP" > /tmp/after
check "with leftovers: no file is different" cmp /tmp/whole /tmp/after
mkdir -p "$APP/.update/old"
cp "$APP/helper.exe" "$APP/.update/old/App.exe"
"$W64" "$APP/.update/old/App.exe" wait >/dev/null 2>&1 &
sleep 3
check "while the version before the last still runs: refused with 3" [ "$(code $S/app2.exe /S)" = 3 ]
quit App.exe
rm -rf "$APP/.update"
tree "$APP" > /tmp/after
check "while the version before the last still runs: no file is different" cmp /tmp/whole /tmp/after
quit helper.exe # it ends by itself after two minutes
"$W64" "$APP/helper.exe" wait >/dev/null 2>&1 &
sleep 3
# Two setup programs at once.
code $S/app2.exe /S > /tmp/first &
FIRST=$!
sleep 4
check "a second setup program stops with 4" [ "$(code $S/app2.exe /S)" = 4 ]
wait $FIRST
check "and leaves the first alone" [ "$(cat /tmp/first)" = 3 ]
tree "$APP" > /tmp/after
check "and no file is different" cmp /tmp/whole /tmp/after
quit helper.exe

# A list that was tampered with does not reach other files.
[ -f "$APP/Uninstall.list" ] &&
    printf '..\\outside.txt\nresources\\..\\..\\outside.txt\n' | iconv -t UTF-16LE >> "$APP/Uninstall.list"
chmod a-w "$APP/resources/data.txt"
rm -f "$C/ran.txt"
"$W64" "$APP/App.exe" wait >/dev/null 2>&1 &
sleep 3
(sleep 3; quit App.exe) &
check "an update waits for the app to quit" [ "$(code $S/app2.exe /S /LAUNCH)" = 0 ]
sleep 1
check "the new version is started" relaunched "App.exe v2"
check "the new version is registered" [ "$(version)" = 2.0.0 ]
check "the new files are there" cmp -s "$APP/resources/sub/dir2/only2.txt" - <<< d2
check "a helper is new, too" cmp -s "$APP/helper.exe" "$APP/App.exe"
check "a file the new version has not is gone" [ ! -e "$APP/resources/sub/dir1/only1.txt" ]
check "an empty folder of the old version is gone" [ ! -e "$APP/resources/sub/dir1/empty" ]
check "files of the user stay" [ -f "$APP/notes.txt" -a -f "$APP/resources/sub/dir1/mine.txt" ]
check "files outside stay" [ -f "$LOCAL/outside.txt" ]
check "nothing is left of the update" [ ! -e "$APP/.update" ]

"$W64" "$APP/helper.exe" wait >/dev/null 2>&1 &
sleep 3
tree "$APP" > /tmp/before
rc=$(code "$APP/Uninstall.exe" /S "_?=$WAPP")
tree "$APP" > /tmp/after
check "the uninstaller refuses while a helper runs (is $rc)" [ "$rc" = 3 ]
check "and removes nothing" cmp /tmp/before /tmp/after
quit helper.exe
code "$APP/Uninstall.exe" /S >/dev/null
gone "$APP/Uninstall.exe"
check "the uninstaller leaves only files of the user" \
    [ "$(cd "$APP" && find . -type f | sort | tr '\n' ' ')" = "./notes.txt ./resources/sub/dir1/mine.txt " ]
check "and no empty folder of the app" [ ! -e "$APP/resources/sub/dir2" ]
check "and no entry" [ -z "$(version)" ]
rm -rf "$APP"

# From an installer without a list.
code $S/app1.exe /S >/dev/null
rm -f "$APP/Uninstall.list"
check "an update of a version without a list" [ "$(code $S/app2.exe /S)" = 0 ]
check "replaces its files" cmp -s "$APP/helper.exe" "$APP/App.exe"
check "and is registered" [ "$(version)" = 2.0.0 ]
code "$APP/Uninstall.exe" /S >/dev/null
gone "$APP/Uninstall.exe"
rm -rf "$APP"

# From an installer of another kind, whose app runs this one with /S and waits for it.
OTHER='HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\Rev'
code $S/app1.exe /S >/dev/null
rm -f "$APP/Uninstall.list" "$C/ran.txt"
cp "$APP/App.exe" "$C/App.exe"
"$W64" reg delete "$KEY" /f >/dev/null 2>&1
"$W64" reg add "$OTHER" /v InstallLocation /t REG_SZ /d "\"$WAPP\"" /f >/dev/null 2>&1
"$W64" "$C/App.exe" wait >/dev/null 2>&1 &
"$W64" "$APP/App.exe" wait >/dev/null 2>&1 &
sleep 3
check "the app of another installer is ended for the update" [ "$(code $S/app2.exe /S)" = 0 ]
sleep 1
check "and the new version started" relaunched "App.exe v2"
check "a program of the same name elsewhere runs on" [ "$("$W64" tasklist 2>/dev/null | grep -c '^App.exe')" = 1 ]
check "its entry is gone" [ -z "$("$W64" reg query "$OTHER" 2>/dev/null | grep InstallLocation)" ]
check "and there is a new one" [ "$(version)" = 2.0.0 ]
quit App.exe
rm -f "$C/App.exe"
code "$APP/Uninstall.exe" /S >/dev/null
gone "$APP/Uninstall.exe"
rm -rf "$APP"

# /small is a disk of 600 KB.
check "installs on a small disk" [ "$(code $S/app1.exe /S '/D=Z:\small\app')" = 0 ]
tree /small/app > /tmp/before
head -c 100000000 /dev/zero > /small/fill 2>/dev/null
rc=$(code $S/app2.exe /S '/D=Z:\small\app')
tree /small/app > /tmp/after
check "a full disk: refused (is $rc)" [ "$rc" != 0 ]
check "a full disk: no file is different" cmp /tmp/before /tmp/after
check "a full disk: the old version stays registered" [ "$(version)" = 1.0.0 ]
code /small/app/Uninstall.exe /S >/dev/null
gone /small/app/Uninstall.exe

ODD="Mike's Notes & \$TEMP Café"
check "a name with & ' \$ and é" [ "$(code $S/odd1.exe /S)" = 0 ]
check "names the folder" [ -f "$LOCAL/$ODD/App.exe" ]
check "and the shortcut" [ -f "$C/users/root/AppData/Roaming/Microsoft/Windows/Start Menu/Programs/$ODD/$ODD.lnk" ]
"$W64" reg query "$KEY" > /tmp/entry 2>/dev/null
check "the publisher is as written" grep -q 'Publisher .*Ann "A" \$HOME & Co' /tmp/entry
rm -f "$C/ran.txt"
check "and its update" [ "$(code $S/odd2.exe /S /LAUNCH)" = 0 ]
sleep 1
check "starts the new version" relaunched "App.exe v2"
code "$LOCAL/$ODD/Uninstall.exe" /S >/dev/null
check "and its uninstaller removes it" gone "$LOCAL/$ODD"
exit $FAILED
