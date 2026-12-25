# App bundles

`bezel build` makes one program. Add `[bundle]` to `bezel.toml` and it makes a
complete, signed `.app` on macOS, an `.AppImage` on Linux, or a setup program
for Windows that installs for one user. An app without `[bundle]` builds
as before.

```toml
[app]
name = "Terminal"
version = "1.2.3"
web = "dist"                           # the page's folder; default "web"

[bundle]
identifier = "com.example.terminal"    # the only required key
executable = "terminal"                # default: the app's name
icon = "icon.png"                      # .icns, or a square .png, 1024 px at best
category = "developer-tools"
copyright = "Copyright 2026 Example"
minimum_macos = "14.0"                 # default 14.0, at least 11.0
build = "45"                           # default: the version
info_plist = "Info.plist"              # more keys, such as usage texts
entitlements = "app.entitlements"
helpers = ["bin/helper"]               # programs, placed beside the app's own

[bundle.resources]                     # file or folder = place in Resources
"LICENSE" = "licenses/LICENSE"
"resources/node/" = "node/"

[bundle.entitlements]                  # program in the bundle = its own file
"Resources/node/node" = "resources/node/node.entitlements"
```

```sh
bezel build --release terminal                       # Terminal.app
bezel build --release -o out/Terminal.app terminal
bezel build --no-bundle -o terminal_bin terminal     # only the program
```

All paths are inside the app's folder, without `..` and without links on the
way. A resource folder may hold links that stay inside the bundle. A failed
build leaves the last good app alone, and a finished one replaces it whole.

## Signing

```sh
BEZEL_SIGN_IDENTITY="<name or SHA-1 of the certificate>" bezel build --release terminal
```

- Without the variable the app is signed ad hoc: it runs on this Mac only.
- Every program, library, framework and app inside is signed first, the app
  last. All get the hardened runtime, and a real identity adds a secure
  timestamp, as notarization requires.
- A program inside keeps the entitlements it came with, unless
  `[bundle.entitlements]` names a file. It does not get the app's.
- The identity never appears in Bezel's output.
- `codesign` checks the result before the app is moved into place.

Bezel does not notarize and does not make an installer. Use `notarytool` and
`stapler` on the finished app. If you add files to the app later, sign it again.

On Linux and Windows the identifier is in the program, `app.info` has it, and saved
data is in the folder of that name.

## Info.plist

Bezel writes the name, identifier, versions, executable, icon, category,
copyright and minimum system version. These come from `bezel.toml` only; a key
of theirs in the `info_plist` file is an error. All other keys in that file are
added.

`[security] media` needs `NSMicrophoneUsageDescription` or
`NSCameraUsageDescription` there, and `com.apple.security.device.audio-input` or
`com.apple.security.device.camera` in the entitlements. The build stops without
them, because macOS would refuse silently or end the app.

## At run time

- `bezel_resource_path("node/node")` in C, or
  `crate::desktop::resource("node/node")` in Clack, gives the path of a resource.
- An app started from the Finder has `/` as its working directory. In a bundle,
  `fs_roots` are therefore in `~/Library/Application Support/<identifier>`, and
  Bezel makes the folders.

## Large frontends

The page's files are part of the program, and macOS reads them from disk as they
are used. On an Apple silicon Mac, an app with 20 MB in 408 files used about
2 MB more memory than one with a single small page. It built in about 3.5
seconds. Every file is sent with its type and with the policy from
`[security] csp`.

## Linux AppImages

On Linux (x86_64 and aarch64), `[bundle]` builds a type-2 `.AppImage` without FUSE
using `mksquashfs` (`squashfs-tools`) and the pinned `AppImage/type2-runtime`
release `20251108` (MIT), verified by SHA-256:

```sh
bezel build --release myapp                       # MyApp.AppImage
bezel build --release -o out/MyApp.AppImage myapp
bezel build --no-bundle -o myapp_bin myapp        # only the ELF program
```

- `icon` must be a `.png` file on Linux. macOS-only fields (`minimum_macos`,
  `info_plist`, `entitlements`, `[bundle.entitlements]`) are ignored on Linux.
- The AppImage contains a small POSIX `AppRun`, `<identifier>.desktop`, icon,
  `usr/bin/<executable>`, any ELF `helpers`, and `usr/share/resources/` for
  `[bundle.resources]`.
- `libgtk-3` and `libwebkit2gtk-4.1` come from the system (tested on clean
  Ubuntu 22.04 and Ubuntu 24.04 containers).
  Where they are missing, `AppRun` says how to install them. If an updater kept the
  version before as `<AppImage>.previous` less than ten minutes ago, it is put back and started.
- At run time, `bezel_resource_path` resolves inside `$APPDIR/usr/share/resources`,
  and `fs_roots` live in `${XDG_DATA_HOME:-$HOME/.local/share}/<identifier>`.
- `--target x86_64-unknown-linux-gnu` makes one for x86-64 on arm64 Linux, with
  `g++-x86-64-linux-gnu` and the development files of GTK and WebKitGTK for amd64.
- For offline builds, set `BEZEL_APPIMAGE_RUNTIME` to a local copy of the pinned
  runtime (still verified by SHA-256).
## Windows installer (NSIS)

Build a Windows x86_64 installer natively on Windows or cross-compile from macOS
(with `x86_64-w64-mingw32-gcc`, `x86_64-w64-mingw32-windres`, `makensis`, and
Clack targeting `x86_64-pc-windows-gnu`):

```sh
bezel bundle --target x86_64-pc-windows-gnu --release -o out/MyApp-1.2.3-setup.exe myapp
bezel build  --target x86_64-pc-windows-gnu --release --no-bundle -o out/MyApp.exe myapp
```

- Embeds the program icon (`[bundle] windows_icon` or `icon`, `.ico` or `.png`
  automatically wrapped into a Vista+ `.ico`), `VS_VERSION_INFO`, and an
  application manifest (`PerMonitorV2` DPI awareness, UTF-8 active code page,
  `asInvoker` execution level, Common Controls v6).
- `[bundle] windows_helpers` copies sibling executables or DLLs next to the app
  executable; `[bundle.resources]` copies files and folders into `resources\`.
- The NSIS installer uses `RequestExecutionLevel user` (no UAC / no admin),
  installs to `%LOCALAPPDATA%\<AppName>`, creates a Start Menu shortcut, and
  writes `Uninstall.exe` plus the `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\<identifier>`
  entry (including `QuietUninstallString`).
- **Self-update:** an app that downloads and verifies a newer `setup.exe` can
  launch `setup.exe /S /LAUNCH` and call `bezel_quit(0)`. The installer waits
  up to 10 seconds until every installed file can be replaced, helpers too. Then it
  replaces them all, updates the registry version, and starts the app when
  `/LAUNCH` is passed. If a file stays in use or the disk is full, it changes
  nothing and ends with exit code 3; with `/LAUNCH` it starts the old version
  again, unless that still runs.
- An app that was installed by another kind of installer, such as Tauri's, may run
  the new setup with `/S` and wait for it. The installer finds that installer's
  entry under the app's name, ends the app itself, and starts the new version.
- Files that a new version no longer has are removed. The installer knows them from
  the old version's `Uninstall.list`. Other files in the app's folder stay, also
  when the app is uninstalled.
- The app name may have `&`, `'` or `$`, but nothing that a Windows file name
  cannot have (`" < > | ? * / \ :`, or a dot or space at the end).
- **WebView2 Runtime:** Bezel locates the installed Evergreen WebView2 Runtime
  (110 or later) directly through the Windows registry without shipping
  `WebView2Loader.dll`. If the runtime is missing, the app prints a named error
  with Microsoft's download address (`https://developer.microsoft.com/en-us/microsoft-edge/webview2/`)
  and shows an error dialog in windowed runs.
