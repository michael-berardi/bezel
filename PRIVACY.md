# Privacy

Bezel is a [Pareto Cybernetics](https://paretocybernetics.com) project.

The Bezel platform layer collects nothing. It has no telemetry, no analytics,
no crash reporting and no update check, and it makes no network connection of
its own. It opens no listening port.

## What an app built with Bezel can touch

| Thing | When |
| --- | --- |
| Clipboard text | Only when native code calls `bezel_clipboard_get/set`, or the page does after native code granted `BEZEL_CAP_CLIPBOARD_READ/WRITE`. |
| File paths | Only the path the user picks in an open or save dialog. Bezel does not read the file. |
| Screenshots | Only when requested with `bezel_screenshot_png` or the screenshot argument of `bezel_run`. The PNG is the app's own web view, written to the path given. |
| Page errors | In headless or devtools mode, `console.error`, `console.warn` and uncaught errors from the page are copied to the process's stderr. |

## What is stored on disk

The system web view keeps the page's cookies, local storage and caches, as a
browser would:

- macOS: the default WebKit data store for the app. Headless runs use a
  non-persistent store and leave nothing behind.
- Linux: the default WebKitGTK data and cache directories for the app.
  Headless runs use an ephemeral context and leave nothing behind.
- Windows: `%LOCALAPPDATA%\<exe name>\WebView2`, or `WebView2-headless` for
  headless runs.

## Third-party components

The web view is a system component (WKWebView, WebKitGTK or the Microsoft Edge
WebView2 Runtime) and follows its vendor's own privacy terms. Bezel does not
change their settings beyond what is listed in `SECURITY.md`. With the default
Content-Security-Policy the page cannot load remote resources; an app that
relaxes it is responsible for what its page contacts.
