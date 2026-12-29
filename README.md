# Bezel

Build native desktop apps at web speed — in kilobytes, not megabytes.

**1.5-second first builds** vs. 65 seconds in Tauri 2 (**43× faster**). **371 KB binaries** vs. 4.0 MB in Tauri (**11× smaller**) and 100+ MB in Electron. **Zero megabytes** of build debris left behind.

[Website](https://paretocybernetics.com/projects/bezel/) · [Benchmarks](docs/guide.md#measured-benchmarks-bezel-vs-tauri-2-apple-silicon-arm64) · [Guide](docs/guide.md) · [App Bundles](docs/bundle.md) · [Releases](https://github.com/michael-berardi/bezel/releases) · [Changelog](CHANGELOG.md)

Bezel combines standard HTML/CSS/JS with native [Clack](https://github.com/michael-berardi/clack) backend code and the OS webview already on your users' machines — macOS WebKit, Linux WebKitGTK, and Windows WebView2. No bundled Chromium, no Rust compile wall, and no local HTTP server. [Clackium](https://github.com/michael-berardi/clackium), [Skribi](https://github.com/michael-berardi/skribi), and [Good Night](https://github.com/michael-berardi/goodnight) ship on Bezel.

## Benchmarks: Bezel vs. Tauri 2

Identical starter page built from each framework's official template on Apple silicon (December 25, 2026):

| Metric | Bezel 0.7.0 | Tauri 2.13.1 | Advantage |
|---|---:|---:|---:|
| First build | **1.5 s** | 65 s | **43× faster** |
| Incremental rebuild | **1.6 s** | 45.3 s | **28× faster** |
| Window on screen | **113 ms** | 202 ms | **1.8× faster** |
| Binary size | **371 KB** | 4.0 MB | **11× smaller** |
| Build debris left in project | **0 MB** | 990 MB | **Zero bloat** |

First painted text is within measurement noise (290 ms vs. 279 ms), and steady-state memory settles around ~80 MB for both after 10 seconds (87.2 MB vs. 81.0 MB at 3 s). [Full methodology and every sample](docs/guide.md#measured-benchmarks-bezel-vs-tauri-2-apple-silicon-arm64)

## Why Bezel

- **Deny-by-default permissions:** Filesystem, clipboard, and system dialog APIs stay disabled until you explicitly allow them in `bezel.toml`. [Permissions reference](docs/guide.md#example-bezeltoml)
- **Single-binary asset embedding:** Your UI is compiled straight into the executable. Zero open localhost ports, zero asset directory sprawl.
- **Native packaging on three platforms:** Generate signed macOS `.app` bundles, Linux AppImages, and Windows 10/11 installers with icons and metadata from a few manifest lines. [Packaging guide](docs/bundle.md)
- **Built-in headless automation:** Open your app offscreen, execute JavaScript, and capture PNG screenshots from CI or coding agents without touching the user's desktop.
- **Effect-denied Mirror testing:** Run `bezel mirror` to spin up a hidden twin that blocks file and clipboard mutations while verifying UI changes and screenshots. [Mirror guide](docs/guide.md#mirror-a-disposable-effect-denied-twin)
- **Two-line update notifications:** Add an anonymous daily release check and in-app update link straight from `bezel.toml`. [Update contract](docs/updates.md#a-notice-in-your-app)

## Install

To build Bezel from source on macOS, install Apple Command Line Tools and put [Clack 0.10.11+](https://github.com/michael-berardi/clack) on `PATH`.

On Apple Silicon, you can instead unpack the [prebuilt release](https://github.com/michael-berardi/bezel/releases/latest). If Clack is missing, `bezel build` and `bezel run` install it automatically. Set `BEZEL_NO_AUTO_CLACK=1` to opt out.

```sh
git clone https://github.com/michael-berardi/bezel.git
cd bezel
make install PREFIX="$HOME/.local"
```

Linux (GTK 3 + WebKitGTK AppImage) and Windows 10/11 (WebView2 installer) targets are supported. [Cross-platform install details](docs/guide.md#quick-start)

## First app

```sh
bezel new myapp
bezel run myapp
bezel build --release -o myapp_bin myapp
```

`bezel new` scaffolds your UI and manifest, `bezel run` opens the native window in under two seconds, and `bezel build --release` compiles a standalone native executable.

Test your app offscreen with Mirror:

```sh
bezel mirror myapp --screenshot /tmp/myapp.png
```

## Compatibility and limitations

- `bezel mirror` blocks Bezel bridge effects (files, clipboard) for safe UI testing, but it is not an OS security sandbox — custom native code you write still runs with your user permissions. Review [Security](SECURITY.md) before running untrusted code.

## Privacy

- Bezel collects zero telemetry and adds no network requests to apps you build unless you opt into the daily [update notice](docs/updates.md#a-notice-in-your-app).
- The `bezel` CLI checks GitHub for a newer release at most once a day; disable it with `bezel update --notify off`.
- Full details are in [PRIVACY.md](PRIVACY.md).

## License

[Apache 2.0](LICENSE). See [NOTICE](NOTICE) and [Contributing](CONTRIBUTING.md). Built at [Pareto Cybernetics](https://paretocybernetics.com/projects/bezel/).
