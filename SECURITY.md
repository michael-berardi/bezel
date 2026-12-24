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
`bezel://app/` custom URL scheme. Bezel opens no TCP port and runs no HTTP
server, so nothing else on the machine or network can reach the app's files or
its IPC bridge.

**Asset paths cannot escape.** Every request path is percent-decoded once and
normalized. A request is rejected with 400 if it has a `..` segment, a
backslash, a control byte, a malformed percent escape or an encoded `/`. The
lookup is an exact match in an in-memory table; the file system is never
touched. `bezel_register_asset` applies the same rules and refuses `..`.

**The bridge is origin-locked.** An IPC message is handled only when it comes
from the main frame of a trusted origin. Trusted means `bezel://app`, plus the
origin of the entry URL when native code chose a different one (for example a
local dev server). Anything else is dropped and logged.

**The main frame stays on trusted origins.** Navigation to any other origin is
cancelled. A link the user clicks opens in the default browser (`http`,
`https` and `mailto` only) instead of inside the app.

**Capabilities are denied by default.** Page JavaScript cannot use the
clipboard, the file dialogs or the window title until native code grants each
one with `bezel_set_capabilities`. File dialogs return a path only; reading or
writing the file is up to commands the app chooses to expose.

**Commands and replies are validated.** Command names are limited to
`[A-Za-z0-9_.:/-]`, 128 bytes. The `bezel.` prefix is reserved and never
reaches the app's handler. A handler reply that is not valid JSON is turned
into a rejected Promise rather than evaluated.

**A restrictive Content-Security-Policy is the default.** HTML assets are sent
with a policy that allows only `bezel://app` content plus inline script and
style, and blocks `eval` and remote network loads. Change it with
`bezel_set_csp`.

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

- Linux: the WebKitGTK 4.x API does not say which frame sent a script message,
  so the trust check uses the main-frame URL. Keep the default policy, which
  blocks foreign frames, unless you trust what you embed. Response headers,
  including the policy, need WebKitGTK 2.36 or later.
- Windows: needs WebView2 Runtime 110 or later for custom scheme registration.
  Headless runs share one profile folder under `%LOCALAPPDATA%`.
- macOS: `transparent` and `vibrancy` set the web view's `drawsBackground`
  property through key-value coding, which is not public API.
- `'unsafe-inline'` is in the default policy so that small apps work without a
  build step. Apps that render untrusted text should set a stricter policy.
- The native side is fully trusted. A command handler that exposes file or
  process access to the page is responsible for its own checks.
