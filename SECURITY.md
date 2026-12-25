# Security

Bezel is a [Pareto Cybernetics](https://paretocybernetics.com) project.

## Reporting a vulnerability

Report it privately through GitHub's "Report a vulnerability" button on the
Security tab of this repository. Do not open a public issue for a suspected
vulnerability. Include the platform, the OS and web view versions, and the
smallest page or command sequence that shows the problem.

Supported: the latest release.

## Security model of the platform layer

The web page is treated as less trusted than the native (Clack) side. These
rules are enforced in `platform/bezel_platform.h` and the three backends.

**No network listener.** Assets are served from memory through the
`bezel://app/` custom URL scheme (or the app's own `[app] origin`). Bezel opens no TCP port and runs no HTTP
server, so nothing else on the machine or network can reach the app's files or
its IPC bridge.

**Asset paths cannot escape.** Every request path is percent-decoded once and
normalized. A request is rejected with 400 if it has a `..` segment, a
backslash, a control byte, a malformed percent escape or an encoded `/`. The
lookup is an exact match in an in-memory table; the file system is never
touched. `bezel_register_asset` applies the same rules and refuses `..`.

**The bridge is origin-locked.** An IPC message is handled only when it comes
from the main frame of a trusted origin. Trusted means the app's origin
(`bezel://app` unless the app sets its own; browser schemes are refused), plus the
origin of the entry URL when native code chose a different one (for example a
local dev server). Anything else is dropped and logged.

**The main frame stays on trusted origins.** Navigation to any other origin is
cancelled. A link the user clicks opens in the default browser (`http`,
`https`, `mailto` and `tel` only) instead of inside the app.

**Capabilities are denied by default.** Page JavaScript cannot use the
clipboard, the file dialogs or the window title until native code grants each
one with `bezel_set_capabilities`. File dialogs return a path only (`dialog:open` grants open dialogs only; `dialog` also grants save dialogs); reading or
writing the file is up to commands the app chooses to expose. Intercepting window close or quit from a page (`setCloseGuard`) requires `window:close-guard`.

**Every window has its own permissions.** A window other than the main one
starts with none, and without `ipc` it cannot call the app's handler. Only native
code and `bezel.toml` grant them; a page cannot. A window can only load the app's
own pages. Events named `bezel:*` come from native code only.

**File paths, the camera and the microphone are opt-in.** Dropped file paths
reach a window only if it was opened with `fileDrops`. Camera and microphone
requests are refused unless the app allows them, and even then the user is asked:
by macOS, by the web view on Windows, and by Bezel itself on Linux, where nothing
else asks. Bezel names the app and the device, asks once for each device, and
keeps the answer until the app ends. A headless or mirror run refuses.

**Single instance stays on the machine.** It uses a lock and a Unix socket
(mode 0600) in the user's private cache directory. Both sides check that the
other is the same user. On Windows it is a mutex and a named pipe with the user
and the session in their names. Only that user may open them, and a launch sends
nothing until it has checked that the pipe belongs to its own user; the other side
can identify it, but not act as it. A message has a size and a time limit, and only
the app's native code, and its main page with `events`, get to see it. A launch that
cannot hand over says so.

**Commands and replies are validated.** Command names are limited to
`[A-Za-z0-9_.:/-]`, 128 bytes. The `bezel.` prefix is reserved and never
reaches the app's handler. A handler reply that is not valid JSON is turned
into a rejected Promise rather than evaluated.

**A restrictive Content-Security-Policy is the default.** Every asset is sent
with a policy, because an SVG file can be a page too and a worker follows the
policy of its own script. It allows only the app's own content plus inline
script and style, and blocks `eval` and remote network loads. Change it with
`bezel_set_csp`.

**Large results are served once.** A reply or event of 64 KB or more, and raw
bytes, wait in memory under `<origin>/__bezel/<128-bit random name>`. Only the
window they are for can fetch them, once; they are dropped when that window
closes or loads a new page, when its process dies, and when the page no longer
wants them. The default policy is unchanged. A policy that forbids the page to
fetch from itself is obeyed: the page then asks the bridge for the value, under the
same rules, and never gets raw bytes.

**The tray, the Dock and activation are native only.** Pages have no command for
them; a page gets the choices and clicks as events. A page learns its own window
label.

**Build settings stay out of the app.** `[bundle]` in `bezel.toml` is not copied
into the program, and the signing identity is never printed. Bundled files cannot
come from outside the app's folder, and a link that leaves the bundle is refused.

**A Windows setup program changes all or nothing.** It unpacks beside the old
version and moves the files in place only when all of them can be replaced. It and
the uninstaller remove only files that the app's own list names, and no list
reaches outside the app's folder.

**Headless runs are sealed.** No dialogs, no tray, no external browser, and a
non-persistent data store on macOS and Linux.

## The update notice

Only apps with `[updates]` in `bezel.toml` have it. The request is made in native
code over HTTPS by `/usr/bin/curl`; the page's Content-Security-Policy is not
relaxed. From the reply only a tag of the form `x.y.z` is used, and the link it
opens is built from your own `repo` setting, never taken from the reply. The
page can use the three buttons only after a notice was shown and until one is
chosen or the check is switched off, and they reach nothing else.

## Known limits

- Linux: the WebKitGTK 4.x API does not say which frame sent a script message.
  Each window therefore has a random key that only the bridge in its top frame
  knows, and a message without it is dropped. The question about the camera and
  microphone cannot tell frames apart either. Keep the default policy, which
  blocks foreign frames, unless you trust what you embed. Response headers,
  including the policy, need WebKitGTK 2.36 or later.
- Windows: needs WebView2 Runtime 110 or later for custom scheme registration.
  Headless runs share one profile folder under `%LOCALAPPDATA%`.
- macOS: `transparent` and `vibrancy` set the web view's `drawsBackground`
  property through key-value coding, which is not public API.
- `'unsafe-inline'` is in the default policy so that small apps work without a
  build step. Apps that render untrusted text should set a stricter policy.
- `window:all` lets a page open a window under any label, with that label's
  permissions. The new window still shows only the app's own pages.
- The native side is fully trusted. A command handler that exposes file or
  process access to the page is responsible for its own checks.
