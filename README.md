# Bezel

**The native, capability-scoped desktop UI shell for Clack — 21×–30× faster to build, 25× smaller, and 866 MiB cleaner than Tauri 2, with zero bundled Chromium.**

Bezel pairs [**Clack**](https://github.com/michael-berardi/clack) (`v0.3.0`) with thin native OS WebView bridges (**AppKit + WKWebView** on macOS, **GTK3 + WebKit2GTK** on Linux, **Win32 + WebView2** on Windows) so desktop apps build in ~1 second as a single tiny native binary.

- **21.3×–30.0× faster release builds than Tauri 2:** `1.41 s` cold `--no-cache` shell build (*n=3*) / `1.00 s` standalone app build with cached Clack runtime (*n=5*) vs `30.02 s` Tauri 2 cold build (*n=1*); `0.97 s` web-edit rebuild vs `6.86 s` Tauri 2 edit rebuild (**7.1× faster**).
- **25.3× smaller stripped native binaries than Tauri 2:** `258.4 KiB` standalone Bezel app vs `6.39 MiB` stripped (`9.43 MiB` unstripped, **37.4× smaller**) Tauri 2 app.
- **No per-repo Rust `target/` bloat:** `4.0 KiB` app folder (+ shared Clack cache in `~/.cache/clack/cas/`) vs Tauri 2's **`866.8 MiB`** `target/` directory.
- **Zero-HTTP `bezel://app/` in-memory asset serving:** Static assets are embedded directly into the single standalone binary with SHA-256 content hashes — no localhost TCP port exposed.
- **Fail-closed capability security:** Every capability (`ping`, `app:info`, `window:title`, `clipboard:read`, `clipboard:write`, `dialog`, `fs:list`, `fs:read`, `fs:write`, `crypto:sha256`, `json:canonical`) is denied by default unless explicitly listed under `[security]` in `bezel.toml`. Filesystem access enforces `realpath` + `O_NOFOLLOW` confinement, rejecting `..` traversal, symlinks, and hardlinks.
- **Agent-first desktop control surface:** Built-in `--headless`, `--eval <js>`, `--screenshot <png>`, `bezel ipc-call`, and `bezel inspect --json` let AI coding agents drive and visually verify desktop apps deterministically (`230.0 ms` cold WKWebView + round-trip JS↔Clack IPC).

> **Product page:** [paretocybernetics.com/projects/bezel/](https://paretocybernetics.com/projects/bezel/) · **Language:** [Clack 0.3.0](https://paretocybernetics.com/projects/clack/) · **License:** Apache-2.0

---

## Measured Benchmarks: Bezel vs. Tauri 2 (Apple Silicon ARM64)

Measured locally on `macOS 27.0.1 arm64` (18 cores) using [`bench/run_bench.sh`](bench/run_bench.sh) (`bench/results/apple-silicon-arm64.json`). Tauri 2 was measured (*n=1*) on the same machine via `cargo build --release` on a minimal Tauri 2 desktop app (`--tauri-dir`). All sizes use binary KiB (`1,024 B`) and MiB (`1,048,576 B`).

| Metric | **Bezel 0.3.0 (Clack 0.3.0)** | **Tauri 2 (default `--release`)** | **Bezel Win** |
|---|---:|---:|---|
| Cold `--no-cache` shell release build | **1.41 s** *(1,409.2 ms, n=3)* | 30.02 s *(30,016.1 ms, n=1)* | **21.3× faster** |
| Standalone app release build (cached Clack runtime) | **1.00 s** *(1,000.6 ms, n=5)* | 30.02 s *(30,016.1 ms, n=1)* | **30.0× faster** |
| Edit release rebuild | **0.97 s** *(966.8 ms, n=5)* | 6.86 s *(6,864.4 ms, n=1)* | **7.1× faster** |
| Per-repo build directory (`target/`) | **0 B in app** *(4.0 KiB app folder + shared CAS)* | **866.8 MiB** | **866.8 MiB saved per repo** |
| Stripped standalone native binary | **258.4 KiB** | **6.39 MiB** *(9.43 MiB unstripped)* | **25.3× smaller** *(37.4× unstripped)* |
| Cold headless WKWebView + JS↔IPC | **230.0 ms** *(75.3 MiB incl. WebKit, n=5)* | — | Built-in agent automation |

### Architectural Comparison: Bezel vs. Tauri 2, Electron & egui

| Dimension | **Bezel (Clack)** | **Tauri 2 (Rust)** | **Electron (Chromium+Node)** | **egui / eframe (Rust)** |
|---|---|---|---|---|
| WebView / Renderer | Native OS (`WKWebView` / `WebKit2GTK` / `WebView2`) | Native OS | Bundled Chromium + Node.js | Immediate-mode OpenGL |
| Backend toolchain | Clack (`~1.0–1.4 s` release builds, shared CAS) | Rust/Cargo (multi-hundred-crate `target/`) | Node.js / npm | Rust/Cargo (`target/`) |
| Asset transport | Zero-HTTP `bezel://app/` in-memory | Custom protocol | `file://` or local server | Native draw calls |
| Security model | Deny-by-default `bezel.toml` `[security]`, `realpath`+`O_NOFOLLOW`, no remote fetch/eval CSP | JSON capability ACLs | Node integration unless sandboxed | Unsandboxed native |
| Built-in agent automation | `--headless`, `--eval`, `--screenshot`, `ipc-call`, `inspect --json` | External WebDriver | External Playwright/CDP | Manual |

---

## Quick Start

Requires [Clack 0.3.0+](https://github.com/michael-berardi/clack) (`clack` on `PATH`) and native platform SDK (Xcode Command Line Tools on macOS, GTK3 + WebKit2GTK dev headers on Linux, MSVC + WebView2 SDK on Windows).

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

## Platform Status & Honest Scope (v0.1.0)

- **macOS ARM64 (`AppKit + WKWebView`):** Built, tested, and benchmarked end-to-end (unit tests, capability/traversal/symlink security tests, headless JS eval, `WKWebView` PNG screenshots, standalone single-binary embedding).
- **Linux (`GTK3 + WebKit2GTK`) & Windows (`Win32 + WebView2`):** Full C11 platform backends are implemented in `platform/linux/bezel_linux.c` and `platform/windows/bezel_win.c`; native compilation and execution on Linux and Windows machines remain to be verified externally.
- **CSP note:** The default CSP blocks remote network loads and `eval`, while permitting `'unsafe-inline'` for single-file HTML apps; apps can tighten it via `bezel_set_csp`.

## License

Apache License 2.0 (`LICENSE`). See [`NOTICE`](NOTICE).
