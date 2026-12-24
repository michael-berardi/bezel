# Changelog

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
