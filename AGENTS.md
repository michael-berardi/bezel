# AGENTS.md

Notes for coding agents working on Bezel, a Clack-powered native desktop UI
shell from [Pareto Cybernetics](https://paretocybernetics.com). This file
covers the native platform layer (`platform/`, `runtime/`).

## What the platform layer is

One C ABI (`platform/bezel_platform.h`) with three backends: macOS
(`platform/macos/bezel_macos.m`), Linux (`platform/linux/bezel_linux.c`) and
Windows (`platform/windows/bezel_win.c`). The host program registers assets
and an IPC handler, then calls `bezel_run`. The page talks to it through
`window.bezel` (`runtime/bezel.js`, embedded in the header as a string).

## Driving an app without a human

`bezel_run(cfg, entry_url, startup_eval_js, screenshot_path, auto_exit_ms)`
with `cfg->headless = 1` is the automation entry point.

- `startup_eval_js` runs after the page loads, as the body of an async
  function. A single expression is the result (`await bezel.invoke('x')`);
  several statements need `return`. The result is printed to stdout as one
  line of JSON.
- `screenshot_path` gets a PNG of the real web view, taken after the eval.
- The process returns as soon as both are done. `auto_exit_ms` is a deadline.

| Exit code | Meaning |
| --- | --- |
| 0 | Success. |
| 1 | The page failed to load, the eval threw, or the screenshot failed. |
| 2 | Bad arguments, wrong thread, or no display. |
| 3 | `auto_exit_ms` passed with the eval or screenshot still pending. |

stdout carries only the eval result. Everything else goes to stderr:

| Prefix | Source |
| --- | --- |
| `bezel:` | The platform layer (failed eval, blocked navigation, dropped IPC). |
| `[bezel:asset]` | A `bezel://` request that got 400, 404 or 405. |
| `[bezel:js:error]`, `[bezel:js:warn]` | `console.error` / `console.warn` in the page. |
| `[bezel:js:uncaught]`, `[bezel:js:unhandledrejection]` | Uncaught page errors. |
| `[bezel:js:alert]`, `[bezel:js:confirm]`, `[bezel:js:prompt]`, `[bezel:js:dialog]` | A script dialog that was auto-dismissed. |

Headless mode never blocks: file dialogs return null, script dialogs are
dismissed, the tray is skipped, and external links are not opened. Linux
headless still needs a display server (`xvfb-run` works).

## Things that surprise people

- `tests/desktop_macos.m` drives the desktop features headless and includes the
  backend to play AppKit's part. Its page script is `tests/desktop_api.inc`.
  Code that shows, focuses or moves a window in front must check `_headless`.
- `src/build.cl`, `src/bundle.cl` and `src/update.cl` are only in the `bezel`
  command: `bezel build` stages empty ones, so a function that main.cl calls in
  one of them also needs a line in the stub in `src/build.cl`. `src/desktop.cl` is
  only in apps with `clack_sources`.
- `platform/` is compiled for size (`minsize`), and a release build without native
  code of its own gets `-Oz`. Never let that reach an app's own sources.
- `tests/bundle.sh` signs ad hoc. Never use a real identity in a test: it can
  open a keychain window.
- After the run loop has ended, a call from another thread to the main thread
  must fail, not wait (`BZOnMainSync`).
- Built-in page commands are denied until native code calls
  `bezel_set_capabilities`. `bezel.clipboard.read()` rejecting with
  "capability denied" is working as designed.
- On macOS the window opens before the page, in the colour
  `bezel__page_background` reads from the HTML and CSS. A colour it is not sure
  of must stay "unknown": a wrong one is a visible flash. Add a case to
  `tests/background.c` for every rule you teach it.
- `tests/launch.sh` tests real windowed launches without showing them. Never
  start `tests/launch_host.c` outside `bench/window_probe`.
- The default Content-Security-Policy blocks `eval` and remote loads from the
  page. Use `bezel_set_csp` if the app needs them.
- `bezel_register_asset` does not copy the bytes. Pass static data.
- An IPC handler returns JSON text allocated with `bezel_alloc`, NULL for
  null, or `bezel_ipc_error("message")` to reject.
- The handler runs on the UI thread. Long work belongs on another thread,
  reporting back with `bezel_emit_event`, which is thread-safe.
- macOS needs `-framework JavaScriptCore` in addition to Cocoa, WebKit and
  UniformTypeIdentifiers.

## Rules when changing this code

1. Change all three backends together, or record the gap in the backend's
   header comment.
2. Put shared logic in the `BEZEL_PLATFORM_IMPLEMENTATION` section of the
   header.
3. Never add a TCP listener or an HTTP server.
4. Never weaken path normalization, the origin check, or the default-deny
   capabilities without updating `SECURITY.md`.
5. After editing `runtime/bezel.js`, refresh the embedded copy (script in
   `CONTRIBUTING.md`) and keep the file under 2 KB.
6. Build with warnings on and run the headless round trip described in
   `CONTRIBUTING.md` before reporting the work as done. Say which platforms
   you actually ran and which you only compiled.
7. Do not add `.github/workflows/`.
8. Do not commit secrets, build output or screenshots.
