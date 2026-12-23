# Changelog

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
