# Desktop features

Several windows, window control, events, file drops, menus, single instance,
restart, links and media permissions. Everything here is off until native code
or `bezel.toml` asks for it, and the page may do none of it until granted.

**Platforms.** macOS, Linux (GTK 3 and WebKitGTK 4.1, from Ubuntu 22.04 on) and
Windows 10 and 11 (WebView2) have all of it. What differs: traffic lights are
macOS only. `vibrancy` is Mica or Acrylic on Windows 11, and nothing on Linux,
where `transparent` needs a compositor. The tray on Linux needs
`libayatana-appindicator3` or `libappindicator3`; without one the app says so
and goes on.

## Native code

`[native] c_sources` adds C or Objective-C to the app, `clack_sources` adds Clack:

```toml
[security]
capabilities = ["native:work", "window:control"]
[native]
clack_sources = ["native/app.cl", "native/jobs.cl"]   # crate::app, crate::jobs
```

| When | C | Clack (`#[no_mangle] pub extern "C"`) |
|---|---|---|
| Launch, before the main window | `int bezel_app_start(void)` | `fn bezel_clack_start() -> i64` |
| A `native.*` call from a page | `char *bezel_app_ipc(cmd, payload)` | `fn bezel_clack_ipc(cmd: String, payload: String) -> String` |
| A window event | `bezel_set_window_handler` | `fn bezel_clack_window_event(window: String, event: String, json: String) -> i64` |
| The process ends | `void bezel_app_shutdown(void)` | `fn bezel_clack_stop()` |

With `c_sources`, `bezel_app_ipc` and `bezel_app_shutdown` are required. Everything
else is optional. In Clack, return JSON, `"!why"` for an error, or `""` for a
command it does not know. With both languages, Clack is asked first, and its
window event function gives way to a handler that C sets.

**The start hook** runs on the main thread before the main window opens and before
any page can make a call. It can set window options and handlers, add menu items,
start threads and open windows; the main window then comes up in front of those.
Return 0 to go on. Any other value stops the launch with nothing shown, and is the
exit status (1 if it would read as 0). The window waits for the hook, so give slow
work to a thread. A thread may use window calls at once: they wait for the app to
be up, and fail once it has ended. The hook also runs in headless and mirror runs.
In Clack, `crate::desktop::headless()` and `mirror()` tell them apart.

Clack code calls the app through `crate::desktop`:

```clack
#[no_mangle]
pub extern "C" fn bezel_clack_start() -> i64 {
    crate::desktop::window("status", "open", "{\"url\":\"status.html\"}");
    std::thread::spawn(crate::jobs::watch, 0);
    0
}
#[no_mangle]
pub extern "C" fn bezel_clack_ipc(cmd: String, payload: String) -> String {
    if cmd == "native.work" {
        std::thread::spawn(crate::jobs::work, crate::desktop::defer());
        return "null";   // jobs::work calls crate::desktop::resolve(ticket, json)
    }
    ""
}
```

It has `window`, `window_options`, `emit`, `emit_to`, `emit_bytes`, `menu`, `tray`,
`defer`, `resolve`, `resolve_bytes`, `reject`, `reject_json`, `error`, `activate`,
`hide_app`, `dock_icon`, `caller`, `resource`, `headless`, `mirror` and `quit`; see
[`src/desktop.cl`](../src/desktop.cl). A C host calls `bezel_set_start_handler`.

## Calls answered later

A handler that cannot answer yet takes a ticket and returns. The window stays
responsive, and any thread settles the call.

```c
char *bezel_app_ipc(const char *cmd, const char *payload) {
    uint64_t ticket = bezel_ipc_defer();
    start_work(ticket);   /* later: bezel_ipc_resolve(ticket, "{\"ok\":true}") */
    return NULL;          /* or:    bezel_ipc_reject(ticket, "why") */
}
```

An answer for a window that has closed or reloaded is dropped.
`bezel_ipc_window()` names the calling window.

## Errors with a value

A page's call rejects with an `Error` that holds the message. To reject with a
value of your own, an object for example, return
`bezel_ipc_error_json("{\"code\":\"expired\"}")`, or settle a ticket with
`bezel_ipc_reject_json`. In Clack: `crate::desktop::error(json)` and
`reject_json(ticket, json)`.

```js
try { await bezel.invoke('native.claim') } catch (e) { if (e.code === 'expired') renew() }
```

## Large results and raw bytes

On macOS a reply or event of 64 KB or more is not written into a script: the
page fetches it once from the app's own address. Nothing changes for the page.
Measured on an Apple silicon Mac, a 20 MB list of objects took 48 ms instead of
2.8 seconds, and a 1 MB one 3 ms instead of 13.

For raw bytes, answer a ticket with `bezel_ipc_resolve_bytes` or send an event with
`bezel_emit_bytes(label, name, bytes, len)` (`label` NULL is every window); in
Clack `resolve_bytes` and `emit_bytes`. The page gets an `ArrayBuffer`: 1 MB took
1 ms and 20 MB 6 ms (base64 text in a script: 4 and 55 ms). Events keep the order
they were sent in.

The order holds among events. A large reply and an event sent right after it may
arrive in either order.

A Content-Security-Policy of your own, in `bezel.toml` or in a `<meta>` tag, must
let the page fetch from itself (`'self'` or the page origin in `connect-src`, or in
`default-src` without one). Without that, and on a development server's page, large
JSON still arrives, the slow way, and raw bytes are refused with an error.

## Page origin and saved data

The app's pages are at `bezel://app`. The page's `localStorage` and IndexedDB are
kept per bundle identifier and per this address, so an app that moves here from a
shell with another address, such as `tauri://localhost`, finds its saved data
only under the same two:

```toml
[app]
origin = "tauri://localhost"
[bundle]
identifier = "com.example.app"   # the one the app had
```

C: `bezel_set_page_origin` before `bezel_run`. The form is `scheme://host`, in
lower case, and not a scheme the browser owns (`http`, `https`, `file` ...). It
applies to the app's own files, so a page that names `bezel://app` in full needs
the new address. Saved data belongs to the bundle: on macOS under `~/Library/WebKit/<identifier>`
and on Linux AppImages under `$XDG_DATA_HOME/<identifier>` (default
`~/.local/share/<identifier>`). `tests/origin.sh` proves it on macOS and
`tests/linux/run.sh` proves it on Linux.

## Events

| From | Call | Reaches |
|---|---|---|
| Native | `bezel_emit_event(name, json)` | every window |
| Native | `bezel_emit_event_to(label, name, json)` | one window |
| Page, `events` | `bezel.invoke('bezel.events.emit', {name, payload, to})` | `to`, or every window |

Pages listen with `bezel.on(name, fn)`. A page cannot send names that start
with `bezel`.

`bezel.window.label` is the window's own label, there before the page's first
script runs.

## Permissions

`[security] capabilities` belongs to the main window. Other windows get only
what a pattern gives them (`bezel_set_window_capabilities` in C):

```toml
[security]
capabilities = ["ping", "window:control", "window:all", "events"]
media = ["microphone"]            # default: none

[window_capabilities]
"display-*" = ["events", "window:control", "ipc"]
```

| Capability | Lets the page |
|---|---|
| `window` | set its own title |
| `window:control` | run window operations on its own window and get its events |
| `window:all` | open windows, list them and act on any by `label` |
| `events` | emit events |
| `dialog`, `clipboard:read`, `clipboard:write` | as before |
| `opener` | open `http`, `https` and `mailto` links outside the app |
| `app:restart` | restart the app |
| `ipc` | (other windows only) call app commands at all |

A page cannot change what a window may do. A page with `window:all` can open a
window under any label, though, and that window gets what the label is granted, so
give `window:all` only to pages you would trust with all of it.

A window without `ipc` cannot reach the IPC handler. File, crypto, `ping` and
`native:*` grants stay app-wide; `ipc` decides which windows may use them.

## Windows

`bezel.invoke('bezel.window.<op>', args)` in a page,
`bezel_window_call(label, "<op>", json)` in C. `label` defaults to the caller's
window (`main` in C).

| Operation | Arguments |
|---|---|
| `open` | `label` and the options below |
| `list`, `monitors`, `state` | |
| `show` (`focus`), `hide`, `focus`, `center` | |
| `close` (may be refused), `destroy` | |
| `minimize`, `unminimize`, `maximize`, `unmaximize`, `toggleMaximize` | |
| `setFullscreen`, `setAlwaysOnTop`, `setVibrancy`, `setCloseGuard` | `value` (true) |
| `setSize`, `setMinSize` | `width`, `height` (content) |
| `setPosition` | `x`, `y` |
| `setTheme` | `value`: `"light"`, `"dark"` or null for the system's |
| `setTitle` | `title` |
| `startDragging` | call from a `mousedown` |

Positions are logical points from the top left of the primary screen.
`state` returns `url` (the page the window shows), `x`, `y`, `width`, `height`, `outerWidth`, `outerHeight`,
`scaleFactor`, `monitor` (with `workArea`), `titleBarInset`, `theme` and the
flags `visible`, `focused`, `minimized`, `maximized`, `fullscreen`,
`alwaysOnTop`, `vibrancy` and `closeGuard`, and `level` (macOS).

Options, for `open` and for `bezel_set_window_options` (main window):
`title`, `width`, `height`, `x`, `y`, `minWidth`, `minHeight`, `resizable`,
`frameless`, `transparent`, `vibrancy`, `titleBar: "overlay"`,
`trafficLights`, `trafficLightsDimmed`, `trafficLightPosition`, `vibrancyState`, `shadow`,
`alwaysOnTop`, `level`, `center`, `visible`, `theme`, `fileDrops`,
`closeGuard`. For `open` only: `url` (the app's own pages only), `focus` and
`borderless`.

`frameless` hides the title bar and keeps the rounded corners and the edge of a
macOS window. `borderless` (macOS, only for `open`) leaves those out as well: the
window is a plain rectangle, and with `transparent` only what the page draws can
be seen.

A window without `x` and `y` goes where macOS centers one, above the middle. With
`center` it goes to the exact middle of the primary screen, without the menu bar
and the Dock. `level` is macOS's window level, 0 to 25, for a window that must be
above others that stay on top (`alwaysOnTop` is 3).

`vibrancy` is true (the material `underWindowBackground`) or a material:
`titlebar`, `selection`, `menu`, `popover`, `sidebar`, `headerView`, `sheet`,
`windowBackground`, `hudWindow`, `fullScreenUI`, `tooltip`, `contentBackground`,
`underWindowBackground` or `underPageBackground`. `vibrancyState` is
`followsWindow` (default), `active` or `inactive`. `setVibrancy` takes the same
as `value` and `state`, and `state` reports `material`.

`trafficLightPosition: {x, y}` moves the window buttons: `x` is the left edge of
the close button, and the title bar becomes `y` taller than a button (the count
Tauri uses, so an app keeps its numbers), with the buttons centered vertically
inside it. `trafficLightsDimmed` keeps the macOS window buttons gray until hovered while preserving native hover glyphs and actions. `state` reports `windowButtons`.

The main window's can be set in `bezel.toml`:

```toml
[app]
name = "Terminal"
single_instance = "com.example.terminal"

[window]
title_bar = "overlay"
traffic_lights = false
traffic_lights_dimmed = false
file_drops = true
close_guard = false
always_on_top = false
center = true
min_width = 900
min_height = 600
vibrancy = "sidebar"          # or true
vibrancy_state = "active"
traffic_light_position = [14, 25]

[menu]
items = ["File|new|New Terminal|CmdOrCtrl+T", "App|settings|Settings…|CmdOrCtrl+,"]
```

With an overlay title bar or a frameless window, an element marked
`data-bezel-drag-region` drags the window (clicking non-interactive child
elements inside it drags too; mark exclusions with `data-bezel-no-drag`), and a
double press maximizes it (needs `window:control`).

On macOS overlay windows, Bezel automatically injects live traffic-light
safe-area CSS custom properties on `:root` (`--bezel-titlebar-height`,
`--bezel-traffic-lights-x/y/width/height/right/bottom`, `--bezel-safe-area-top`,
`--bezel-safe-area-left`) and `data-bezel-titlebar` /
`data-bezel-traffic-lights` / `data-bezel-fullscreen` attributes before first
paint and updates them on resize and fullscreen transitions. In `mirror` mode,
Bezel checks the rendered DOM against the native traffic-light exclusion rect
and fails the mirror check (reporting exact `text`, `interactive`, `divider`,
and `media` collisions under `chrome.collisions`) if any element overlaps the
window buttons (pass `--allow-chrome-overlap` to inspect without failing).

## Window events

The page of a window with `window:control` gets these with
`bezel.on('bezel:<event>', fn)`. Native code gets all of them through
`bezel_set_window_handler`.

| Event | Detail |
|---|---|
| `focus`, `blur` | |
| `move` / `resize` | `x`, `y` / `width`, `height` |
| `theme` | `theme` |
| `close-requested` | sent to the page only with `closeGuard` |
| `reopen` | `visible`; a click on the Dock icon, main window with `window:control` |
| `tray-click` | `button`: `"left"` or `"right"`; main window |
| `closed` | native only |
| `quit-requested` | native only, `session`: a logout, restart or shutdown |
| `web-process-gone` | native only, `recovered` |

A handler returns nonzero to refuse `close-requested` or `quit-requested`.
To tidy up first, refuse `quit-requested` and call `bezel_quit` when that is done.
With `session`, macOS waits up to 20 seconds for it, and then calls the logout off.
A page with `window:close-guard` refuses with `setCloseGuard`, then calls `destroy` when it is ready.
Closing the main window ends the app. A click on the Dock icon shows a hidden main
window again; a native handler that returns nonzero for `reopen` does that itself.

## File drops

With `fileDrops`, the window gets `bezel:drag-enter`, `bezel:drag-over`, `bezel:drag-leave` and
`bezel:drop` with `x` and `y` (page coordinates; `drag-enter` and `drop` also carry `paths`). Other drags behave as
in any web page. Without it, paths never reach the app.

## Menus

macOS apps already have the application (with `Services`), Edit, View (with
`Enter Full Screen`) and Window (with `Bring All to Front`) menus in the
standard order (`File`, `Edit`, `View`, custom menus, `Window`, `Help`).
`bezel_menu_add(menu, id, title, accelerator)` or `[menu] items` adds to them or
makes new menus. `bezel_set_menu_options(json)` (or `[menu] window_close` and
`order` in `bezel.toml`) lets an app omit `Window -> Close` (`{"windowClose":
false}`) or set its own menu bar order (`{"order": [...]}`; menus it does not
name follow). Accelerators are
`CmdOrCtrl`, `Shift`, `Alt`, `Ctrl` and one key (`T`, `,`, `Enter`, `Up`, `F5`,
`Plus` ...). Choosing an item sends `bezel:menu` with `{id}` to the key window.
On Windows they also work while the page has the keyboard, and come before the page;
browser shortcuts such as F5, Ctrl+R and Ctrl+P are off unless `devtools` is on.
A held shortcut fires once. A menu named `Help` goes last and is the app's help
menu.

## Tray item

`bezel_tray_update(json)` in C, `crate::desktop::tray(json)` in Clack, from any
thread. A key that is left out keeps its value, `null` clears it, and NULL (Clack:
`""`) removes the item.

```json
{"icon": "tray.png", "template": true, "tooltip": "Recorder", "menuOnLeftClick": true,
 "menu": [{"id": "open", "title": "Open"}, {"separator": true},
          {"id": "mute", "title": "Mute", "checked": true, "enabled": false},
          {"title": "More", "items": [{"id": "quit", "title": "Quit"}]}]}
```

The icon is a bundled resource, a file of the frontend or an absolute path, shown
18 points high. A template icon follows the menu bar's colour. A choice sends
`menu` with `{id, tray: true}`, to native code and to the main page as
`bezel:menu`. A click sends `tray-click`; with `menuOnLeftClick: false` a left
click only reports and a right click opens the menu. Until a `menu` is given, the
item offers Show Window and Quit. `bezel_tray_set(title, tooltip)` still works. A
headless run shows nothing. Pages cannot change the tray.

## Activation and the Dock

`bezel_app_activate()` brings the app to the front and `bezel_app_hide()` hides it
(`activate` and `hide_app` in Clack). `[app] dock_icon = false` runs the app
without a Dock icon and menu bar, also from the first moment of a bundle's launch
(`LSUIElement`); `bezel_set_dock_icon` and `dock_icon` change it while the app
runs. An app that starts without a window on screen sets `{"visible": false}` in
its start hook.

## Single instance and restart

`bezel_single_instance(id, 0, NULL)` returns 0 when the app is already running,
after sending it this launch's arguments. The first instance shows its window
and gets `second-instance` with `{args, cwd}` (its page needs `events`). It uses
a lock file and a Unix socket in the user's private cache directory, or a named
pipe for this user and session on Windows, not the network. `bezel.toml` does this for windowed runs; headless and mirror runs
never join. A launch while the first instance is quitting waits for up to five
seconds and then becomes the app. If the first instance does not answer, the call
returns -1, and a Windows app says so in a message.

`bezel_restart()` (page: `bezel.app.restart`) quits, and starts the executable
again with the same arguments once this process is gone. Of its open files, only
stdin, stdout and stderr go along. A headless run restarts once at most.

## Dialogs, links, media and crashes

- `bezel.dialog.openFile({directory: true, multiple: true})` chooses folders or
  several files (an array).
- `openFile` and `saveFile` take `defaultPath`, an absolute path where the dialog
  starts. A path that is not a folder starts in its folder, and in `saveFile` also
  names the file.
- `bezel.opener.openUrl` takes `{url}`.
- The camera and microphone are refused without a prompt unless `media` allows
  them; then the user is asked. On Linux the system does not ask, so Bezel does,
  once for each device until the app ends.
- If a window's web process dies, it is reloaded, at most three times a minute.
  A headless run with an eval or screenshot pending fails instead.
