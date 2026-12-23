# Bezel

**The native, capability-scoped desktop UI shell for Clack. Against the stock Tauri 2 starter on the same Mac: first build 32× faster, rebuild 23× faster, app 13× smaller, and no `target/` folder.**

Bezel pairs [**Clack**](https://github.com/michael-berardi/clack) (`v0.5.3`) with thin native OS WebView bridges (**AppKit + WKWebView** on macOS, **GTK3 + WebKit2GTK** on Linux, **Win32 + WebView2** on Windows) so desktop apps build in about 1.6–2 seconds as a single tiny native binary.

- **Fast release builds:** `3.39 s` for a first build with an empty cache, against `109.1 s` for Tauri 2 (32×). `2.10 s` to rebuild after editing the page, against `49.5 s` (23×).
- **Small apps:** a `300.5 KiB` standalone binary, against `3.8 MiB` for Tauri 2 (13×).
- **No build folder in your project:** Bezel writes `0 B` there and keeps one shared Clack cache for all projects (`451.5 KiB` after this build). Tauri 2 leaves `945.6 MiB` in `target/`.
- **Zero-HTTP `bezel://app/` in-memory asset serving:** Static assets are embedded directly into the single standalone binary with SHA-256 content hashes — no localhost TCP port exposed.
- **Fail-closed capability security:** Every capability (`ping`, `app:info`, `window`, `clipboard:read`, `clipboard:write`, `dialog`, `fs:list`, `fs:read`, `fs:write`, `crypto:sha256`, `json:canonical`) is denied by default unless explicitly listed under `[security]` in `bezel.toml`. Filesystem access enforces `realpath` + `O_NOFOLLOW` confinement, rejecting `..` traversal, symlinks, and hardlinks.
- **Agent-first desktop control surface:** Built-in `--headless`, `--eval <js>`, `--screenshot <png>`, `bezel ipc-call`, and `bezel inspect --json` let AI coding agents drive and visually verify desktop apps deterministically (`278 ms` cold WKWebView + round-trip JS↔Clack IPC).

- **Built-in `bezel mirror` (new in 0.4.0):** a hidden, non-persistent twin of any Bezel app where every side effect is denied. Hot-swap CSS and JS, evaluate JS, inspect the DOM and take screenshots at any viewport size without touching the real app's state. No extra binary and no socket; a normal launch does no mirror work. See [Mirror](#mirror-a-disposable-effect-denied-twin).

> **Current release:** Bezel 0.4.6 · **Product page:** [paretocybernetics.com/projects/bezel/](https://paretocybernetics.com/projects/bezel/) · **Language:** [Clack 0.5.3+](https://paretocybernetics.com/projects/clack/) · **License:** Apache-2.0

---

## Measured Benchmarks: Bezel vs. Tauri 2 (Apple Silicon ARM64)

Measured on `macOS 27.0.1 arm64` (18 cores) on 2026-12-22 with [`bench/run_bench.sh --tauri --no-windows`](bench/run_bench.sh). Every sample is in [`bench/results/apple-silicon-arm64.json`](bench/results/apple-silicon-arm64.json). The two rows marked ¹ need a visible window and were not measured again: they are from the run of 2026-12-21, on the earlier versions named in that file. Timings are medians, with the range in brackets. Speedups are rounded down.

| Metric | **Bezel 0.4.6 (Clack 0.5.3)** | **Tauri 2.13.1 (stock starter)** | **Result** |
|---|---:|---:|---|
| First release build, empty cache | **3.39 s** *(2.98–5.51 s, n=3)* | 109.1 s *(87.90–132.76 s, n=3)* | **32× faster** |
| Release rebuild after a page edit | **2.10 s** *(1.85–2.57 s, n=5)* | 49.5 s *(47.62–52.69 s, n=5)* | **23× faster** |
| Standalone binary, as built | **300.5 KiB** | 3.8 MiB | **13× smaller** |
| Build files in the project after the first build | **0 B** *(plus 451.5 KiB in one cache shared by all projects)* | 945.6 MiB | **No `target/`** |
| Launch to window on screen ¹ | 313 ms *(n=5)* | 197 ms *(n=5)* | **Tauri's window appears sooner**; Bezel waits for the page |
| Memory with the window open ¹ | 74.5 MiB *(n=5)* | 75.1 MiB *(n=5)* | About the same |
| Cold headless WebView + JS↔IPC round trip | 236 ms *(n=5)* | Not built in | |

How it was measured:

- Each side is its own official starter: `bezel new`, and `create-tauri-app 4.7.5` with the vanilla template and the release settings that template ships. Two things were changed: both apps show the same page ([`bench/page`](bench/page)), and the Bezel window was set to the Tauri starter's 800×600.
- "First build" starts with an empty Clack cache and no `target/`. `cargo fetch` ran beforehand (418 packages in the starter's lock file), so download time is not counted. Tauri was built with `tauri build --no-bundle`, because Bezel also produces a plain binary.
- Rebuilds are release builds. While developing, neither needs one for a page edit: `tauri dev` reloads the page, and `bezel run` shows the edit when you start it again.
- The disk row counts Tauri's `target/`, which includes the finished binary. Bezel's binary was written next to the project with `-o`. Downloaded crates and npm packages are not counted for either side.
- Launch time is not like for like: Bezel normally shows its window when the page has finished loading (after one second at the latest). The probe records when a window is first on screen, not when the page is ready.
- Memory is the macOS footprint of the app plus its WebKit helper processes, three seconds after the window appears. A sample that misses a process is rejected.
- The Mac was in normal use (load average 8.1–17.2). Runs alternated between the two to reduce the effect of changes in background load.

### Architectural Comparison: Bezel vs. Tauri 2, Electron & egui

| Dimension | **Bezel (Clack)** | **Tauri 2 (Rust)** | **Electron (Chromium+Node)** | **egui / eframe (Rust)** |
|---|---|---|---|---|
| WebView / Renderer | Native OS (`WKWebView` / `WebKit2GTK` / `WebView2`) | Native OS | Bundled Chromium + Node.js | Immediate-mode OpenGL |
| Backend toolchain | Clack (`2.1–3.4 s` release builds, shared CAS) | Rust/Cargo (418 packages in the starter's lock file, per-project `target/`) | Node.js / npm | Rust/Cargo (`target/`) |
| Asset transport | Zero-HTTP `bezel://app/` in-memory | Custom protocol | `file://` or local server | Native draw calls |
| Security model | Deny-by-default `bezel.toml` `[security]`, `realpath`+`O_NOFOLLOW`, no remote fetch/eval CSP | JSON capability ACLs | Node integration unless sandboxed | Unsandboxed native |
| Built-in agent automation | `--headless`, `--eval`, `--screenshot`, `ipc-call`, `inspect --json`, `mirror` | External WebDriver | External Playwright/CDP | Manual |

---

## Quick Start

Requires [Clack 0.5.3+](https://github.com/michael-berardi/clack) (`clack` on `PATH`) and native platform SDK (Xcode Command Line Tools on macOS, GTK3 + WebKit2GTK dev headers on Linux, MSVC + WebView2 SDK on Windows).

```bash
git clone https://github.com/michael-berardi/bezel.git
cd bezel
make install PREFIX="$HOME/.local"
./tests/run_tests.sh
```

On Apple Silicon you can skip the clone: unpack `bezel-0.4.6-macos-arm64.tar.gz` from the [latest release](https://github.com/michael-berardi/bezel/releases/latest) and run `./bezel` from that folder. Clack still has to be on `PATH`.

`make install` installs both `$PREFIX/bin/bezel` and `$PREFIX/share/bezel/` (the platform SDK), so `bezel build` works from any directory without setting `BEZEL_HOME`.

### Scaffold, inspect, automate, and build a standalone native desktop app

```bash
bezel new myapp
bezel inspect myapp --json
bezel run myapp                                   # Interactive native desktop window
bezel run myapp --headless \
  --eval "await window.bezel.invoke('ping', {n: 21})" \
  --screenshot /tmp/myapp.png                     # Deterministic agent verification
bezel build --release -o myapp_bin myapp          # Single ~300 KiB standalone native binary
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

### Browser SDK (`runtime/bezel.js` — injected automatically at document start)

```js
const res = await window.bezel.invoke("ping", { n: 21 });
const files = await window.bezel.invoke("fs.list", { path: "notes" });
await window.bezel.window.setTitle("Notes Studio — Saved");
window.bezel.on("file-changed", (payload) => console.log(payload));
```

---

## Platform Status & Honest Scope (v0.4.6)

- **macOS ARM64 (`AppKit + WKWebView`):** Built, tested, and benchmarked end-to-end (unit tests, capability/traversal/symlink security tests, headless JS eval, `WKWebView` PNG screenshots, standalone single-binary embedding).
- **Linux (`GTK3 + WebKit2GTK`) & Windows (`Win32 + WebView2`):** Full C11 platform backends are implemented in `platform/linux/bezel_linux.c` and `platform/windows/bezel_win.c`; native compilation and execution on Linux and Windows machines remain to be verified externally.
- **Mirror:** Built and tested end-to-end on macOS ARM64 (`tests/run_tests.sh`). On Linux and Windows it reuses the headless path and shared code in `platform/bezel_platform.h`; neither has been compiled or run yet. On Windows a mirror keeps its WebView2 profile in a separate `-headless` folder: it never touches the app's own profile, but it is reused by the next mirror run instead of being discarded.
- **CSP note:** The default CSP blocks remote network loads and `eval`, while permitting `'unsafe-inline'` for single-file HTML apps; apps can tighten it via `bezel_set_csp`.

## Updates

In a terminal, `bezel` checks for a new release at most once a day and tells you after your command. If you used `make install` on an Apple Silicon Mac, `bezel update` installs it, and `bezel update --auto on` does that for you from then on. Other copies are told how to update. See [`docs/updates.md`](docs/updates.md).

## Privacy

Bezel has no telemetry, analytics or crash reporting, and adds no network connection to the apps you build. On its own, the `bezel` command makes at most one anonymous request a day to GitHub to look for a new release; `bezel update --notify off` stops it. See [`PRIVACY.md`](PRIVACY.md).

## License

Apache License 2.0 (`LICENSE`). See [`NOTICE`](NOTICE).
