---
name: bezel
description: Create, test, automate, and ship local desktop apps with Bezel, Clack, and the system WebView.
---

# Bezel desktop apps

Use a trusted Bezel checkout. Build for the host with Clack 0.10.12 or later and its native toolchain. macOS uses AppKit + WKWebView; Linux needs GTK3 and WebKit2GTK 4.1; Windows needs WebView2.

```sh
export PATH="$HOME/.local/bin:$PATH" BEZEL_HOME="$PWD"
mkdir -p build
clack build --release -o build/bezel .
B="$PWD/build/bezel"
"$B" doctor --json
"$B" new my-app
"$B" inspect my-app --json
"$B" run my-app --devtools
```

Edit `web/index.html`, `web/app.js` and `web/style.css`. Use relative URLs: the entry point is `bezel://app/index.html`. No server, CDN, bridge script or package manager is needed. Every file in `web/` ships, including hidden files; keep private data elsewhere. Inspect the manifest's paths, hashes and grants before building.

## Policy and IPC

Use double-quoted strings and explicit grants in `bezel.toml`. Unknown fields or capabilities fail closed. Start with the scaffold's `[app]` and `[window]`. For example, to add **read-only** notes, replace its security section:

```toml
[security]
capabilities = ["ping", "app:info", "fs:list", "fs:read"]
fs_roots = ["./notes/"]
```

Create `notes/` outside `web/`. Call `await window.bezel.invoke('fs.read', {path:'notes/Welcome.md'})`; catch rejected promises. Paths include the declared root, use `/`, and cannot traverse links or `..`. `fs.list` returns filenames. `fs.write` needs a separate `fs:write` grant and `{path, content}`. Data roots are relative to the project for `run`/`ipc-call`, the working directory for a standalone app, or Application Support for a bundle. Create them before use. They are **not** embedded.

Other commands: `ping` returns `{pong:true, echo:payload}`; `app.info` returns app metadata; `crypto.sha256` accepts `{text}`; `json.canonical` returns a canonical JSON value. Grant the command name with `:` replacing `.`. Native `window.bezel.window`, `.clipboard` and `.dialog` helpers require `window`, `clipboard:read`, `clipboard:write` or `dialog`. Never display untrusted text with `innerHTML`.

## Automate and ship

```sh
"$B" ipc-call my-app ping '{"n":21}'
"$B" run my-app --headless --eval "await window.bezel.invoke('ping',{n:21})" \
  --screenshot /tmp/my-app.png --auto-exit-ms 15000
./tests/run_tests.sh
"$B" build --release -o "$PWD/build/my-app" my-app
build/my-app --manifest
build/my-app --headless --eval 'document.title' --auto-exit-ms 15000
```

`ipc-call` tests app commands without a GUI. Use a real WebView for DOM or platform helpers. `--eval` accepts an async expression or a function body with `return`; stdout is one JSON line. Check exit status and screenshot, then run the executable outside the checkout. `build` uses Clack and the Bezel source SDK (`BEZEL_HOME` if the CLI was relocated); the shipped file needs only the system WebView, not Clack, project files, or an HTTP port. On macOS, `[bundle]` in `bezel.toml` makes a signed `.app` (`docs/bundle.md`); native C or Clack code and the start hook are in `docs/desktop.md`.
