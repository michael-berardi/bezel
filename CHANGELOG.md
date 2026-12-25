# Changelog

## Unreleased

### Linux (GTK3 + WebKit2GTK 4.1, Ubuntu 22.04 baseline)

- Full desktop platform layer in `platform/linux/bezel_linux.c`: multiple labelled windows with per-window capabilities, window options and control (`setSize`, `setMinSize`, `setPosition`, `center`, `show`/`hide`/`focus`, `minimize`/`maximize`/`fullscreen`, `setAlwaysOnTop`, `setTheme`, `setCloseGuard`, `close`/`destroy`, `startDragging`), window events, file drops with paths and coordinates, custom menus and accelerators, dialogs (`directory`, `multiple`, `defaultPath`), clipboard, opener, media permissions, single instance (Unix socket + `flock` + `SO_PEERCRED`), restart, resource paths, crash recovery and headless/mirror automation.
- Custom page origins (such as `tauri://localhost`) with persistent `localStorage` and `IndexedDB` under `$XDG_DATA_HOME/<identifier>`, Range requests (`206 Partial Content`), CSP on every asset, and one-shot self-fetch for large JSON replies and raw bytes (`ArrayBuffer`).
- System tray via `dlopen` of `libayatana-appindicator3.so.1` / `libappindicator3.so.1`, logging a named warning and continuing cleanly when neither library is installed.
- Linux AppImage bundling (`bezel build` with `[bundle]`): own small `AppRun`, `.desktop`, icon, ELF helpers, resources, built without FUSE via `mksquashfs` and the SHA-256-pinned type-2 runtime (`20251108`, MIT), dynamically linking system `libwebkit2gtk-4.1` (verified on clean Ubuntu 22.04 and 24.04 containers).
- Automated Linux Docker test suite under `tests/linux/` (`Dockerfile`, `desktop_linux.c`, `run.sh`).

## 0.6.1 - 2026-12-25

- **A Mac app that tidies up before it quits no longer stops a logout, restart or shutdown.** An app that refused `quit-requested` and called `bezel_quit` a moment later told macOS to call the logout off. macOS now waits for it, up to 20 seconds. The event says with `session` whether the whole session ends.

## 0.6.0 - 2026-12-25

A Mac app can now do what a desktop app is expected to do, and be shipped as a signed `.app`, without a Rust toolchain.

### Changes that can break your app

- The Content-Security-Policy now comes with every file, not only HTML. Before, a worker or an SVG opened as a page had
  no policy.
- Pages are now refused the camera and microphone unless the app allows them. Before, WebKit asked the user.

### Windows, menus and the desktop (macOS)

All of it is off until asked for. See [Desktop features](docs/desktop.md).

- Several labelled windows with their own permissions, window control and events, and events to one window or all.
- Custom menu items, shortcuts, a menu that changes while running, click events, standard macOS menu order with `Services`, `Enter Full Screen` and `Bring All to Front`, and menu options (`windowClose`, `order`).
- A tray item with a template icon, running without a Dock icon (`[app] dock_icon = false`) and a say in a Dock click.
- File drops with paths, folder and multiple selection, a starting folder for dialogs, and separate `dialog:open` and `window:close-guard` capabilities.
- A headless run, and an app without a Dock icon, is never listed by macOS as an app with one, not even while it starts.
- Window material, position of the window buttons, activation, single instance, restart, and recovery when a web
  process dies.
- A window can open in the exact middle of the screen (`center`), on a macOS window level of its own (`level`), and
  without the rounded corners and edge of a macOS window (`borderless`).
- A menu named `Help` now goes last.

### Pages and native code

- Calls can be answered later, from any thread (`bezel_ipc_defer`, `bezel_ipc_resolve`, `bezel_ipc_reject`), without
  blocking the window.
- On macOS, replies and events of 64 KB or more are fetched instead of written into a script: 20 MB of JSON takes 48 ms
  instead of 2.8 seconds. Raw bytes reach the page as an `ArrayBuffer`.
- Errors reach the page as objects, and the window label is there before the first script.
- Pages can open `http`, `https` and `mailto` links with the `opener` capability.
- Native code can be written in Clack (`clack_sources`), next to C, with a start hook that runs before the main window.

### Building and shipping

- **Mac app bundles.** With `[bundle]` in `bezel.toml`, `bezel build` makes a complete `.app`: Info.plist, icon,
  resources, helper programs, minimum system version, and signatures from the inside out with the hardened runtime.
  See [Mac app bundles](docs/bundle.md).
- **Saved page data moves with an app.** `[app] origin = "tauri://localhost"` gives the pages that address, so the same
  bundle identifier finds the `localStorage` and IndexedDB another shell wrote.
- Large frontends build faster: 20 MB of page files took 3.5 seconds instead of 9.9, and 0.4 GB of memory instead of 1.7.
  `[app] web = "dist"` names the folder, and more file types are known.
- Release apps on macOS are compiled for size and leave out a tray they never use. Your own native code is compiled as
  before.

### Fixed

- A quit no longer cancels a logout, restart or shutdown of the Mac.
- Apps with macOS `[window]` options in `bezel.toml` now warn and start on Linux and Windows instead of exiting.
- Built apps now accept application command-line arguments, `--`, and macOS LaunchServices flags instead of failing as unknown options.
- Single-instance apps now close their listener socket on shutdown and reject unacknowledged handovers so launches during a slow quit are not lost.
- Aligned or malformed quoted keys in `[bundle.resources]` and `[bundle.entitlements]` no longer panic `bezel build`.
- Concurrent `bezel_tray_update` and `bezel_menu_add` calls no longer race while initializing shortcut key names.
- `bezel_set_dock_icon` / `crate::desktop::dock_icon` now takes effect when called from the start hook.
- Bounded pending large replies and `bezel_emit_bytes` blobs on macOS and dropped unlistened byte events immediately without fetching.
- `--mirror` now works on a fresh macOS `.app` bundle with `fs_roots` before its Application Support directory exists.
- `data-bezel-drag-region` now works on a `frameless = true` main window.
- Main windows with both `vibrancy` and `titleBar: "overlay"` no longer add extra title-bar height.
- `bezel_screenshot_png` called off the main thread now stops waiting promptly once the run loop ends.
- `bezel_emit_event_to` and `bezel_emit_bytes` now reject invalid UTF-8 window labels instead of broadcasting to all windows.
- `bezel.dialog.openFile` and `saveFile` with `{defaultPath: null}` or `""` now work on Linux and Windows instead of failing as unsupported.
- `bezel_resource_path(".")` and `"dir/."` now return `NULL` instead of resolving to `index.html`.
- Aligned `bezel.window.center` with exact work-area centering and tightened `[window_capabilities]` and shortcut accelerator validation.
- `bezel update` now requires TLS 1.2+ and verifies the macOS Developer ID signature, identifier and release team of the downloaded `bezel` program before running it.

Linux and Windows build as before, and report the macOS-only features as not supported.

## 0.5.0 - 2026-12-24

- **Apps can tell their users about a new version.** `[updates] repo = "owner/name"` in `bezel.toml` adds an opt-out
  notice on macOS and Linux: at most one anonymous request a day in native code, one line in the window with Open
  release page, Later and Skip, and on macOS a menu item to switch it off. Nothing is downloaded or installed.
  See [docs/updates.md](docs/updates.md#a-notice-in-your-app).
- It adds 18 KB to an app that asks for it, and 96 bytes to one that does not.

## 0.4.9 - 2026-12-23

- Rebuilt on Clack 0.6.2, which apps you build now need too. Decimal numbers in them are rounded after each step again,
  as in Rust. With Clack 0.6.0 and 0.6.1, `0.1 * 10.0 - 1.0` was not zero.

## 0.4.8 - 2026-12-23

- Rebuilt on Clack 0.6.0, which apps you build now need too.
- Smaller and quicker to build: the starter app is 278 KB instead of 326 KB, and
  its first build takes 2.0 seconds instead of 3.4 on the same Mac.

## 0.4.7 - 2026-12-22

- **On macOS the window opens before the page has loaded**, in the page's own
  background colour. In the benchmark it is on screen after 90 ms. The stock
  Tauri 2 starter takes 173 ms. There is no clear change in when the page's
  text appears, and no clear difference from Tauri there.
- If Bezel cannot tell the background colour, the window waits for the page as
  it did before. `<meta name="bezel-background" content="#15191f">` names it.
  See [the guide](docs/guide.md#when-the-window-appears-macos).
- A page is now visible while it loads, so an app that draws itself with a
  script may show an empty window in its background colour first.
- Apps are about 18 KB larger and use about 2 MB more memory with a window open.
- The launch benchmark shows no window, runs 30 pairs, and also measures when the
  page's text appears. `--launches-only` replaces `--no-windows`.
- `make test` checks the order of a launch and the colour reader.

## 0.4.6 - 2026-12-22

- Rebuilt on Clack 0.5.3.
- `bezel_version()` in the C header gives the version of Bezel. It still said 0.2.0.
- The macOS download is signed and starts on macOS 14 or newer. 0.4.5 needed macOS 27.

## 0.4.5 - 2026-12-22

- Rebuilt on Clack 0.5.2, which apps you build now need too.

## 0.4.4 - 2026-12-21

- **Bezel tells you when a new version is out.** After a command in a terminal,
  at most once a day. `bezel update --skip` hides that version and
  `bezel update --notify off` stops the notices.
- **`bezel update` installs it** if you used `make install` on an Apple Silicon
  Mac, and `--rollback` goes back. Automatic updates are available and off by
  default. Other copies are told how to update. See
  [docs/updates.md](docs/updates.md).
- **Apps you build do not contain the updater.** It is only in the `bezel`
  command.

## 0.4.3 - 2026-12-21

- **Benchmarks re-run against stock Tauri 2.** The old comparison used a
  hand-made Tauri app with one sample per Tauri timing, and Bezel 0.1.0. The new one builds
  the official `create-tauri-app` starter with its own release settings, shows
  the same page in both apps, repeats every timing, and adds launch time and
  memory. Run it with `bench/run_bench.sh --tauri`.
- **The macOS download can build apps.** The archive now includes the platform
  sources next to the `bezel` binary. Before, `bezel build` from the download
  stopped with "missing Bezel source SDK".
- **`bezel build` works by name after `make install`.** Found through `PATH`,
  it used to stop with "missing Bezel source SDK" unless `BEZEL_HOME` was set.
- **`bezel doctor` reports the Clack version you have installed**, or
  "not found". It used to print a fixed number that had gone stale.
- Rebuilt on Clack 0.5.1.

## 0.4.2 - 2026-12-21

- Rebuilt on Clack 0.5.0.

## 0.4.1 - 2026-12-20

- Rebuilt on Clack 0.4.1.

## 0.4.0 - 2026-12-20

- Added `bezel mirror`, a hidden copy of an app where every side effect is
  denied.

## 0.3.0 - 2026-12-20

- Rebuilt on Clack 0.3.0.

## 0.2.0 - 2026-12-20

- Added the `[native]` C and Objective-C plugin hook, custom frameworks and
  libraries, and event streaming.

## 0.1.0 - 2026-12-20

- First public release.
