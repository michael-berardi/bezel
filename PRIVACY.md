# Privacy

Bezel is a [Pareto Cybernetics](https://paretocybernetics.com) project.

Bezel collects nothing. It has no telemetry, no analytics and no crash
reporting, and it opens no listening port.

Bezel adds no network connection to the apps you build with it, unless the app
asks for the update notice with `[updates]` in `bezel.toml`. Such an app asks
GitHub for its latest release at most once a day, anonymously; see
[docs/updates.md](docs/updates.md#a-notice-in-your-app). What an app's own code
contacts is up to the app.

## The update check in the `bezel` command

At most once a day, after a command in a terminal, `bezel` asks GitHub's public
API for the latest release. The request has no version, identifier or machine
data. As with any web request, GitHub sees your IP address. Turn it off with
`bezel update --notify off` or `BEZEL_NO_UPDATE_CHECK=1`. New versions of Bezel are downloaded only
by `bezel update`, or in the background if you turn automatic updates on. Details
and the files it keeps are in [docs/updates.md](docs/updates.md).

## Installing Clack

Separately, on Apple Silicon, `bezel build` and `bezel run` download Clack from
GitHub if it isn't installed and `CLACK` isn't set. Bezel verifies the release
and installs it under `~/.local`. Set `BEZEL_NO_AUTO_CLACK=1` to disable this
download. `bezel doctor` never installs Clack.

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

On macOS, an app with `single_instance` keeps an empty lock file and a socket in
the user's private cache directory, and an app bundle keeps its `fs_roots` in
`~/Library/Application Support/<identifier>`.

## Third-party components

The web view is a system component (WKWebView, WebKitGTK or the Microsoft Edge
WebView2 Runtime) and follows its vendor's own privacy terms. Bezel does not
change their settings beyond what is listed in `SECURITY.md`. With the default
Content-Security-Policy the page cannot load remote resources; an app that
relaxes it is responsible for what its page contacts.
