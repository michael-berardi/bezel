# Bezel

**The native, capability-scoped desktop UI shell for Clack — 21×–30× faster to build, 25× smaller, and 866 MiB cleaner than Tauri 2, with zero bundled Chromium.**

Bezel pairs [**Clack**](https://github.com/michael-berardi/clack) (`v0.4.0`) with thin native OS WebView bridges (**AppKit + WKWebView** on macOS, **GTK3 + WebKit2GTK** on Linux, **Win32 + WebView2** on Windows) so desktop apps build in ~1 second as a single tiny native binary.

- **21.3×–30.0× faster release builds than Tauri 2:** `1.41 s` cold `--no-cache` shell build (*n=3*) / `1.00 s` standalone app build with cached Clack runtime (*n=5*) vs `30.02 s` Tauri 2 cold build (*n=1*); `0.97 s` web-edit rebuild vs `6.86 s` Tauri 2 edit rebuild (**7.1× faster**).
- **25.3× smaller stripped native binaries than Tauri 2:** `258.4 KiB` standalone Bezel app vs `6.39 MiB` stripped (`9.43 MiB` unstripped, **37.4× smaller**) Tauri 2 app.
- **No per-repo Rust `target/` bloat:** `4.0 KiB` app folder (+ shared Clack cache in `~/.cache/clack/cas/`) vs Tauri 2's **`866.8 MiB`** `target/` directory.
- **Zero-HTTP `bezel://app/` in-memory asset serving:** Static assets are embedded directly into the single standalone binary with SHA-256 content hashes — no localhost TCP port exposed.
- **Fail-closed capability security:** Every capability (`ping`, `app:info`, `window:title`, `clipboard:read`, `clipboard:write`, `dialog`, `fs:list`, `fs:read`, `fs:write`, `crypto:sha256`, `json:canonical`) is denied by default unless explicitly listed under `[security]` in `bezel.toml`. Filesystem access enforces `realpath` + `O_NOFOLLOW` confinement, rejecting `..` traversal, symlinks, and hardlinks.
- **Agent-first desktop control surface:** Built-in `--headless`, `--eval <js>`, `--screenshot <png>`, `bezel ipc-call`, and `bezel inspect --json` let AI coding agents drive and visually verify desktop apps deterministically (`230.0 ms` cold WKWebView + round-trip JS↔Clack IPC).

- **Built-in `bezel mirror` (new in 0.4.0):** a hidden, non-persistent twin of any Bezel app where every side effect is denied. Hot-swap CSS and JS, evaluate JS, inspect the DOM and take screenshots at any viewport size without touching the real app's state. No extra binary and no socket; a normal launch does no mirror work. See [Mirror](#mirror-a-disposable-effect-denied-twin).

> **Current release:** Bezel 0.4.0 · **Product page:** [paretocybernetics.com/projects/bezel/](https://paretocybernetics.com/projects/bezel/) · **Language:** [Clack 0.4.0](https://paretocybernetics.com/projects/clack/) · **License:** Apache-2.0

---

## Measured Benchmarks: Bezel vs. Tauri 2 (Apple Silicon ARM64)

Measured locally on `macOS 27.0.1 arm64` (18 cores) using [`bench/run_bench.sh`](bench/run_bench.sh) (`bench/results/apple-silicon-arm64.json`). Tauri 2 was measured (*n=1*) on the same machine via `cargo build --release` on a minimal Tauri 2 desktop app (`--tauri-dir`). All sizes use binary KiB (`1,024 B`) and MiB (`1,048,576 B`).

| Metric | **Bezel 0.3.0 (Clack 0.4.0)** | **Tauri 2 (default `--release`)** | **Bezel Win** |
|---|---:|---:|---|
| Cold `--no-cache` shell release build | **1.41 s** *(1,409.2 ms, n=3)* | 30.02 s *(30,016.1 ms, n=1)* | **21.3× faster** |
| Standalone app release build (cached Clack runtime) | **1.00 s** *(1,000.6 ms, n=5)* | 30.02 s *(30,016.1 ms, n=1)* | **30.0× faster** |
| Edit release rebuild | **0.97 s** *(966.8 ms, n=5)* | 6.86 s *(6,864.4 ms, n=1)* | **7.1× faster** |
| Per-repo build directory (`target/`) | **0 B in app** *(4.0 KiB app folder + shared CAS)* | **866.8 MiB** | **866.8 MiB saved per repo** |
| Stripped standalone native binary | **258.4 KiB** | **6.39 MiB** *(9.43 MiB unstripped)* | **25.3× smaller** *(37.4× unstripped)* |
| Cold headless WKWebView + JS↔IPC | **230.0 ms** *(75.3 MiB incl. WebKit, n=5)* | — | Built-in agent automation |

The table was measured on Bezel 0.3.0 and has not been re-run for 0.4.0. The mirror adds about 4 KiB of code and text to every binary. Measured on macOS arm64: the stripped `bezel` CLI went from `260,792 B` to `260,968 B`, and the stripped standalone `examples/hello_desktop` from `260,744 B` (254.6 KiB) to `277,432 B` (270.9 KiB), because those 4 KiB crossed one 16 KiB page boundary.

### Architectural Comparison: Bezel vs. Tauri 2, Electron & egui

| Dimension | **Bezel (Clack)** | **Tauri 2 (Rust)** | **Electron (Chromium+Node)** | **egui / eframe (Rust)** |
|---|---|---|---|---|
| WebView / Renderer | Native OS (`WKWebView` / `WebKit2GTK` / `WebView2`) | Native OS | Bundled Chromium + Node.js | Immediate-mode OpenGL |
| Backend toolchain | Clack (`~1.0–1.4 s` release builds, shared CAS) | Rust/Cargo (multi-hundred-crate `target/`) | Node.js / npm | Rust/Cargo (`target/`) |
| Asset transport | Zero-HTTP `bezel://app/` in-memory | Custom protocol | `file://` or local server | Native draw calls |
| Security model | Deny-by-default `bezel.toml` `[security]`, `realpath`+`O_NOFOLLOW`, no remote fetch/eval CSP | JSON capability ACLs | Node integration unless sandboxed | Unsandboxed native |
| Built-in agent automation | `--headless`, `--eval`, `--screenshot`, `ipc-call`, `inspect --json`, `mirror` | External WebDriver | External Playwright/CDP | Manual |

---

## Quick Start

Requires [Clack 0.4.0+](https://github.com/michael-berardi/clack) (`clack` on `PATH`) and native platform SDK (Xcode Command Line Tools on macOS, GTK3 + WebKit2GTK dev headers on Linux, MSVC + WebView2 SDK on Windows).

```bash
git clone https://github.com/michael-berardi/bezel.git
cd bezel
make install PREFIX="$HOME/.local"
./tests/run_tests.sh
```

`make install` installs both `$PREFIX/bin/bezel` and `$PREFIX/share/bezel/` (the platform SDK), so `bezel build` works from any directory without setting `BEZEL_HOME`.

### Scaffold, inspect, automate, and build a standalone native desktop app

```bash
bezel new myapp
bezel inspect myapp --json
bezel run myapp                                   # Interactive native desktop window
bezel run myapp --headless \
  --eval "await window.bezel.invoke('ping', {n: 21})" \
  --screenshot /tmp/myapp.png                     # Deterministic agent verification
bezel build --release -o myapp_bin myapp          # Single ~258 KiB standalone native binary
```

### Mirror: a disposable, effect-denied twin

`bezel mirror <dir>` runs an app the way `--headless` does (no visible window, no focus change, a WebView data store that is never written to disk) and adds a gate that denies every command able to change something. Any app built with Bezel 0.4.0 has the same mode behind `--mirror`.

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

## Platform Status & Honest Scope (v0.4.0)

- **macOS ARM64 (`AppKit + WKWebView`):** Built, tested, and benchmarked end-to-end (unit tests, capability/traversal/symlink security tests, headless JS eval, `WKWebView` PNG screenshots, standalone single-binary embedding).
- **Linux (`GTK3 + WebKit2GTK`) & Windows (`Win32 + WebView2`):** Full C11 platform backends are implemented in `platform/linux/bezel_linux.c` and `platform/windows/bezel_win.c`; native compilation and execution on Linux and Windows machines remain to be verified externally.
- **Mirror:** Built and tested end-to-end on macOS ARM64 (`tests/run_tests.sh`). On Linux and Windows it reuses the headless path and shared code in `platform/bezel_platform.h`; neither has been compiled or run yet. On Windows a mirror keeps its WebView2 profile in a separate `-headless` folder: it never touches the app's own profile, but it is reused by the next mirror run instead of being discarded.
- **CSP note:** The default CSP blocks remote network loads and `eval`, while permitting `'unsafe-inline'` for single-file HTML apps; apps can tighten it via `bezel_set_csp`.

## License

Apache License 2.0 (`LICENSE`). See [`NOTICE`](NOTICE).
