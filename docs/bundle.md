# App bundles

`bezel build` makes one program. Add `[bundle]` to `bezel.toml` and it makes a
complete, signed `.app` on macOS or a type-2 `.AppImage` on Linux. An app without `[bundle]` builds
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
- At run time, `bezel_resource_path` resolves inside `$APPDIR/usr/share/resources`,
  and `fs_roots` live in `${XDG_DATA_HOME:-$HOME/.local/share}/<identifier>`.
- For offline builds, set `BEZEL_APPIMAGE_RUNTIME` to a local copy of the pinned
  runtime (still verified by SHA-256).
