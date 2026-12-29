# Bezel guide

The details behind the [README](../README.md). New versions are covered in [Updates](updates.md).

## Quick Start

Building Bezel from source requires [Clack 0.10.11+](https://github.com/michael-berardi/clack) (`clack` on `PATH`) and a native platform SDK (Xcode Command Line Tools on macOS, GTK3 + WebKit2GTK dev headers on Linux, MinGW-w64 for Windows, also on a Mac or Linux).

```bash
git clone https://github.com/michael-berardi/bezel.git
cd bezel
make install PREFIX="$HOME/.local"
./tests/run_tests.sh
```

On Apple Silicon you can skip the clone: unpack `bezel-0.7.10-macos-arm64.tar.gz` from the [latest release](https://github.com/michael-berardi/bezel/releases/latest) and run `./bezel` from that folder.

`bezel build` and `bezel run` use `CLACK` if set, then look for `clack` on `PATH` and in `~/.local/bin`. If it's missing on Apple Silicon, Bezel downloads the latest macOS arm64 [Clack release](https://github.com/michael-berardi/clack/releases/latest), verifies its SHA-256 checksum and Apple Developer ID signature, and installs `~/.local/bin/clack` and `~/.local/share/clack/runtime/`. `bezel doctor` only reports what it finds. Set `BEZEL_NO_AUTO_CLACK=1` to require a preinstalled compiler.

For offline tests, set `BEZEL_CLACK_BASE_URL` to a trusted loopback HTTP directory containing `SHA256SUMS` and `clack-<version>-macos-arm64.tar.gz`. `BEZEL_CLACK_VERSION` selects a specific `x.y.z`. Only loopback HTTP fixtures skip code signature verification; the checksum is always required.

`make install` installs both `$PREFIX/bin/bezel` and `$PREFIX/share/bezel/` (the platform SDK), so `bezel build` works from any directory without setting `BEZEL_HOME`.

### Scaffold, inspect, automate, and build a standalone native desktop app

```bash
bezel new myapp
bezel inspect myapp --json
bezel run myapp                                   # Interactive native desktop window
bezel run myapp --headless \
  --eval "await window.bezel.invoke('ping', {n: 21})" \
  --screenshot /tmp/myapp.png                     # Deterministic agent verification
bezel build --release -o myapp_bin myapp          # Single ~360 KiB standalone native binary
```

### Mirror: a disposable, effect-denied twin

`bezel mirror <dir>` runs an app the way `--headless` does (no visible window, no focus change, a WebView data store that is never written to disk) and adds a gate that denies every command able to change something. Any app built with Bezel 0.4.0 or later has the same mode behind `--mirror`.

```bash
bezel mirror myapp \
  --hot-css new.css --hot-js patch.js \
  --width 375 --height 812 \
  --eval "getComputedStyle(document.querySelector('h1')).color" \
  --screenshot /tmp/myapp-phone.png --json

./myapp_bin --mirror --hot-css new.css --screenshot /tmp/after.png --json
```

```json
{"ok":true,"mirror":true,"app":"My Bezel App","url":"bezel://app/index.html","viewport":{"width":375,"height":812},"eval":"rgb(1, 2, 3)","screenshot":"/tmp/myapp-phone.png","denied_count":0,"effect_denied":true}
```

| Option | What it does |
|---|---|
| `--hot-css <file>` | After the page loads, puts the file in `<style id="__bezel_mirror_hot_css">`. |
| `--hot-js <file>` | Then runs the file as the body of an async function, so `await` works. To replace a global, assign it: `window.render = ...`. |
| `--eval <js>` | Then evaluates JS and prints the result as JSON (same rules as `--headless --eval`). |
| `--screenshot <png>` | Last, writes a PNG of the WebView. |
| `--width <px>` `--height <px>` | Viewport size. Also accepted by `bezel run` and by built apps without `--mirror`. |
| `--json` | Prints one report instead of the bare eval result. `url` and `viewport` are read from the page; `denied_count` counts the commands the mirror refused. |
| `--auto-exit-ms <ms>` | Deadline. A mirror always ends; the default is 30,000 ms. |
| `--allow-mirror-read <native:cmd>` | Lets one native plugin command through. Use it only for commands that read. The command must still be granted in `bezel.toml`. Repeatable. |

**What the mirror permits.** Only `ping`, `app:info`, `crypto:sha256`, `json:canonical`, `fs:list` and `fs:read`, and only if `bezel.toml` grants them, so the page renders with real data. Everything else is refused, granted or not: `fs:write`, `bezel.clipboard.*` (reads too), `bezel.dialog.*`, `bezel.window.*`, every `native:*` command and every unknown command. The page's Promise rejects with an `Error` whose `message` is JSON:

```json
{"ok":false,"denied_by":"mirror","command":"fs.write"}
```

Exit codes: `0` success; `1` a bad option, an unreadable hot file, or a failed page load, hot JS, eval or screenshot; `3` the deadline passed. A bad option or an unreadable hot file ends the run before the mirror starts, with a message on stderr. After that, `--json` always prints the report, with `"ok":false` on failure.

**Limits.** The mirror is a policy gate for trusted app code, not an OS sandbox. A native plugin's own startup and shutdown code still runs, and a command you pass to `--allow-mirror-read` keeps the app's full permissions. A fresh mirror starts with empty `localStorage`, cookies and IndexedDB; it does not copy them from a running app.

### Example `bezel.toml`

```toml
[app]
name = "Notes Studio"
version = "1.0.0"

[window]
width = 1140
height = 760
resizable = true
vibrancy = true
transparent = true

[security]
capabilities = ["ping", "app:info", "fs:list", "fs:read", "fs:write"]
fs_roots = ["./notes/"]
```

### Tell users about a new version

```toml
[updates]
repo = "owner/name"
```

[What the notice does and what it asks for](updates.md#a-notice-in-your-app).

### When the window appears (macOS)

Bezel opens the window before the page has loaded, already in the page's background colour, so there is no white flash. It reads that colour from the `html` and `body` rules in your embedded HTML and CSS, for light and dark mode.

If it cannot be sure of the colour, the window waits until the page has loaded, for one second at most. That happens with a gradient or image, `@layer`, `@import`, a class or attribute a script may set (`html.dark`), or a colour that is not hex, `rgb()`, `black` or `white`. To open early anyway, name the colour in the page's `<head>`:

```html
<meta name="bezel-background" content="#15191f" media="(prefers-color-scheme: dark)">
<meta name="bezel-background" content="#ffffff">
```

The first tag that fits is used, so put a tag without `media` last. Also use the tag if a script changes the background while the page loads: Bezel does not run scripts to find the colour.

A window with `vibrancy` (true or a macOS material) opens early with its blur. A window with only `transparent` waits for the page. Linux and Windows always wait.

### Browser SDK (`runtime/bezel.js` — injected automatically at document start)

```js
const res = await window.bezel.invoke("ping", { n: 21 });
const files = await window.bezel.invoke("fs.list", { path: "notes" });
await window.bezel.window.setTitle("Notes Studio — Saved");
window.bezel.on("file-changed", (payload) => console.log(payload));
```

## Windows, events, menus and the rest

See [Desktop features](desktop.md). For a signed `.app`, an AppImage or a Windows setup program, see [App bundles](bundle.md).

## Measured Benchmarks: Bezel vs. Tauri 2 (Apple Silicon ARM64)

Measured on `macOS 27.0.1 arm64` (18 cores) on 2026-12-25 with [`bench/run_bench.sh --tauri`](../bench/run_bench.sh). Every sample is in [`bench/results/apple-silicon-arm64.json`](../bench/results/apple-silicon-arm64.json). Timings are medians, with the range in brackets. Speedups are rounded down.

| Metric | **Bezel 0.7.0 (Clack 0.9.0)** | **Tauri 2.13.1 (stock starter)** | **Result** <!-- audit: older clack --> |
|---|---:|---:|---|
| First release build, empty cache | **1.51 s** *(1.51–1.93 s, n=3)* | 65.1 s *(64.72–66.05 s, n=3)* | **42× faster** |
| Release rebuild after a page edit | **1.62 s** *(1.48–1.70 s, n=5)* | 45.3 s *(44.47–46.15 s, n=5)* | **27× faster** |
| Standalone binary, as built | **362.7 KiB** | 3.8 MiB | **10× smaller** |
| Build files in the project after the first build | **0 B** *(plus 995.7 KiB in one cache shared by all projects)* | 944.4 MiB | **No `target/`** |
| Launch to window on screen | **113 ms** *(92–185 ms, n=30)* | 202 ms *(169–245 ms, n=30)* | **Bezel takes 0.56× the time** *(95% interval 0.52–0.64)* |
| Launch to first text on the page | 290 ms *(222–444 ms, n=30)* | 279 ms *(199–335 ms, n=30)* | No clear difference: 1.04× the time *(0.92–1.24)* |
| Memory 3 seconds after the window | 83.1 MiB *(n=30)* | 77.2 MiB *(n=30)* | Bezel uses 1.08× the memory *(1.07–1.09)* |
| Cold headless WebView + JS↔IPC round trip | 235 ms *(n=5)* | Not built in |  |

How it was measured:

- Each side is its own official starter: `bezel new`, and `create-tauri-app 4.7.5` with the vanilla template and the release settings that template ships. Two things were changed: both apps show the same page ([`bench/page`](../bench/page)), and the Bezel window was set to the Tauri starter's 800×600.
- "First build" starts with an empty Clack cache and no `target/`. `cargo fetch` ran beforehand (418 packages in the starter's lock file), so download time is not counted. Tauri was built with `tauri build --no-bundle`, because Bezel also produces a plain binary.
- Rebuilds are release builds. While developing, neither needs one for a page edit: `tauri dev` reloads the page, and `bezel run` shows the edit when you start it again.
- The disk row counts Tauri's `target/`, which includes the finished binary. Bezel's binary was written next to the project with `-o`. Downloaded crates and npm packages are not counted for either side.
- Launches ran in 30 pairs, one app right after the other, with the order swapped every time and two warm-up launches of each app left out. The intervals come from resampling the pairs 10,000 times.
- No window was visible. [`window_probe`](../bench/window_probe.c) loads [`window_shim.m`](../bench/window_shim.m) into both apps, which makes their windows transparent and stops them taking the focus. Neither program file is changed.
- "Window on screen" is when macOS lists the window. At that point both windows are still empty: Bezel's has the page's background colour, and the text follows. "First text" is the page's own first contentful paint.
- Bezel's early window needs a background colour it can read from the page. See [When the window appears](#when-the-window-appears-macos).
- Memory is the macOS footprint of the app plus its WebKit helper processes, three seconds after the window appears. A page in Bezel then still has a spare copy of its picture, which macOS takes back soon after: ten seconds after the window, in 4 more launches of each app, Bezel used 76.7 MiB and Tauri 75.6 MiB. A sample that misses a process is rejected.
- The Mac was in normal use (load average 5.1–10.7).

### Architectural Comparison: Bezel vs. Tauri 2, Electron & egui

| Dimension | **Bezel (Clack)** | **Tauri 2 (Rust)** | **Electron (Chromium+Node)** | **egui / eframe (Rust)** |
|---|---|---|---|---|
| WebView / Renderer | Native OS (`WKWebView` / `WebKit2GTK` / `WebView2`) | Native OS | Bundled Chromium + Node.js | Immediate-mode OpenGL |
| Backend toolchain | Clack (`1.5–1.9 s` release builds, shared CAS) | Rust/Cargo (418 packages in the starter's lock file, per-project `target/`) | Node.js / npm | Rust/Cargo (`target/`) |
| Asset transport | Zero-HTTP `bezel://app/` in-memory | Custom protocol | `file://` or local server | Native draw calls |
| Security model | Deny-by-default `bezel.toml` `[security]`, `realpath`+`O_NOFOLLOW`, no remote fetch/eval CSP | JSON capability ACLs | Node integration unless sandboxed | Unsandboxed native |
| Built-in agent automation | `--headless`, `--eval`, `--screenshot`, `ipc-call`, `inspect --json`, `mirror` | External WebDriver | External Playwright/CDP | Manual |

## Platform Status & Honest Scope (v0.7.10)

- **macOS ARM64 (`AppKit + WKWebView`):** Built, tested, and benchmarked end-to-end (unit tests, capability/traversal/symlink security tests, headless JS eval, `WKWebView` PNG screenshots, standalone single-binary embedding).
- **Linux (`GTK3 + WebKit2GTK 4.1`):** Built and tested on Ubuntu 22.04, on x86-64 and arm64, with real pages under Xvfb (`tests/linux/run.sh`). It has not been tried on every desktop; a tray icon needs one that shows them.
- **Windows (`Win32 + WebView2`):** Cross-built with MinGW-w64. `tests/windows/run.sh` prefers PicoSoft 0.1.2 or later for Win64 checks, including two-process handoff, dialogs and WebView2 registry discovery with a mock DLL. Both full routes run the 32-bit NSIS install, update and uninstall tests under Wine. On Apple silicon the script builds a Linack image on first use. `BEZEL_WIN_SCOPE=win64` explicitly selects a shorter PicoSoft run without installers. `BEZEL_WIN_RUNNER=wine` runs everything under Wine. For Docker, build `bezel-windows-wine` from `tests/windows` and set `BEZEL_CONTAINER_CMD=docker`. Also tested on Windows 11, with real pages, setup, update and uninstall (`tests/windows/bezel_selftest.c`). That was Windows 11 for Arm, which translates x86-64 programs. Windows 10 has not been tried.
- **Mirror:** Built and tested end-to-end on macOS ARM64 (`tests/run_tests.sh`). On Linux and Windows it uses the headless path and is tested there, too. On Windows a mirror keeps its WebView2 profile in a temporary folder of its own and deletes it at the end; it never touches the app's profile. Other headless runs share one `-headless` profile folder.
- **CSP note:** The default CSP blocks remote network loads and `eval`, while permitting `'unsafe-inline'` for single-file HTML apps; apps can tighten it via `bezel_set_csp`.
