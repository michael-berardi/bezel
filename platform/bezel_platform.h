/* SPDX-License-Identifier: Apache-2.0
 *
 * bezel_platform.h - Bezel native platform ABI (C11).
 *
 * One header, three backends:
 *   platform/macos/bezel_macos.m    AppKit + WKWebView
 *   platform/linux/bezel_linux.c    GTK3 + WebKit2GTK
 *   platform/windows/bezel_win.c    Win32 + WebView2
 *
 * Callable from Clack through `extern "C"` and from plain C. Every type in the
 * public section is a fixed-width integer, a pointer, or a NUL-terminated
 * UTF-8 string.
 *
 * Rules that hold on every platform
 *   Threading   Call everything from the main (UI) thread. The exceptions are
 *               bezel_eval_js, bezel_emit_event, bezel_quit and the clipboard,
 *               which may be called from any thread. The IPC handler always
 *               runs on the main thread.
 *   Memory      Every `char *` returned by this API is owned by the caller and
 *               released with bezel_free(). Strings returned by a
 *               BezelIpcHandler must come from bezel_alloc() (or malloc on the
 *               same C runtime) and are released by the platform layer.
 *   Assets      Served from memory at bezel://app/<path>. There is no HTTP
 *               server and no TCP port.
 *   Desktop     Several windows, window control, events per window, menus,
 *               file drops, single instance, restart and resource paths are
 *               implemented on macOS. Elsewhere they return -1 or a "not supported" error.
 *   Security    Page JavaScript reaches native code only through the IPC
 *               bridge, only from the main frame, and only from a trusted
 *               origin (bezel://app or the app's page origin, plus that of
 *               a non-default entry_url). Built-in commands are denied until granted with
 *               bezel_set_capabilities().
 */
#ifndef BEZEL_PLATFORM_H
#define BEZEL_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BEZEL_VERSION "0.7.12"
#define BEZEL_ABI_VERSION 1

#ifndef BEZEL_API
#define BEZEL_API
#endif

/* ---- Window ------------------------------------------------------------ */

/* Flags are 0 or 1. A zeroed struct is valid: 1024x720, fixed size. */
typedef struct BezelWindowConfig {
    const char *title;    /* UTF-8; NULL uses the process name */
    int32_t width;        /* content size in points; <= 0 means 1024 */
    int32_t height;       /* <= 0 means 720 */
    int32_t min_w;        /* <= 0 means no minimum */
    int32_t min_h;
    int32_t resizable;
    int32_t frameless;    /* no title bar or window buttons */
    int32_t transparent;  /* window and page background are see-through */
    int32_t vibrancy;     /* macOS blur behind the page; ignored elsewhere */
    int32_t devtools;     /* enable the Web Inspector */
    int32_t headless;     /* no visible window, no dialogs, no tray */
} BezelWindowConfig;

#define BEZEL_WINDOW_CONFIG_DEFAULT \
    { NULL, 1024, 720, 320, 240, 1, 0, 0, 0, 0, 0 }

/* ---- Memory ------------------------------------------------------------ */

BEZEL_API const char *bezel_version(void);
BEZEL_API void *bezel_alloc(size_t size);
BEZEL_API void bezel_free(void *ptr);

/* ---- Embedded assets --------------------------------------------------- */

/* Registers `bytes` at bezel://app/<path>. `path` may start with "/" or not;
 * "." segments are dropped and any ".." segment is rejected. `bytes` is NOT
 * copied and must stay valid for the life of the process (embed it as static
 * data). `mime` may be NULL to pick one from the file extension. Registering a
 * path again replaces it. Returns 0, or -1 for a rejected path or no memory. */
BEZEL_API int bezel_register_asset(const char *path, const uint8_t *bytes,
                                   size_t len, const char *mime);

/* Content-Security-Policy sent with every asset. The default allows only
 * bezel://app content plus inline script/style and blocks remote network
 * loads. Pass a policy string to replace it, "" to send no policy, or NULL to
 * restore the default. Returns 0, or -1 on no memory. */
BEZEL_API int bezel_set_csp(const char *csp);

/* The address the app's pages and files have, "scheme://host" (macOS). The
 * default is bezel://app. The page's saved data (localStorage, IndexedDB) is
 * kept per bundle id and per this address, so an app that moved from another
 * shell sets the address it had there, for example tauri://localhost. Call it
 * before bezel_run; NULL restores the default. Returns 0, or -1 for an address
 * a browser owns (http, file ...), a malformed one, or where unsupported. */
BEZEL_API int bezel_set_page_origin(const char *origin);

/* ---- IPC --------------------------------------------------------------- */

/* Called on the main thread for each window.bezel.invoke(cmd, payload).
 * `payload_json` is the JSON text of the payload ("null" when omitted).
 * Return bezel_alloc'd JSON text to resolve the JS Promise, NULL to resolve
 * it with null, or bezel_ipc_error(msg) to reject it. Commands that start
 * with "bezel." are reserved for built-ins and never reach the handler. */
typedef char *(*BezelIpcHandler)(const char *cmd, const char *payload_json,
                                 void *ctx);

BEZEL_API void bezel_set_ipc_handler(BezelIpcHandler handler, void *ctx);

/* Builds a handler return value that rejects the JS Promise with
 * `new Error(message)`. */
BEZEL_API char *bezel_ipc_error(const char *message);

/* Rejects the Promise with the value of this JSON text, an object for example,
 * in place of an Error. */
BEZEL_API char *bezel_ipc_error_json(const char *json);

/* Built-in commands page JavaScript may use. Default: none. Native code can
 * always call the C functions below; this mask only gates the JS side. */
#define BEZEL_CAP_WINDOW          (1u << 0) /* bezel.window.setTitle */
#define BEZEL_CAP_CLIPBOARD_READ  (1u << 1) /* bezel.clipboard.read */
#define BEZEL_CAP_CLIPBOARD_WRITE (1u << 2) /* bezel.clipboard.write */
#define BEZEL_CAP_DIALOG          (1u << 3) /* bezel.dialog.openFile/saveFile */
/* Bits 4-15 are left to the host program. */
#define BEZEL_CAP_WINDOW_CONTROL  (1u << 16) /* bezel.window.* on its own window */
#define BEZEL_CAP_WINDOWS         (1u << 17) /* open windows, act on other ones */
#define BEZEL_CAP_EVENTS          (1u << 18) /* bezel.events.emit */
#define BEZEL_CAP_OPENER          (1u << 19) /* bezel.opener.openUrl */
#define BEZEL_CAP_RESTART         (1u << 20) /* bezel.app.restart */
#define BEZEL_CAP_IPC             (1u << 21) /* non-main windows: app commands */
#define BEZEL_CAP_DIALOG_OPEN     (1u << 22) /* bezel.dialog.openFile */
#define BEZEL_CAP_CLOSE_GUARD     (1u << 23) /* bezel.window.setCloseGuard */
#define BEZEL_CAP_ALL             0x00FF000Fu

BEZEL_API void bezel_set_capabilities(uint32_t caps);

/* Capabilities of the windows whose label matches `pattern` (a label, or a
 * prefix followed by '*'). "main" is the same as bezel_set_capabilities. A
 * window that matches nothing gets none, and without BEZEL_CAP_IPC cannot
 * call the IPC handler either. The last matching pattern wins. Returns 0, or
 * -1 for a bad pattern or a full table (32). */
BEZEL_API int bezel_set_window_capabilities(const char *pattern, uint32_t caps);

/* ---- Startup ------------------------------------------------------------ */

/* Runs once inside bezel_run, on the main thread, before the main window opens
 * and before any page can make a call. It may set window options and handlers,
 * start threads and open windows ("open" with bezel_window_call); the main
 * window comes up after it, in front. Return 0 to go on. Any other value stops
 * the launch with nothing shown, and bezel_run returns it. The window waits for
 * this handler, so leave slow work to a thread. */
typedef int (*BezelStartHandler)(void *ctx);
BEZEL_API void bezel_set_start_handler(BezelStartHandler handler, void *ctx);

/* The path of a file in the app bundle's Resources folder, or, without a
 * bundle, next to the executable. NULL when there is none, for ".." in `name`,
 * or where unsupported (Linux, Windows). */
BEZEL_API char *bezel_resource_path(const char *name);

/* ---- Calls answered later ---------------------------------------------- */

/* Inside an IPC handler: answer this call later. Returns a ticket, or 0 if
 * the page expects no reply. The handler's own return value is then ignored.
 * Answer the ticket once with one of the next two, from any thread. An answer
 * for a window that has closed or reloaded is dropped. */
BEZEL_API uint64_t bezel_ipc_defer(void);
BEZEL_API int bezel_ipc_resolve(uint64_t ticket, const char *json);
BEZEL_API int bezel_ipc_reject(uint64_t ticket, const char *message);
BEZEL_API int bezel_ipc_reject_json(uint64_t ticket, const char *json);

/* Answers a deferred call with raw bytes: the page gets an ArrayBuffer. The
 * bytes are copied. Where unsupported (Linux, Windows) the call is rejected
 * and -1 returned. */
BEZEL_API int bezel_ipc_resolve_bytes(uint64_t ticket, const void *bytes,
                                      size_t len);

/* Inside an IPC handler: the label of the window that made the call. */
BEZEL_API const char *bezel_ipc_window(void);

/* Mirror mode, for a disposable twin of the app. Call before bezel_run and
 * run headless. Every bezel.* page command then goes to the IPC handler
 * instead of running, so the host decides (and can deny) all of them.
 * `prelude_js` (statements, may be NULL; borrowed, so keep it alive until
 * bezel_run returns) runs after the page has loaded and before the startup
 * eval. The eval result is kept for bezel_mirror_result()
 * (NULL until an eval succeeds) instead of being printed. A prelude that
 * does not parse or that throws fails the eval. */
BEZEL_API void bezel_set_mirror(const char *prelude_js);
BEZEL_API const char *bezel_mirror_result(void);

/* Runs JavaScript in the page; the result is discarded. Any thread.
 * Returns 0 when queued, -1 when there is no page or `js` is not UTF-8. */
BEZEL_API int bezel_eval_js(const char *js);

/* Delivers `json` (JSON text; NULL means null) to every listener added with
 * window.bezel.on(name, fn). Any thread. Events sent before the page has
 * loaded are dropped. Returns 0 when queued, -1 for a bad name or bad JSON. */
BEZEL_API int bezel_plugin_emit_event(const char *name, const char *json);
BEZEL_API int bezel_emit_event(const char *name, const char *json);

/* As bezel_emit_event, to the one window with this label. */
BEZEL_API int bezel_emit_event_to(const char *label, const char *name,
                                  const char *json);

/* As bezel_emit_event, with raw bytes: listeners get an ArrayBuffer. `label`
 * NULL means every window. Events keep their order. Any thread (macOS). */
BEZEL_API int bezel_emit_bytes(const char *label, const char *name,
                               const void *bytes, size_t len);

/* ---- Windows (macOS) --------------------------------------------------- */

/* Options of the main window beyond BezelWindowConfig, as a JSON object. Call
 * before bezel_run; NULL clears. The keys are those of the "open" operation,
 * listed in docs/desktop.md. Returns 0, or -1 for bad JSON. */
BEZEL_API int bezel_set_window_options(const char *json);

/* One window operation: "open", "state", "show", "setSize" and so on (see
 * docs/desktop.md). `label` NULL means "main". Returns bezel_alloc'd JSON,
 * NULL for none, or a bezel_ipc_error (its first byte is 1). */
BEZEL_API char *bezel_window_call(const char *label, const char *op,
                                  const char *args_json);

/* What happens to windows. `event` is "focus", "blur", "move", "resize",
 * "theme", "close-requested", "closed", "drag-enter", "drag-over", "drag-leave", "drop",
 * "menu", "second-instance", "quit-requested", "web-process-gone", "reopen"
 * (a click on the Dock icon; {"visible":bool}) or "tray-click"
 * ({"button":"left"|"right"}). Return nonzero to refuse "close-requested" or
 * "quit-requested", or to handle "reopen" yourself. Main thread. */
typedef int (*BezelWindowHandler)(const char *label, const char *event,
                                  const char *json, void *ctx);
BEZEL_API void bezel_set_window_handler(BezelWindowHandler handler, void *ctx);

/* Adds an item to the menu titled `menu` (created when there is none; "App"
 * is the application menu). `accelerator` is like "CmdOrCtrl+Shift+T", or
 * NULL. Choosing it sends "menu" with {"id":...}. Returns 0 or -1. */
BEZEL_API int bezel_menu_add(const char *menu, const char *id,
                             const char *title, const char *accelerator);

/* Options for the application menu bar (macOS), as a JSON object; NULL clears.
 * Keys: "windowClose" (bool, default true; false omits Window -> Close) and
 * "order" (array of menu titles after the application menu). Returns 0 or -1. */
BEZEL_API int bezel_set_menu_options(const char *json);

/* ---- Application (macOS) ----------------------------------------------- */

/* Call before bezel_run. Returns 1 when this is the only instance for this
 * user and `app_id`, 0 when another one is running and has been sent this
 * one's arguments (exit now), -1 on failure or where unsupported. With
 * `argv` NULL the process's own arguments are sent. The running instance
 * gets "second-instance" with {"args":[...],"cwd":"..."}. */
BEZEL_API int bezel_single_instance(const char *app_id, int argc,
                                    const char *const *argv);

/* Ends bezel_run and starts this executable again, with the same arguments,
 * once this process has exited. Use it after an update replaced the file. */
BEZEL_API int bezel_restart(void);

/* Brings the app in front of the others, or hides it with all its windows.
 * Returns 0, or -1 where unsupported. */
BEZEL_API int bezel_app_activate(void);
BEZEL_API int bezel_app_hide(void);

/* 0 runs the app without a Dock icon and menu bar, 1 (the default) with them.
 * Before bezel_run or while it runs. Returns 0, or -1 where unsupported. */
BEZEL_API int bezel_set_dock_icon(int visible);

/* What the page may ask the user for. Default: nothing, so getUserMedia is
 * refused without a prompt. */
#define BEZEL_MEDIA_CAMERA     (1u << 0)
#define BEZEL_MEDIA_MICROPHONE (1u << 1)
BEZEL_API int bezel_set_media_permissions(uint32_t mask);

/* ---- Native OS primitives ---------------------------------------------- */

/* Modal file pickers. `extensions_csv` filters by extension ("png,jpg");
 * NULL allows every file. Return the chosen absolute path, or NULL when the
 * user cancels or the app is headless (dialogs never block an agent). */
BEZEL_API char *bezel_dialog_open_file(const char *title,
                                       const char *extensions_csv);
BEZEL_API char *bezel_dialog_save_file(const char *title,
                                       const char *default_name);

/* macOS: {"title","extensions","directory":bool,"multiple":bool,
 * "defaultPath"}. Returns a JSON path, a JSON array of paths with "multiple",
 * or NULL. "defaultPath" is where the dialog starts. */
BEZEL_API char *bezel_dialog_open(const char *options_json);

/* macOS: {"title","defaultName","defaultPath"}. A "defaultPath" that is not a
 * folder also names the file. Returns a JSON path or NULL. */
BEZEL_API char *bezel_dialog_save(const char *options_json);

/* Opens an http, https, mailto or tel link outside the app. Returns 0, or -1 for
 * any other link. Headless mode validates and opens nothing. */
BEZEL_API int bezel_open_url(const char *url);

/* Plain-text clipboard. get returns NULL when the clipboard has no text. */
BEZEL_API char *bezel_clipboard_get(void);
BEZEL_API int bezel_clipboard_set(const char *text);

/* Menu-bar / system tray item. Both NULL removes it. A no-op in headless
 * mode. May be called before bezel_run. Returns 0, or -1 if unsupported. */
BEZEL_API int bezel_tray_set(const char *title, const char *tooltip);

/* The tray item in full (macOS). A JSON object; a key that is left out keeps
 * its value, null clears it, and NULL for `json` removes the item:
 *   "icon"      a bundled resource, an embedded asset or an absolute path
 *   "template"  true: the icon follows the menu bar's colour (default false)
 *   "title", "tooltip"
 *   "menu"      [{"id","title","enabled","checked","accelerator","items"},
 *                {"separator":true}]; without one ever set: Show Window, Quit
 *   "menuOnLeftClick"  default true
 * A choice sends "menu" with {"id":...,"tray":true}, a click "tray-click".
 * Any thread. Returns 0, or -1 for bad input or where unsupported. */
BEZEL_API int bezel_tray_update(const char *json);

BEZEL_API int bezel_window_set_title(const char *title);

/* Renders the live web view to a PNG file and waits for it (up to 10 s).
 * Works in headless mode. Returns 0, or -1 on failure. */
BEZEL_API int bezel_screenshot_png(const char *out_path);

/* ---- Lifecycle --------------------------------------------------------- */

#define BEZEL_EXIT_OK      0
#define BEZEL_EXIT_FAILED  1 /* page load, eval or screenshot failed */
#define BEZEL_EXIT_USAGE   2 /* bad arguments, wrong thread, no display */
#define BEZEL_EXIT_TIMEOUT 3 /* auto_exit_ms passed with work still pending */

/* Creates the window, loads `entry_url` (NULL means
 * bezel://app/index.html) and runs the UI loop until the app quits. Returns
 * the process exit code.
 *
 *   startup_eval_js  Optional. Runs once the page has loaded, as the body of
 *                    an async function, so `await` works. A single expression
 *                    is the result; otherwise use `return`. The result is
 *                    printed to stdout as one line of JSON.
 *   screenshot_path  Optional. A PNG of the web view is written here after
 *                    the eval has finished.
 *   auto_exit_ms     > 0 stops the app after that many milliseconds.
 *
 * In headless mode with an eval and/or screenshot, the app exits as soon as
 * they finish (0 on success, 1 on failure); auto_exit_ms is then a deadline
 * and reaching it returns BEZEL_EXIT_TIMEOUT. */
BEZEL_API int bezel_run(const BezelWindowConfig *cfg, const char *entry_url,
                        const char *startup_eval_js,
                        const char *screenshot_path, int auto_exit_ms);

/* Stops bezel_run, which then returns `exit_code`. Any thread. */
BEZEL_API void bezel_quit(int exit_code);

#ifdef _WIN32
/* Windows host accessors for native plugins. */
BEZEL_API void *bezel_win_main_hwnd(void);
BEZEL_API void *bezel_win_webview2_env(void);
BEZEL_API void bezel_win_set_browser_args(const char *args);
BEZEL_API void bezel_win_set_eco_qos(int enabled);
#endif

#ifdef __cplusplus
}
#endif

/* ======================================================================== *
 * Shared implementation. Each backend defines BEZEL_PLATFORM_IMPLEMENTATION
 * before including this header, in exactly one translation unit. Nothing
 * below is part of the ABI.
 * ======================================================================== */
#ifdef BEZEL_PLATFORM_IMPLEMENTATION

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define BEZEL__INTERNAL static __attribute__((unused))
#else
#define BEZEL__INTERNAL static
#endif

#define BEZEL__PATH_MAX 1024
#define BEZEL__ORIGIN_DEFAULT "bezel://app"
/* From here on, results and events go to the page as a request to the app's
 * own address, not inside a script, where the backend can do that. In a fast row
 * of calls, scripts of 100 KB and more pile up in WebKit by the hundred MB. */
#define BEZEL__LARGE (64u << 10)

/* BEGIN runtime/bezel.js - byte-for-byte copy; see CONTRIBUTING.md to
 * regenerate after editing runtime/bezel.js. */
static const char bezel__runtime_js[] =
    "/*! Bezel bridge 0.1.0 | Apache-2.0 | paretocybernetics.com */\n"
    "(function(w){'use strict';\n"
    "if(w.bezel)return;\n"
    "var n=Math.floor(Math.random()*1e9)*1000,p={},l={},F=Object.freeze,f=w.fetch,Q,N=0;\n"
    "function send(s){var h=w.webkit&&w.webkit.messageHandlers&&w.webkit.messageHandlers.bezel,c=w.chrome&&w.chrome.webview;\n"
    "if(h)h.postMessage(s);else if(c)c.postMessage(s);else throw new Error('bezel: native bridge unavailable')}\n"
    "function invoke(cmd,payload){return new Promise(function(res,rej){var id=++n;p[id]=[res,rej];\n"
    "try{send(JSON.stringify({id:id,cmd:String(cmd),payload:payload===undefined?null:payload}))}catch(e){delete p[id];rej(e)}})}\n"
    "function on(ev,fn){(l[ev]=l[ev]||[]).push(fn);return function(){var a=l[ev]||[],i=a.indexOf(fn);if(i>=0)a.splice(i,1)}}\n"
    "function fire(ev,d){(l[ev]||[]).slice().forEach(function(x){try{x(d)}catch(e){console.error(e)}})}\n"
    "function later(v,ev){N++;Q=Promise.all([Q,v]).then(function(a){fire(ev,a[1])}).catch(console.error).then(function(){if(!--N)Q=0})}\n"
    "Object.defineProperty(w,'__bezel',{value:F({\n"
    "_r:function(id,ok,v){var q=p[id];if(q){delete p[id];ok&1?q[0](ok>1?v():v):q[1](ok?v:new Error(v))}return!!q},\n"
    "_f:function(u,b){return f.call(w,u).then(function(r){if(!r.ok)throw 0;return b?r.arrayBuffer():r.json()}).catch(function(){return invoke('bezel.large',u)})},\n"
    "_e:function(ev,d){N?later(d,ev):fire(ev,d)},\n"
    "_b:function(ev,v){var a=l[ev];if(!a||!a.length)return false;later(v(),ev);return true}})});\n"
    "Object.defineProperty(w,'bezel',{value:F({version:'0.1.0',invoke:invoke,on:on,\n"
    "window:F({label:w.__bezelWindow||'main',setTitle:function(t){return invoke('bezel.window.setTitle',{title:String(t)})}}),\n"
    "clipboard:F({read:function(){return invoke('bezel.clipboard.read')},\n"
    "write:function(t){return invoke('bezel.clipboard.write',{text:String(t)})}}),\n"
    "dialog:F({openFile:function(o){return invoke('bezel.dialog.openFile',o||{})},\n"
    "saveFile:function(o){return invoke('bezel.dialog.saveFile',o||{})}})})});\n"
    "})(window);\n";
/* END runtime/bezel.js */

/* Injected only in headless/devtools mode: forwards console.error/warn and
 * uncaught errors to stderr so an agent can see why a page misbehaves. */
static const char bezel__diag_js[] =
    "(function(){var b=window.bezel;if(!b)return;"
    "function s(l,a){try{b.invoke('bezel.log',{level:l,message:"
    "Array.prototype.map.call(a,function(x){return x instanceof Error?"
    "(x.stack||String(x)):typeof x==='object'?JSON.stringify(x):String(x)})"
    ".join(' ')}).catch(function(){})}catch(e){}}"
    "['error','warn'].forEach(function(l){var o=console[l];"
    "console[l]=function(){s(l,arguments);return o.apply(console,arguments)}});"
    "addEventListener('error',function(e){s('uncaught',[e.message+' ('+"
    "(e.filename||'')+':'+e.lineno+')'])});"
    "addEventListener('unhandledrejection',function(e){"
    "s('unhandledrejection',[e.reason])})})();";

typedef struct BezelAsset {
    char *path;           /* normalized, starts with '/' */
    const uint8_t *bytes; /* borrowed */
    size_t len;
    char *mime;           /* full Content-Type value */
    int is_html;
} BezelAsset;

static struct {
    BezelAsset *slots; /* open addressing, power-of-two capacity */
    size_t cap, count;
    BezelIpcHandler handler;
    void *handler_ctx;
    BezelStartHandler start;
    void *start_ctx;
    uint32_t caps;
    char *csp; /* NULL means the default */
    char origin[112]; /* "" means bezel://app */
    char csp_default[256];
    char entry_default[128];
    int headless;
    int diag;
    int mirror;
    const char *prelude; /* mirror: runs before the startup eval; borrowed */
    char *eval_out; /* mirror: the startup eval result */
    char entry_origin[256]; /* extra trusted origin, or "" */
    /* Linux/Windows headless eval: result arrives over the bridge. */
    void (*eval_sink)(int ok, const char *text);
    char eval_token[40];
    /* the IPC call being handled, and the window it came from */
    const char *from; /* NULL means "main" */
    uint32_t serial;  /* that window's serial; 0 means 1 */
    uint64_t call;    /* page call id, 0 when no reply is wanted */
    int deferred;
    struct {
        char pattern[64];
        uint32_t caps;
    } wincaps[32];
    int nwincaps;
    /* runs JavaScript in one window; set by the backend in bezel_run */
    int (*eval_window)(uint32_t serial, const char *js);
    /* Hands a large value or raw bytes to one window: `head` is a script call
     * up to its last argument, which is a function that gets the value. It is
     * called only if the page still wants the value, and the script is true
     * then. Returns 0 when taken (and copied). NULL where the backend cannot. */
    int (*send_data)(uint32_t serial, const char *head, const void *data,
                     size_t len, int bytes);
    /* A page that could not fetch such a value asks for it here: the reply. */
    char *(*take_data)(uint32_t serial, const char *payload);
} bezel__g;

/* ---- small helpers ----------------------------------------------------- */

BEZEL__INTERNAL char *bezel__strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

BEZEL__INTERNAL const char *bezel__origin(void);
BEZEL__INTERNAL int bezel__json_valid(const char *s);

typedef struct BezelBuf {
    char *p;
    size_t n, cap;
    int oom;
} BezelBuf;

BEZEL__INTERNAL void bezel__buf_put(BezelBuf *b, const char *s, size_t n)
{
    if (b->oom) return;
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap * 2 : 256;
        char *q;
        while (c < b->n + n + 1) c *= 2;
        q = (char *)realloc(b->p, c);
        if (!q) {
            b->oom = 1;
            return;
        }
        b->p = q;
        b->cap = c;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

BEZEL__INTERNAL void bezel__buf_str(BezelBuf *b, const char *s)
{
    bezel__buf_put(b, s, strlen(s));
}

/* Appends `s` as a quoted JSON string. */
BEZEL__INTERNAL void bezel__buf_json_str(BezelBuf *b, const char *s)
{
    const unsigned char *u = (const unsigned char *)s;
    char esc[8];
    bezel__buf_put(b, "\"", 1);
    for (; *u; u++) {
        if (*u == '"' || *u == '\\') {
            esc[0] = '\\';
            esc[1] = (char)*u;
            bezel__buf_put(b, esc, 2);
        } else if (*u < 0x20) {
            snprintf(esc, sizeof esc, "\\u%04x", (unsigned)*u);
            bezel__buf_put(b, esc, 6);
        } else {
            bezel__buf_put(b, (const char *)u, 1);
        }
    }
    bezel__buf_put(b, "\"", 1);
}

BEZEL__INTERNAL char *bezel__buf_take(BezelBuf *b)
{
    if (b->oom) {
        free(b->p);
        return NULL;
    }
    return b->p ? b->p : bezel__strdup("");
}

BEZEL__INTERNAL char *bezel__json_quote(const char *s)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    bezel__buf_json_str(&b, s);
    return bezel__buf_take(&b);
}

/* ---- path normalization and the asset table ---------------------------- */

BEZEL__INTERNAL int bezel__hex(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Writes the canonical "/a/b.ext" form of `in` to `out`. With url_mode the
 * input is a URL path: it ends at '?' or '#' and is percent-decoded once.
 * Rejects (returns -1): any ".." segment, backslashes, control bytes, bad
 * percent escapes, an encoded '/' and over-long paths. A directory path gets
 * "index.html" appended. */
BEZEL__INTERNAL int bezel__normalize_path(const char *in, int url_mode,
                                          char *out, size_t cap)
{
    size_t len = 0, i, t = 0, o = 0;
    char tmp[BEZEL__PATH_MAX];
    int dir;

    while (in[len] && !(url_mode && (in[len] == '?' || in[len] == '#'))) len++;
    if (len >= sizeof tmp) return -1;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)in[i];
        if (url_mode && c == '%') {
            int hi, lo;
            if (len - i < 3) return -1;
            hi = bezel__hex((unsigned char)in[i + 1]);
            lo = bezel__hex((unsigned char)in[i + 2]);
            if (hi < 0 || lo < 0) return -1;
            c = (unsigned char)((hi << 4) | lo);
            i += 2;
            if (c == '/') return -1;
        }
        if (c < 0x20 || c == 0x7f || c == '\\') return -1;
        tmp[t++] = (char)c;
    }
    dir = (t == 0 || tmp[t - 1] == '/');
    for (i = 0; i < t;) {
        size_t s, sl;
        while (i < t && tmp[i] == '/') i++;
        s = i;
        while (i < t && tmp[i] != '/') i++;
        sl = i - s;
        if (sl == 0) break;
        if (sl == 1 && tmp[s] == '.') {
            if (i == t) dir = 1;
            continue;
        }
        if (sl == 2 && tmp[s] == '.' && tmp[s + 1] == '.') return -1;
        if (o + sl + 2 > cap) return -1;
        out[o++] = '/';
        memcpy(out + o, tmp + s, sl);
        o += sl;
    }
    if (dir || o == 0) {
        static const char idx[] = "/index.html";
        if (o + sizeof idx > cap) return -1;
        memcpy(out + o, idx, sizeof idx - 1);
        o += sizeof idx - 1;
    }
    out[o] = 0;
    return 0;
}

BEZEL__INTERNAL const char *bezel__mime_for(const char *path)
{
    static const char *const map[][2] = {
        { "html", "text/html" },        { "htm", "text/html" },
        { "js", "text/javascript" },    { "mjs", "text/javascript" },
        { "css", "text/css" },          { "json", "application/json" },
        { "map", "application/json" },  { "svg", "image/svg+xml" },
        { "png", "image/png" },         { "jpg", "image/jpeg" },
        { "jpeg", "image/jpeg" },       { "gif", "image/gif" },
        { "webp", "image/webp" },       { "avif", "image/avif" },
        { "ico", "image/x-icon" },      { "wasm", "application/wasm" },
        { "txt", "text/plain" },        { "xml", "application/xml" },
        { "woff", "font/woff" },        { "woff2", "font/woff2" },
        { "ttf", "font/ttf" },          { "otf", "font/otf" },
        { "mp3", "audio/mpeg" },        { "wav", "audio/wav" },
        { "ogg", "audio/ogg" },         { "mp4", "video/mp4" },
        { "webm", "video/webm" },       { "pdf", "application/pdf" },
        { "m4a", "audio/mp4" },         { "m4v", "video/mp4" },
        { "mov", "video/quicktime" },   { "aac", "audio/aac" },
        { "flac", "audio/flac" },       { "opus", "audio/ogg" },
        { "cjs", "text/javascript" },   { "xhtml", "application/xhtml+xml" },
        { "vtt", "text/vtt" },          { "csv", "text/csv" },
        { "md", "text/markdown" },      { "apng", "image/apng" },
        { "bmp", "image/bmp" },         { "webmanifest", "application/manifest+json" },
        { "glb", "model/gltf-binary" }, { "gltf", "model/gltf+json" },
    };
    const char *dot = strrchr(path, '.');
    size_t i, j;
    char ext[16];
    if (!dot || strchr(dot, '/') || strlen(dot + 1) >= sizeof ext)
        return "application/octet-stream";
    for (j = 0; dot[1 + j]; j++) {
        char c = dot[1 + j];
        ext[j] = (char)((c >= 'A' && c <= 'Z') ? c + 32 : c);
    }
    ext[j] = 0;
    for (i = 0; i < sizeof map / sizeof map[0]; i++)
        if (!strcmp(ext, map[i][0])) return map[i][1];
    return "application/octet-stream";
}

BEZEL__INTERNAL size_t bezel__hash(const char *s)
{
    uint64_t h = 1469598103934665603ull;
    for (; *s; s++) {
        h ^= (unsigned char)*s;
        h *= 1099511628211ull;
    }
    return (size_t)(h ^ (h >> 32));
}

BEZEL__INTERNAL BezelAsset *bezel__slot(BezelAsset *slots, size_t cap,
                                        const char *path)
{
    size_t i = bezel__hash(path) & (cap - 1);
    while (slots[i].path && strcmp(slots[i].path, path)) i = (i + 1) & (cap - 1);
    return &slots[i];
}

BEZEL__INTERNAL const BezelAsset *bezel__find_asset(const char *norm)
{
    BezelAsset *a;
    if (!bezel__g.cap) return NULL;
    a = bezel__slot(bezel__g.slots, bezel__g.cap, norm);
    return a->path ? a : NULL;
}

/* ---- the address of the app's pages ------------------------------------ */

BEZEL__INTERNAL const char *bezel__origin(void)
{
    return bezel__g.origin[0] ? bezel__g.origin : BEZEL__ORIGIN_DEFAULT;
}

/* Stores "scheme://host": lower case, no port, no path, and not a scheme that
 * a browser handles itself. Returns 0 or -1. */
BEZEL__INTERNAL int bezel__set_origin(const char *origin)
{
    static const char *const taken[] = { "http", "https", "file", "ftp", "ws",
        "wss", "data", "blob", "about", "javascript", "mailto", "tel" };
    const char *p = origin, *host;
    size_t n, i;
    if (!origin) {
        bezel__g.origin[0] = 0;
        return 0;
    }
    if (!(*p >= 'a' && *p <= 'z')) return -1;
    while ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '+' ||
           *p == '.' || *p == '-')
        p++;
    n = (size_t)(p - origin);
    if (n > 31 || strncmp(p, "://", 3)) return -1;
    for (i = 0; i < sizeof taken / sizeof taken[0]; i++)
        if (strlen(taken[i]) == n && !memcmp(taken[i], origin, n)) return -1;
    for (host = p = p + 3; (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
         (p != host && (*p == '.' || *p == '-'));)
        p++;
    if (*p || p == host || p - host > 63) return -1;
    memcpy(bezel__g.origin, origin, (size_t)(p - origin) + 1);
    return 0;
}

/* Maps a full URL to an asset. Returns an HTTP status: 200 with *out set,
 * 400 for a rejected path, 404 for a wrong host or an unknown path. */
BEZEL__INTERNAL int bezel__resolve_url(const char *url, const BezelAsset **out)
{
    const char *base = bezel__origin();
    char norm[BEZEL__PATH_MAX];
    const char *path;
    *out = NULL;
    if (!url || strncmp(url, base, strlen(base))) return 404;
    path = url + strlen(base);
    if (*path && *path != '/' && *path != '?' && *path != '#') return 404;
    if (bezel__normalize_path(path, 1, norm, sizeof norm)) return 400;
    *out = bezel__find_asset(norm);
    return *out ? 200 : 404;
}

/* Parses a single "bytes=a-b" range. Returns 1 and the inclusive bounds when
 * it is satisfiable, else 0 (serve the whole body). */
BEZEL__INTERNAL int bezel__parse_range(const char *hdr, size_t total,
                                       size_t *first, size_t *last)
{
    unsigned long long a = 0, b = 0;
    int have_a = 0, have_b = 0;
    const char *p = hdr;
    if (!p || strncmp(p, "bytes=", 6) || !total) return 0;
    p += 6;
    for (; *p >= '0' && *p <= '9'; p++, have_a = 1) {
        if (a > (~0ull - 9) / 10) return 0;
        a = a * 10 + (unsigned)(*p - '0');
    }
    if (*p++ != '-') return 0;
    for (; *p >= '0' && *p <= '9'; p++, have_b = 1) {
        if (b > (~0ull - 9) / 10) return 0;
        b = b * 10 + (unsigned)(*p - '0');
    }
    if (*p) return 0; /* multi-range or junk */
    if (have_a) {
        if (a >= total) return 0;
        if (!have_b || b >= total) b = total - 1;
        if (b < a) return 0;
    } else {
        if (!have_b || b == 0) return 0;
        if (b > total) b = total;
        a = total - b;
        b = total - 1;
    }
    *first = (size_t)a;
    *last = (size_t)b;
    return 1;
}

BEZEL__INTERNAL const char *bezel__csp(void)
{
    const char *origin = bezel__origin();
    if (bezel__g.csp) return bezel__g.csp;
    snprintf(bezel__g.csp_default, sizeof bezel__g.csp_default,
             "default-src 'self' %.*s: data: blob: 'unsafe-inline' "
             "'wasm-unsafe-eval'; object-src 'none'; base-uri 'self'",
             (int)strcspn(origin, ":"), origin);
    return bezel__g.csp_default;
}

/* ---- trusted origins --------------------------------------------------- */

BEZEL__INTERNAL int bezel__has_origin(const char *url, const char *origin)
{
    size_t n = strlen(origin);
    char c;
    if (strncmp(url, origin, n)) return 0;
    c = url[n];
    return c == 0 || c == '/' || c == '?' || c == '#';
}

BEZEL__INTERNAL int bezel__origin_trusted(const char *url)
{
    if (!url) return 0;
    if (bezel__has_origin(url, bezel__origin())) return 1;
    return bezel__g.entry_origin[0] &&
           bezel__has_origin(url, bezel__g.entry_origin);
}

/* Resolves the entry URL and records its origin as trusted when it is not
 * the app's own (for example a local dev server chosen by native code). */
BEZEL__INTERNAL const char *bezel__set_entry(const char *entry_url)
{
    const char *p;
    size_t n;
    bezel__g.entry_origin[0] = 0;
    if (!entry_url || !*entry_url) {
        snprintf(bezel__g.entry_default, sizeof bezel__g.entry_default,
                 "%s/index.html", bezel__origin());
        return bezel__g.entry_default;
    }
    if (bezel__has_origin(entry_url, bezel__origin())) return entry_url;
    p = strstr(entry_url, "://");
    if (!p) return entry_url;
    p += 3;
    while (*p && *p != '/' && *p != '?' && *p != '#') p++;
    n = (size_t)(p - entry_url);
    if (n < sizeof bezel__g.entry_origin) {
        memcpy(bezel__g.entry_origin, entry_url, n);
        bezel__g.entry_origin[n] = 0;
    }
    return entry_url;
}

/* ---- the page's background, before there is a page --------------------- */

/* A window that opens before its page has been drawn must already have the
 * page's colour, or the user sees a flash. This reads the colour from the
 * embedded HTML and CSS, not from what a script may do later. A rule it cannot
 * judge (an unknown media query, html.dark, @layer, @import, an image, a colour
 * format it does not know) means "unknown", and the backend then waits for the
 * page. <meta name="bezel-background" content="#rrggbb">,
 * with an optional media="(prefers-color-scheme: dark)", overrides the CSS. */

typedef struct BezelSpan {
    const char *p, *end;
} BezelSpan;

typedef struct BezelCss {
    const char *css;       /* every style sheet in order, comments removed */
    char *cls[2], *id[2], *style[2]; /* attributes of <html> and <body> */
    int dark;
    /* one lookup: a custom property, or the background when var is NULL */
    const char *var;
    BezelSpan val[2];
    long rank[2];          /* -1 until a rule matches */
    int maybe;             /* a rule that might apply sets it */
    int lookups;           /* so far; var() can nest without end */
} BezelCss;

BEZEL__INTERNAL int bezel__lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

BEZEL__INTERNAL int bezel__space(int c)
{
    return c == ' ' || (c >= '\t' && c <= '\r');
}

BEZEL__INTERNAL int bezel__ident(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || (c & 0x80);
}

BEZEL__INTERNAL BezelSpan bezel__trim(const char *p, const char *end)
{
    BezelSpan s;
    while (p < end && bezel__space(*p)) p++;
    while (end > p && bezel__space(end[-1])) end--;
    s.p = p;
    s.end = end;
    return s;
}

/* Case-insensitive: does [p, end) start with the lower-case `word`? */
BEZEL__INTERNAL int bezel__starts(const char *p, const char *end,
                                  const char *word)
{
    for (; *word; p++, word++)
        if (p >= end || bezel__lower(*p) != *word) return 0;
    return 1;
}

BEZEL__INTERNAL int bezel__is(BezelSpan s, const char *word)
{
    return (size_t)(s.end - s.p) == strlen(word) &&
           bezel__starts(s.p, s.end, word);
}

BEZEL__INTERNAL const char *bezel__find(const char *p, const char *end,
                                        const char *word)
{
    for (; p < end; p++)
        if (bezel__starts(p, end, word)) return p;
    return NULL;
}

/* One past the character, string or bracketed group at p. */
BEZEL__INTERNAL const char *bezel__css_skip(const char *p, const char *end)
{
    int depth = 0;
    do {
        char c = *p++;
        if (c == '\\') {
            if (p < end) p++;
        } else if (c == '"' || c == '\'') {
            while (p < end && *p != c) p += *p == '\\' && end - p > 1 ? 2 : 1;
            if (p < end) p++;
        } else if (c == '(' || c == '[' || c == '{') {
            depth++;
        } else if ((c == ')' || c == ']' || c == '}') && depth) {
            depth--;
        }
    } while (depth && p < end);
    return p;
}

/* First of the characters in `stop` outside strings and brackets, or end. */
BEZEL__INTERNAL const char *bezel__css_until(const char *p, const char *end,
                                             const char *stop)
{
    while (p < end && !strchr(stop, *p)) p = bezel__css_skip(p, end);
    return p < end ? p : end;
}

/* 1 the media query holds, 0 it does not, -1 not known here. */
BEZEL__INTERNAL int bezel__css_media(BezelSpan q, int dark)
{
    char text[64];
    const char *t = text;
    size_t n = 0;
    for (; q.p < q.end; q.p++) {
        if (bezel__space(*q.p)) continue;
        if (n + 1 >= sizeof text) return -1;
        text[n++] = (char)bezel__lower(*q.p);
    }
    text[n] = 0;
    if (!strncmp(t, "only", 4)) t += 4;
    if (!strncmp(t, "screenand", 9)) t += 9;
    if (!*t || !strcmp(t, "all") || !strcmp(t, "screen")) return 1;
    if (!strcmp(t, "print")) return 0;
    if (!strcmp(t, "(prefers-color-scheme:dark)")) return dark;
    if (!strcmp(t, "(prefers-color-scheme:light)")) return !dark;
    return -1;
}

BEZEL__INTERNAL int bezel__has_word(const char *list, const char *word,
                                    size_t n)
{
    while (list && *list) {
        size_t len = 0;
        while (bezel__space(*list)) list++;
        while (list[len] && !bezel__space(list[len])) len++;
        if (len == n && n && !memcmp(list, word, n)) return 1;
        list += len;
    }
    return 0;
}

/* Does this selector reach <html> (bit 0) or <body> (bit 1)? Sets *rank to its
 * specificity, or to -1 when that depends on something not known here. */
BEZEL__INTERNAL int bezel__css_target(const BezelCss *c, BezelSpan s,
                                      long *rank)
{
    const char *p = s.p, *last = s.p, *q;
    int who = 3, named = 0, sure = 1, el, own[2] = { 1, 1 };
    long ids = 0, classes = 0, tags = 0;

    if (s.p == s.end) return 0;
    while (p < s.end) { /* the part after the last combinator */
        if (bezel__space(*p) || *p == '>' || *p == '+' || *p == '~')
            last = p + 1;
        p = bezel__css_skip(p, s.end);
    }
    p = last;
    if (p < s.end && *p == '*') {
        p++;
        named = 1;
    } else if (p < s.end && bezel__ident(*p)) {
        BezelSpan tag;
        for (q = p; q < s.end && bezel__ident(*q); q++) {}
        tag.p = p;
        tag.end = q;
        who = bezel__is(tag, "html") ? 1 : bezel__is(tag, "body") ? 2 : 0;
        if (!who) return 0;
        named = 1;
        tags++;
        p = q;
    }
    while (p < s.end) {
        char kind = *p;
        q = bezel__css_skip(p, s.end);
        if (kind == '.' || kind == '#') {
            for (q = p + 1; q < s.end && (bezel__ident(*q) || *q == '\\');)
                q += *q == '\\' && s.end - q > 1 ? 2 : 1;
            for (el = 0; el < 2; el++)
                own[el] &= bezel__has_word(kind == '.' ? c->cls[el] : c->id[el],
                                           p + 1, (size_t)(q - p - 1));
            if (kind == '.') classes++;
            else ids++;
        } else if (kind == ':') {
            if (s.end - p > 1 && p[1] == ':') return 0; /* ::before */
            for (q = p + 1; q < s.end && bezel__ident(*q); q++) {}
            if (q - p == 5 && bezel__starts(p, s.end, ":root")) {
                who &= 1;
                named = 1;
                classes++;
            } else {
                BezelSpan all;
                all.p = p;
                all.end = s.end;
                if (!named && !bezel__find(all.p, all.end, "html") &&
                    !bezel__find(all.p, all.end, "body") &&
                    !bezel__find(all.p, all.end, ":root"))
                    return 0;
                named = 1;
                sure = 0;
                q = s.end;
            }
        } else {
            sure = 0; /* [data-theme=dark] and anything new */
        }
        p = q;
    }
    if (!(own[0] && own[1])) {
        int hit = (own[0] ? 1 : 0) | (own[1] ? 2 : 0);
        if (hit & who) who &= hit;
        else if (named || c->var) sure = 0; /* html.dark, or .dark { --bg } */
        else return 0;
    }
    if (last != s.p) { /* only "html body" is certain */
        BezelSpan up = bezel__trim(s.p, last - 1);
        if (!named) return 0;
        if (bezel__is(up, "html") || bezel__is(up, ":root")) tags++;
        else sure = 0;
    }
    if (!named && !sure && !c->var) return 0;
    *rank = sure ? (ids << 16) + (classes << 8) + tags : -1;
    return who;
}

/* Applies the declarations in [p, end) to the elements in `who`. */
BEZEL__INTERNAL void bezel__css_block(BezelCss *c, const char *p,
                                      const char *end, int who, long rank)
{
    while (p < end) {
        const char *stop = bezel__css_until(p, end, ";{");
        const char *colon;
        BezelSpan name, val;
        int el, hit;
        if (stop < end && *stop == '{') { /* a nested rule */
            const char *close = bezel__css_skip(stop, end);
            if (bezel__find(stop, close, c->var ? c->var : "background"))
                c->maybe = 1;
            p = close;
            continue;
        }
        colon = bezel__css_until(p, stop, ":");
        name = bezel__trim(p, colon);
        val = bezel__trim(colon < stop ? colon + 1 : stop, stop);
        p = stop < end ? stop + 1 : end;
        if (val.p == val.end) continue;
        if (!c->var && bezel__is(name, "background-image") &&
            !bezel__is(val, "none"))
            c->maybe = 1;
        /* Custom properties are case-sensitive; keep to one spelling. */
        hit = c->var ? bezel__is(name, c->var)
                     : bezel__is(name, "background") ||
                           bezel__is(name, "background-color");
        if (!hit) continue;
        if (rank < 0) {
            c->maybe = 1;
            continue;
        }
        if (val.end - val.p > 10 && bezel__starts(val.end - 10, val.end,
                                                  "!important")) {
            val = bezel__trim(val.p, val.end - 10);
            rank |= 1L << 28;
        }
        for (el = 0; el < 2; el++)
            if ((who & (1 << el)) && rank >= c->rank[el]) {
                c->rank[el] = rank;
                c->val[el] = val;
            }
        rank &= ~(1L << 28);
    }
}

/* `sure` is 0 inside a condition that cannot be judged here. */
BEZEL__INTERNAL void bezel__css_walk(BezelCss *c, const char *p,
                                     const char *end, int sure, int depth)
{
    while (p < end) {
        const char *open, *close, *inner_end;
        while (p < end && (bezel__space(*p) || *p == ';' || *p == '}')) p++;
        if (p >= end) return;
        open = bezel__css_until(p, end, "{;");
        if (open >= end || *open == ';') { /* @import, @layer a, b; */
            if (bezel__starts(p, end, "@import")) c->maybe = 1;
            p = open < end ? open + 1 : end;
            continue;
        }
        close = bezel__css_skip(open, end);
        inner_end = close > open + 1 && close[-1] == '}' ? close - 1 : close;
        if (*p == '@') {
            int on = -2; /* skip: @font-face, @keyframes, @page ... */
            if (bezel__starts(p, open, "@media"))
                on = bezel__css_media(bezel__trim(p + 6, open), c->dark);
            else if (bezel__starts(p, open, "@layer") ||
                     bezel__starts(p, open, "@supports") ||
                     bezel__starts(p, open, "@container") ||
                     bezel__starts(p, open, "@scope"))
                on = -1;
            if (on == 1 || on == -1) {
                if (depth > 8) c->maybe = 1;
                else bezel__css_walk(c, open + 1, inner_end, sure && on == 1,
                                     depth + 1);
            }
        } else {
            while (p < open) {
                const char *comma = bezel__css_until(p, open, ",");
                long rank = 0;
                int who = bezel__css_target(c, bezel__trim(p, comma), &rank);
                if (who)
                    bezel__css_block(c, open + 1, inner_end, who,
                                     sure ? rank : -1);
                p = comma + 1;
            }
        }
        p = close;
    }
}

/* Looks up `var` (or the background) for both elements. */
BEZEL__INTERNAL void bezel__css_query(BezelCss *c, const char *var)
{
    int el;
    c->var = var;
    c->maybe = 0;
    for (el = 0; el < 2; el++) {
        c->rank[el] = -1;
        c->val[el].p = c->val[el].end = NULL;
    }
    bezel__css_walk(c, c->css, c->css + strlen(c->css), 1, 0);
    for (el = 0; el < 2; el++)
        if (c->style[el])
            bezel__css_block(c, c->style[el], c->style[el] + strlen(c->style[el]),
                             1 << el, 1L << 27);
}

/* Copies a value with every var() replaced. Returns 0, or -1 if unknown. */
BEZEL__INTERNAL int bezel__css_expand(BezelCss *c, BezelSpan v, int el,
                                      BezelBuf *out, int depth)
{
    if (depth > 8) return -1;
    while (v.p < v.end) {
        char name[128];
        BezelSpan arg, got;
        const char *close, *comma;
        size_t n;
        if (!bezel__starts(v.p, v.end, "var(")) {
            bezel__buf_put(out, v.p++, 1);
            continue;
        }
        close = bezel__css_skip(v.p + 3, v.end);
        comma = bezel__css_until(v.p + 4, close - 1, ",");
        arg = bezel__trim(v.p + 4, comma);
        n = (size_t)(arg.end - arg.p);
        if (n < 3 || n >= sizeof name) return -1;
        memcpy(name, arg.p, n);
        name[n] = 0;
        for (n = 0; name[n]; n++)
            if (name[n] != bezel__lower(name[n])) return -1;
        if (++c->lookups > 32) return -1;
        bezel__css_query(c, name);
        if (c->maybe) return -1;
        got = c->rank[el] >= 0 ? c->val[el] : c->val[0]; /* inherited */
        if (!got.p) { /* the fallback */
            if (comma >= close - 1) return -1;
            got = bezel__trim(comma + 1, close - 1);
        }
        if (bezel__css_expand(c, got, el, out, depth + 1)) return -1;
        v.p = close;
    }
    return 0;
}

/* 1 a solid colour, 0 see-through, -1 anything else. */
BEZEL__INTERNAL int bezel__css_color(const char *text, unsigned char rgb[3])
{
    BezelSpan s = bezel__trim(text, text + strlen(text));
    double num[4] = { 0, 0, 0, 1 };
    int n = 0, i;
    if (s.p < s.end && *s.p == '#') {
        int hex[8], len = (int)(s.end - s.p) - 1;
        if (len != 3 && len != 4 && len != 6 && len != 8) return -1;
        for (i = 0; i < len; i++)
            if ((hex[i] = bezel__hex((unsigned char)s.p[1 + i])) < 0) return -1;
        for (i = 0; i < 3; i++)
            rgb[i] = (unsigned char)(len < 6 ? hex[i] * 17
                                             : hex[2 * i] * 16 + hex[2 * i + 1]);
        if (len == 4) return hex[3] == 15 ? 1 : hex[3] ? -1 : 0;
        if (len == 8) {
            i = hex[6] * 16 + hex[7];
            return i == 255 ? 1 : i ? -1 : 0;
        }
        return 1;
    }
    if (bezel__is(s, "transparent") || bezel__is(s, "none")) return 0;
    if (bezel__is(s, "white") || bezel__is(s, "black")) {
        memset(rgb, bezel__is(s, "white") ? 255 : 0, 3);
        return 1;
    }
    if (bezel__starts(s.p, s.end, "rgb(")) s.p += 4;
    else if (bezel__starts(s.p, s.end, "rgba(")) s.p += 5;
    else return -1;
    while (s.p < s.end && *s.p != ')') {
        double v = 0, unit = 1;
        int digits = 0;
        if (bezel__space(*s.p) || *s.p == ',' || *s.p == '/') {
            s.p++;
            continue;
        }
        for (; s.p < s.end && *s.p >= '0' && *s.p <= '9' && digits < 9;
             s.p++, digits++)
            v = v * 10 + (*s.p - '0');
        if (s.p < s.end && *s.p == '.')
            for (s.p++; s.p < s.end && *s.p >= '0' && *s.p <= '9';
                 s.p++, digits++)
                v += (*s.p - '0') * (unit /= 10);
        if (!digits || n > 3) return -1;
        if (s.p < s.end && *s.p == '%') {
            if (n < 3) return -1;
            v /= 100;
            s.p++;
        }
        num[n++] = v;
    }
    if (n < 3 || s.end - s.p != 1) return -1;
    if (num[3] < 1) return num[3] > 0 ? -1 : 0;
    for (i = 0; i < 3; i++)
        rgb[i] = (unsigned char)(num[i] > 255 ? 255 : num[i] + 0.5);
    return 1;
}

/* A tag's attribute value, malloc'd, or NULL. */
BEZEL__INTERNAL char *bezel__attr(const char *p, const char *end,
                                  const char *want)
{
    while (p < end) {
        BezelSpan name, val;
        char *copy;
        while (p < end && (bezel__space(*p) || *p == '/')) p++;
        name.p = p;
        while (p < end && !bezel__space(*p) && *p != '=' && *p != '/') p++;
        name.end = p;
        while (p < end && bezel__space(*p)) p++;
        val.p = val.end = p;
        if (p < end && *p == '=') {
            for (p++; p < end && bezel__space(*p);) p++;
            if (p < end && (*p == '"' || *p == '\'')) {
                char quote = *p++;
                val.p = p;
                while (p < end && *p != quote) p++;
                val.end = p;
                if (p < end) p++;
            } else {
                val.p = p;
                while (p < end && !bezel__space(*p)) p++;
                val.end = p;
            }
        } else if (name.p == name.end) {
            p++;
        }
        if (!bezel__is(name, want)) continue;
        copy = (char *)malloc((size_t)(val.end - val.p) + 1);
        if (!copy) return NULL;
        memcpy(copy, val.p, (size_t)(val.end - val.p));
        copy[val.end - val.p] = 0;
        return copy;
    }
    return NULL;
}

/* Appends a style sheet without its comments, inside its media query. */
BEZEL__INTERNAL void bezel__css_add(BezelBuf *b, const char *p,
                                    const char *end, const char *media)
{
    if (media) {
        bezel__buf_str(b, "@media ");
        bezel__buf_str(b, media);
        bezel__buf_str(b, "{");
    }
    while (p < end) {
        const char *q = p;
        while (q < end && !(end - q > 1 && q[0] == '/' && q[1] == '*')) q++;
        bezel__buf_put(b, p, (size_t)(q - p));
        if (q >= end) break;
        bezel__buf_put(b, " ", 1);
        for (q += 2; q < end && !(end - q > 1 && q[0] == '*' && q[1] == '/');)
            q++;
        p = end - q > 1 ? q + 2 : end;
    }
    bezel__buf_str(b, media ? "}\n" : "\n");
}

/* The sheet a <link> names. Returns 0, or -1 if this cannot tell. */
BEZEL__INTERNAL int bezel__css_link(BezelBuf *b, const char *entry,
                                    const char *href, const char *media)
{
    const BezelAsset *a = NULL;
    BezelBuf url = { NULL, 0, 0, 0 };
    char *full;
    int status;
    const char *origin = bezel__origin();
    if (!bezel__has_origin(href, origin)) {
        size_t n = strcspn(href, ":/?#");
        if (href[n] == ':' || !strncmp(href, "//", 2)) return -1;
        if (*href == '/') {
            bezel__buf_str(&url, origin);
        } else {
            for (n = strcspn(entry, "?#"); n && entry[n - 1] != '/';) n--;
            if (n <= strlen(origin)) {
                bezel__buf_str(&url, origin);
                bezel__buf_str(&url, "/");
            } else
                bezel__buf_put(&url, entry, n);
        }
    }
    bezel__buf_str(&url, href);
    full = bezel__buf_take(&url);
    status = full ? bezel__resolve_url(full, &a) : 400;
    free(full);
    if (status == 200)
        bezel__css_add(b, (const char *)a->bytes,
                       (const char *)a->bytes + a->len, media);
    return status == 400 ? -1 : 0; /* a missing sheet changes nothing */
}

/* Fills rgb and returns 1 when the first page's background is certain. */
BEZEL__INTERNAL int bezel__page_background(const char *entry, int dark,
                                           unsigned char rgb[3])
{
    const BezelAsset *a;
    const char *p, *end;
    BezelBuf css = { NULL, 0, 0, 0 };
    BezelCss c;
    char *sheet = NULL;
    int el, known = -1;

    memset(&c, 0, sizeof c);
    c.dark = dark;
    if (bezel__resolve_url(entry, &a) != 200 || !a->is_html) return 0;
    p = (const char *)a->bytes;
    end = p + a->len;
    while (known < 0 && p < end) {
        const char *tag, *close;
        char *name = NULL, *text = NULL, *media = NULL;
        BezelSpan t;
        if (*p++ != '<') continue;
        if (bezel__starts(p, end, "!--")) {
            p = bezel__find(p + 3, end, "-->");
            if (!p) break;
            continue;
        }
        for (tag = p; p < end && bezel__ident(*p); p++) {}
        t.p = tag;
        t.end = p;
        for (close = p; close < end && *close != '>'; close++)
            if (*close == '"' || *close == '\'') {
                const char *q = (const char *)memchr(close + 1, *close,
                                                     (size_t)(end - close - 1));
                if (!q) { /* the tag never ends */
                    close = end;
                    break;
                }
                close = q;
            }
        media = bezel__attr(p, close, "media");
        if (bezel__is(t, "html") || bezel__is(t, "body")) {
            el = bezel__is(t, "body");
            if (!c.cls[el]) c.cls[el] = bezel__attr(p, close, "class");
            if (!c.id[el]) c.id[el] = bezel__attr(p, close, "id");
            if (!c.style[el]) c.style[el] = bezel__attr(p, close, "style");
        } else if (bezel__is(t, "base")) {
            known = 0;
        } else if (bezel__is(t, "meta")) {
            name = bezel__attr(p, close, "name");
            text = bezel__attr(p, close, "content");
            if (name && text && !strcmp(name, "bezel-background") &&
                (!media || bezel__css_media(
                               bezel__trim(media, media + strlen(media)),
                               dark) == 1)) {
                known = bezel__css_color(text, rgb) == 1;
                if (!known)
                    fprintf(stderr, "bezel: bezel-background must be a solid "
                                    "colour such as #15191f, not \"%s\"\n",
                            text);
            }
        } else if (bezel__is(t, "link")) {
            name = bezel__attr(p, close, "rel");
            text = bezel__attr(p, close, "href");
            if (name && text &&
                bezel__find(name, name + strlen(name), "stylesheet") &&
                (strcmp(name, "stylesheet") ||
                 bezel__css_link(&css, entry, text, media)))
                known = 0;
        } else if (bezel__is(t, "style") || bezel__is(t, "script") ||
                   bezel__is(t, "noscript") || bezel__is(t, "template")) {
            char stop[16] = "</";
            const char *body = close < end ? close + 1 : end, *q;
            size_t i;
            for (i = 0; i < (size_t)(t.end - t.p); i++)
                stop[2 + i] = (char)bezel__lower(t.p[i]);
            q = bezel__find(body, end, stop);
            if (!q) q = end;
            if (bezel__is(t, "style")) bezel__css_add(&css, body, q, media);
            close = q;
        }
        free(name);
        free(text);
        free(media);
        p = close;
    }
    sheet = bezel__buf_take(&css);
    if (known < 0 && sheet) {
        int kind[2];
        unsigned char col[2][3];
        BezelSpan val[2];
        c.css = sheet;
        bezel__css_query(&c, NULL);
        known = !c.maybe;
        val[0] = c.val[0];
        val[1] = c.val[1];
        for (el = 0; el < 2 && known; el++) {
            BezelBuf text = { NULL, 0, 0, 0 };
            char *flat;
            kind[el] = 0;
            if (!val[el].p) continue;
            known = !bezel__css_expand(&c, val[el], el, &text, 0);
            flat = bezel__buf_take(&text);
            kind[el] = flat ? bezel__css_color(flat, col[el]) : -1;
            free(flat);
            if (kind[el] < 0) known = 0;
        }
        /* The window takes the root's colour, or the body's when the root has
         * none. With two colours a short body shows both. */
        if (known) {
            known = kind[0] && kind[1] ? !memcmp(col[0], col[1], 3)
                                       : kind[0] || kind[1];
            if (known) memcpy(rgb, col[kind[0] ? 0 : 1], 3);
        }
    }
    free(sheet);
    for (el = 0; el < 2; el++) {
        free(c.cls[el]);
        free(c.id[el]);
        free(c.style[el]);
    }
    return known > 0;
}

/* ---- minimal JSON reader (validation and field access only) ------------ */

BEZEL__INTERNAL const char *bezel__json_ws(const char *p)
{
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

/* `p` points at the opening quote. Returns one past the closing quote. */
BEZEL__INTERNAL const char *bezel__json_skip_string(const char *p)
{
    for (p++;;) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20) return NULL; /* includes the terminator */
        if (c == '"') return p + 1;
        if (c != '\\') {
            p++;
            continue;
        }
        p++;
        if (*p == 'u') {
            int k;
            for (k = 1; k <= 4; k++)
                if (bezel__hex((unsigned char)p[k]) < 0) return NULL;
            p += 5;
        } else if (*p && strchr("\"\\/bfnrt", *p)) {
            p++;
        } else {
            return NULL;
        }
    }
}

BEZEL__INTERNAL const char *bezel__json_skip_value(const char *p, int depth)
{
    if (!p || depth > 128) return NULL;
    p = bezel__json_ws(p);
    if (*p == '"') return bezel__json_skip_string(p);
    if (*p == '{' || *p == '[') {
        char open = *p, close = (char)(open == '{' ? '}' : ']');
        p = bezel__json_ws(p + 1);
        if (*p == close) return p + 1;
        for (;;) {
            if (open == '{') {
                p = bezel__json_ws(p);
                if (*p != '"') return NULL;
                p = bezel__json_skip_string(p);
                if (!p) return NULL;
                p = bezel__json_ws(p);
                if (*p++ != ':') return NULL;
            }
            p = bezel__json_skip_value(p, depth + 1);
            if (!p) return NULL;
            p = bezel__json_ws(p);
            if (*p == close) return p + 1;
            if (*p++ != ',') return NULL;
        }
    }
    if (!strncmp(p, "true", 4)) return p + 4;
    if (!strncmp(p, "false", 5)) return p + 5;
    if (!strncmp(p, "null", 4)) return p + 4;
    if (*p == '-') p++;
    if (*p == '0') {
        p++;
    } else if (*p >= '1' && *p <= '9') {
        while (*p >= '0' && *p <= '9') p++;
    } else {
        return NULL;
    }
    if (*p == '.') {
        p++;
        if (!(*p >= '0' && *p <= '9')) return NULL;
        while (*p >= '0' && *p <= '9') p++;
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-') p++;
        if (!(*p >= '0' && *p <= '9')) return NULL;
        while (*p >= '0' && *p <= '9') p++;
    }
    return p;
}

BEZEL__INTERNAL int bezel__json_valid(const char *s)
{
    const char *e = s ? bezel__json_skip_value(s, 0) : NULL;
    return e && *bezel__json_ws(e) == 0;
}

/* Finds `key` in the top level of a JSON object that has already been
 * validated. Returns the start of its value and sets *end past it. */
BEZEL__INTERNAL const char *bezel__json_field(const char *obj, const char *key,
                                              const char **end)
{
    size_t klen = strlen(key);
    const char *p = bezel__json_ws(obj);
    if (*p != '{') return NULL;
    p = bezel__json_ws(p + 1);
    while (*p == '"') {
        const char *ks = p + 1, *ke, *v, *ve;
        p = bezel__json_skip_string(p);
        if (!p) return NULL;
        ke = p - 1;
        p = bezel__json_ws(p);
        if (*p != ':') return NULL;
        v = bezel__json_ws(p + 1);
        ve = bezel__json_skip_value(v, 0);
        if (!ve) return NULL;
        if ((size_t)(ke - ks) == klen && !memcmp(ks, key, klen)) {
            if (end) *end = ve;
            return v;
        }
        p = bezel__json_ws(ve);
        if (*p != ',') return NULL;
        p = bezel__json_ws(p + 1);
    }
    return NULL;
}

BEZEL__INTERNAL size_t bezel__utf8_put(char *o, unsigned cp)
{
    if (cp < 0x80) {
        o[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18));
    o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

BEZEL__INTERNAL unsigned bezel__hex4(const char *p)
{
    return (unsigned)((bezel__hex((unsigned char)p[0]) << 12) |
                      (bezel__hex((unsigned char)p[1]) << 8) |
                      (bezel__hex((unsigned char)p[2]) << 4) |
                      bezel__hex((unsigned char)p[3]));
}

/* Decodes a validated JSON string starting at its opening quote into
 * malloc'd UTF-8. Returns NULL for an embedded NUL or no memory. */
BEZEL__INTERNAL char *bezel__json_decode_string(const char *p)
{
    const char *end = bezel__json_skip_string(p);
    char *out, *o;
    if (!end) return NULL;
    out = o = (char *)malloc((size_t)(end - p) + 1); /* decoding never grows */
    if (!out) return NULL;
    for (p++; p < end - 1;) {
        unsigned cp;
        if (*p != '\\') {
            *o++ = *p++;
            continue;
        }
        p++;
        switch (*p++) {
        case 'b': *o++ = '\b'; break;
        case 'f': *o++ = '\f'; break;
        case 'n': *o++ = '\n'; break;
        case 'r': *o++ = '\r'; break;
        case 't': *o++ = '\t'; break;
        case 'u':
            cp = bezel__hex4(p);
            p += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && p[0] == '\\' && p[1] == 'u') {
                unsigned lo = bezel__hex4(p + 2);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    p += 6;
                }
            }
            if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD; /* lone surrogate */
            if (cp == 0) {
                free(out);
                return NULL;
            }
            o += bezel__utf8_put(o, cp);
            break;
        default: *o++ = p[-1]; break; /* \" \\ \/ */
        }
    }
    *o = 0;
    return out;
}

BEZEL__INTERNAL char *bezel__json_get_string(const char *obj, const char *key)
{
    const char *v = bezel__json_field(obj, key, NULL);
    return (v && *v == '"') ? bezel__json_decode_string(v) : NULL;
}

/* ---- public functions shared by every backend -------------------------- */

const char *bezel_version(void) { return BEZEL_VERSION; }
void *bezel_alloc(size_t size) { return malloc(size ? size : 1); }
void bezel_free(void *ptr) { free(ptr); }

int bezel_register_asset(const char *path, const uint8_t *bytes, size_t len,
                         const char *mime)
{
    char norm[BEZEL__PATH_MAX], type[160];
    char *path_copy, *mime_copy;
    BezelAsset *a;

    if (!path || (!bytes && len)) return -1;
    if (bezel__normalize_path(path, 0, norm, sizeof norm)) return -1;
    if (!mime || !*mime) mime = bezel__mime_for(norm);
    if (strlen(mime) > 120) return -1;
    if (!strstr(mime, "charset") &&
        (!strncmp(mime, "text/", 5) || strstr(mime, "json") ||
         strstr(mime, "javascript") || strstr(mime, "xml")))
        snprintf(type, sizeof type, "%s; charset=utf-8", mime);
    else
        snprintf(type, sizeof type, "%s", mime);

    if ((bezel__g.count + 1) * 10 > bezel__g.cap * 7) {
        size_t ncap = bezel__g.cap ? bezel__g.cap * 2 : 64, i;
        BezelAsset *ns = (BezelAsset *)calloc(ncap, sizeof *ns);
        if (!ns) return -1;
        for (i = 0; i < bezel__g.cap; i++)
            if (bezel__g.slots[i].path)
                *bezel__slot(ns, ncap, bezel__g.slots[i].path) =
                    bezel__g.slots[i];
        free(bezel__g.slots);
        bezel__g.slots = ns;
        bezel__g.cap = ncap;
    }
    mime_copy = bezel__strdup(type);
    if (!mime_copy) return -1;
    a = bezel__slot(bezel__g.slots, bezel__g.cap, norm);
    if (a->path) {
        free(a->mime);
    } else {
        path_copy = bezel__strdup(norm);
        if (!path_copy) {
            free(mime_copy);
            return -1;
        }
        a->path = path_copy;
        bezel__g.count++;
    }
    a->bytes = bytes;
    a->len = len;
    a->mime = mime_copy;
    a->is_html = !strncmp(type, "text/html", 9);
    return 0;
}

int bezel_set_csp(const char *csp)
{
    char *copy = NULL;
    if (csp && !(copy = bezel__strdup(csp))) return -1;
    free(bezel__g.csp);
    bezel__g.csp = copy;
    return 0;
}

void bezel_set_ipc_handler(BezelIpcHandler handler, void *ctx)
{
    bezel__g.handler = handler;
    bezel__g.handler_ctx = ctx;
}

void bezel_set_capabilities(uint32_t caps) { bezel__g.caps = caps; }

void bezel_set_start_handler(BezelStartHandler handler, void *ctx)
{
    bezel__g.start = handler;
    bezel__g.start_ctx = ctx;
}

/* Every backend calls this in bezel_run, before the main window. */
BEZEL__INTERNAL int bezel__start_app(void)
{
    return bezel__g.start ? bezel__g.start(bezel__g.start_ctx) : 0;
}

void bezel_set_mirror(const char *prelude_js)
{
    bezel__g.mirror = 1;
    bezel__g.prelude = prelude_js;
}

const char *bezel_mirror_result(void) { return bezel__g.eval_out; }

/* Every backend reports a successful startup eval through here. */
BEZEL__INTERNAL void bezel__eval_done(const char *json)
{
    if (bezel__g.mirror) {
        free(bezel__g.eval_out);
        bezel__g.eval_out = bezel__strdup(json);
        return;
    }
    fputs(json, stdout);
    fputc('\n', stdout);
    fflush(stdout);
}

/* An error reply is the message behind a 0x01 byte, which no JSON text can
 * start with. */
char *bezel_ipc_error(const char *message)
{
    size_t n;
    char *p;
    if (!message) message = "error";
    n = strlen(message);
    p = (char *)malloc(n + 2);
    if (!p) return NULL;
    p[0] = 1;
    memcpy(p + 1, message, n + 1);
    return p;
}

/* The same, behind 0x02: the value the Promise rejects with. */
char *bezel_ipc_error_json(const char *json)
{
    char *p;
    if (!bezel__json_valid(json))
        return bezel_ipc_error("the error value was not valid JSON");
    p = bezel_ipc_error(json);
    if (p) p[0] = 2;
    return p;
}

/* ---- IPC dispatch ------------------------------------------------------ */

BEZEL__INTERNAL int bezel__name_valid(const char *s)
{
    size_t n = 0;
    if (!s || !*s) return 0;
    for (; s[n]; n++) {
        unsigned char c = (unsigned char)s[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '.' || c == ':' ||
              c == '/' || c == '-'))
            return 0;
    }
    return n <= 128;
}

BEZEL__INTERNAL char *bezel__deny(const char *cap)
{
    char msg[160];
    snprintf(msg, sizeof msg,
             "capability denied: %s (grant it with bezel_set_capabilities)",
             cap);
    return bezel_ipc_error(msg);
}

BEZEL__INTERNAL char *bezel__reply_path(char *path)
{
    char *json;
    if (!path) return NULL; /* cancelled: resolves with null */
    json = bezel__json_quote(path);
    bezel_free(path);
    return json;
}

BEZEL__INTERNAL int bezel__label_valid(const char *s)
{
    size_t n = 0;
    if (!s || !*s) return 0;
    for (; s[n]; n++) {
        char c = s[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return 0;
    }
    return n < 64;
}

BEZEL__INTERNAL uint32_t bezel__caps_for(const char *label)
{
    uint32_t caps = 0;
    int i;
    if (!label || !strcmp(label, "main")) return bezel__g.caps;
    for (i = 0; i < bezel__g.nwincaps; i++) {
        const char *p = bezel__g.wincaps[i].pattern;
        size_t n = strlen(p);
        if (n && p[n - 1] == '*' ? !strncmp(label, p, n - 1) : !strcmp(label, p))
            caps = bezel__g.wincaps[i].caps;
    }
    return caps;
}

BEZEL__INTERNAL int bezel__json_true(const char *obj, const char *key)
{
    const char *v = bezel__json_field(obj, key, NULL);
    return v && !strncmp(v, "true", 4);
}

BEZEL__INTERNAL int bezel__json_nonempty_str(const char *obj, const char *key)
{
    const char *v = bezel__json_field(obj, key, NULL);
    return v && *v == '"' && v[1] != '"';
}

/* bezel.window.*, bezel.events.*, bezel.opener.* and bezel.app.* */
BEZEL__INTERNAL char *bezel__desktop(const char *sub, const char *payload,
                                     uint32_t caps)
{
    const char *self = bezel__g.from ? bezel__g.from : "main";
    char *res;
    if (!strncmp(sub, "window.", 7)) {
        const char *op = sub + 7;
        char *label = bezel__json_get_string(payload, "label");
        int global = !strcmp(op, "open") || !strcmp(op, "list");
        int other = label && strcmp(label, self);
        uint32_t need = global || other ? BEZEL_CAP_WINDOWS
                                        : BEZEL_CAP_WINDOW_CONTROL;
        if (!strcmp(op, "setTitle") && !other && (caps & BEZEL_CAP_WINDOW))
            need = BEZEL_CAP_WINDOW;
        if (!strcmp(op, "setCloseGuard"))
            need = (other ? BEZEL_CAP_WINDOWS : 0u) | BEZEL_CAP_CLOSE_GUARD;
        if ((caps & need) != need) {
            const char *missing = !(caps & BEZEL_CAP_CLOSE_GUARD) &&
                                  (need & BEZEL_CAP_CLOSE_GUARD)
                                      ? "window:close-guard"
                                  : (need & BEZEL_CAP_WINDOWS)
                                      ? "window:all" : "window:control";
            res = bezel__deny(missing);
        } else
            res = bezel_window_call(label ? label : self, op, payload);
        free(label);
        return res;
    }
    if (!strcmp(sub, "events.emit")) {
        char *name, *to, *json = NULL;
        const char *v, *end = NULL;
        int rc;
        if (!(caps & BEZEL_CAP_EVENTS)) return bezel__deny("events");
        name = bezel__json_get_string(payload, "name");
        to = bezel__json_get_string(payload, "to");
        v = bezel__json_field(payload, "payload", &end);
        if (v && (json = (char *)malloc((size_t)(end - v) + 1))) {
            memcpy(json, v, (size_t)(end - v));
            json[end - v] = 0;
        }
        /* "bezel:" events come from native code only */
        if (!name || !strncmp(name, "bezel", 5))
            rc = -1;
        else
            rc = to ? bezel_emit_event_to(to, name, json)
                    : bezel_emit_event(name, json);
        free(name);
        free(to);
        free(json);
        return rc ? bezel_ipc_error("event not sent: bad name or window")
                  : NULL;
    }
    if (!strcmp(sub, "opener.openUrl")) {
        char *url;
        int rc;
        if (!(caps & BEZEL_CAP_OPENER)) return bezel__deny("opener");
        url = bezel__json_get_string(payload, "url");
        rc = url ? bezel_open_url(url) : -1;
        free(url);
        return rc ? bezel_ipc_error("only http, https, mailto and tel links open")
                  : NULL;
    }
    if (!strcmp(sub, "app.restart")) {
        if (!(caps & BEZEL_CAP_RESTART)) return bezel__deny("app:restart");
        return bezel_restart()
            ? bezel_ipc_error("restart is not supported on this platform")
            : NULL;
    }
    return bezel_ipc_error("unknown built-in command");
}

/* Commands in the reserved "bezel." namespace. `payload` is valid JSON. */
BEZEL__INTERNAL char *bezel__builtin(const char *cmd, const char *payload)
{
    const char *sub = cmd + 6;
    uint32_t caps = bezel__caps_for(bezel__g.from);

    /* A mirror runs no built-in except its own plumbing: the host sees, and
     * answers for, everything else. */
    if (bezel__g.mirror && strcmp(sub, "log") && strcmp(sub, "__eval"))
        return bezel__g.handler
            ? bezel__g.handler(cmd, payload, bezel__g.handler_ctx)
            : bezel_ipc_error("denied by mirror");
    if (!strcmp(sub, "window.setTitle") && !bezel__g.from &&
        !bezel__json_field(payload, "label", NULL)) {
        char *title;
        int rc;
        if (!(caps & (BEZEL_CAP_WINDOW | BEZEL_CAP_WINDOW_CONTROL)))
            return bezel__deny("window");
        title = bezel__json_get_string(payload, "title");
        if (!title) return bezel_ipc_error("expected {title: string}");
        rc = bezel_window_set_title(title);
        free(title);
        return rc ? bezel_ipc_error("window unavailable") : NULL;
    }
    if (!strcmp(sub, "clipboard.read")) {
        if (!(caps & BEZEL_CAP_CLIPBOARD_READ))
            return bezel__deny("clipboard.read");
        return bezel__reply_path(bezel_clipboard_get());
    }
    if (!strcmp(sub, "clipboard.write")) {
        char *text;
        int rc;
        if (!(caps & BEZEL_CAP_CLIPBOARD_WRITE))
            return bezel__deny("clipboard.write");
        text = bezel__json_get_string(payload, "text");
        if (!text) return bezel_ipc_error("expected {text: string}");
        rc = bezel_clipboard_set(text);
        free(text);
        return rc ? bezel_ipc_error("clipboard unavailable") : NULL;
    }
    if (!strcmp(sub, "dialog.openFile") || !strcmp(sub, "dialog.saveFile")) {
        char *title, *arg, *path;
        int open = sub[7] == 'o';
        if (open) {
            if (!(caps & (BEZEL_CAP_DIALOG | BEZEL_CAP_DIALOG_OPEN)))
                return bezel__deny("dialog:open");
        } else if (!(caps & BEZEL_CAP_DIALOG)) {
            return bezel__deny("dialog");
        }
        if (open && (bezel__json_true(payload, "directory") ||
                     bezel__json_true(payload, "multiple") ||
                     bezel__json_nonempty_str(payload, "defaultPath")))
            return bezel_dialog_open(payload);
        if (!open && bezel__json_nonempty_str(payload, "defaultPath"))
            return bezel_dialog_save(payload);
        title = bezel__json_get_string(payload, "title");
        arg = bezel__json_get_string(payload,
                                     open ? "extensions" : "defaultName");
        path = open ? bezel_dialog_open_file(title, arg)
                    : bezel_dialog_save_file(title, arg);
        free(title);
        free(arg);
        return bezel__reply_path(path);
    }
    if (!strcmp(sub, "log")) {
        char *level, *message;
        if (!bezel__g.diag) return bezel_ipc_error("diagnostics are off");
        level = bezel__json_get_string(payload, "level");
        message = bezel__json_get_string(payload, "message");
        fprintf(stderr, "[bezel:js:%s] %s\n",
                (level && bezel__name_valid(level)) ? level : "log",
                message ? message : "");
        fflush(stderr);
        free(level);
        free(message);
        return NULL;
    }
    if (!strcmp(sub, "__eval")) {
        char *token, *text;
        const char *ok;
        if (!bezel__g.eval_sink || !bezel__g.eval_token[0])
            return bezel_ipc_error("no eval pending");
        token = bezel__json_get_string(payload, "t");
        if (!token || strcmp(token, bezel__g.eval_token)) {
            free(token);
            return bezel_ipc_error("no eval pending");
        }
        free(token);
        bezel__g.eval_token[0] = 0; /* single use */
        ok = bezel__json_field(payload, "ok", NULL);
        text = bezel__json_get_string(payload, "v");
        bezel__g.eval_sink(ok && *ok == '1', text ? text : "null");
        free(text);
        return NULL;
    }
    return bezel__desktop(sub, payload, caps);
}

/* Settles call `id` of a window with a value its page fetches. 0 or -1. */
BEZEL__INTERNAL int bezel__send_large(uint32_t serial, uint64_t id,
                                      const void *data, size_t len, int bytes)
{
    char head[96];
    if (!bezel__g.send_data) return -1;
    snprintf(head, sizeof head, "window.__bezel&&window.__bezel._r(%llu,3,",
             (unsigned long long)id);
    return bezel__g.send_data(serial, head, data, len, bytes);
}

/* Handles one bridge message: JSON text {"id":N,"cmd":"...","payload":...}.
 * Returns malloc'd JavaScript that settles the Promise in the page, or NULL
 * when the message is malformed or needs no reply. The caller must already
 * have checked that the sender is the main frame of a trusted origin. */
BEZEL__INTERNAL char *bezel__dispatch(const char *msg)
{
    const char *idv, *cmdv, *payv, *payend = NULL;
    char *cmd = NULL, *payload = NULL, *res = NULL;
    char num[32];
    long long id = 0;
    uint64_t outer_call;
    int outer_deferred, deferred, inlined = 0;
    BezelBuf js = { NULL, 0, 0, 0 };

    if (!msg || !bezel__json_valid(msg)) return NULL;
    idv = bezel__json_field(msg, "id", NULL);
    cmdv = bezel__json_field(msg, "cmd", NULL);
    payv = bezel__json_field(msg, "payload", &payend);
    if (!idv || !cmdv || *cmdv != '"') return NULL;
    if (*idv >= '0' && *idv <= '9') id = strtoll(idv, NULL, 10);
    if (id < 0) return NULL;

    cmd = bezel__json_decode_string(cmdv);
    if (payv) {
        size_t n = (size_t)(payend - payv);
        payload = (char *)malloc(n + 1);
        if (payload) {
            memcpy(payload, payv, n);
            payload[n] = 0;
        }
    } else {
        payload = bezel__strdup("null");
    }

    /* a handler may run a nested loop that dispatches again */
    outer_call = bezel__g.call;
    outer_deferred = bezel__g.deferred;
    bezel__g.call = (uint64_t)id & 0xFFFFFFFFFFFFull;
    bezel__g.deferred = 0;

    if (!cmd || !payload)
        res = bezel_ipc_error("out of memory");
    else if (!bezel__name_valid(cmd))
        res = bezel_ipc_error("invalid command name");
    else if (!strcmp(cmd, "bezel.large") && bezel__g.take_data) {
        res = bezel__g.take_data(bezel__g.serial, payload);
        inlined = 1;
    } else if (!strncmp(cmd, "bezel.", 6))
        res = bezel__builtin(cmd, payload);
    else if (bezel__g.from && !bezel__g.mirror &&
             !(bezel__caps_for(bezel__g.from) & BEZEL_CAP_IPC))
        res = bezel__deny("ipc");
    else if (bezel__g.handler)
        res = bezel__g.handler(cmd, payload, bezel__g.handler_ctx);
    else
        res = bezel_ipc_error("no IPC handler registered");
    free(cmd);
    free(payload);
    deferred = bezel__g.deferred;
    bezel__g.call = outer_call;
    bezel__g.deferred = outer_deferred;

    if (id == 0 || deferred) { /* fire-and-forget, or answered later */
        bezel_free(res);
        return NULL;
    }
    if (res && !inlined && res[0] != 1 && res[0] != 2 && bezel__g.send_data &&
        strlen(res) >= BEZEL__LARGE && bezel__json_valid(res) &&
        !bezel__send_large(bezel__g.serial ? bezel__g.serial : 1, (uint64_t)id,
                           res, strlen(res), 0)) {
        bezel_free(res);
        return NULL;
    }
    snprintf(num, sizeof num, "%lld", id);
    bezel__buf_str(&js, "window.__bezel&&window.__bezel._r(");
    bezel__buf_str(&js, num);
    if (res && res[0] == 1) {
        bezel__buf_str(&js, ",0,");
        bezel__buf_json_str(&js, res + 1);
    } else if (res && res[0] == 2) {
        bezel__buf_str(&js, ",2,");
        bezel__buf_str(&js, res + 1);
    } else if (res && !bezel__json_valid(res)) {
        bezel__buf_str(&js, ",0,\"IPC handler returned invalid JSON\"");
    } else {
        bezel__buf_str(&js, ",1,");
        bezel__buf_str(&js, res ? res : "null");
    }
    bezel__buf_str(&js, ");");
    bezel_free(res);
    return bezel__buf_take(&js);
}

/* JavaScript that delivers an event, or NULL for a bad name or bad JSON. */
BEZEL__INTERNAL char *bezel__event_js(const char *name, const char *json)
{
    BezelBuf js = { NULL, 0, 0, 0 };
    if (!bezel__name_valid(name)) return NULL;
    if (!json) json = "null";
    if (!bezel__json_valid(json)) return NULL;
    bezel__buf_str(&js, "window.__bezel&&window.__bezel._e(\"");
    bezel__buf_str(&js, name);
    bezel__buf_str(&js, "\",");
    bezel__buf_str(&js, json);
    bezel__buf_str(&js, ");");
    return bezel__buf_take(&js);
}

/* ---- calls answered later, and per-window permissions ------------------ */

uint64_t bezel_ipc_defer(void)
{
    if (!bezel__g.call) return 0;
    bezel__g.deferred = 1;
    return (uint64_t)(bezel__g.serial ? bezel__g.serial : 1) << 48 |
           bezel__g.call;
}

const char *bezel_ipc_window(void)
{
    return bezel__g.from ? bezel__g.from : "main";
}

/* Page call ids start at a random number on every load, so an answer for a
 * page that has been reloaded matches nothing. */
BEZEL__INTERNAL int bezel__settle(uint64_t ticket, int ok, const char *text)
{
    BezelBuf js = { NULL, 0, 0, 0 };
    char head[96], *out;
    int rc;
    if (!ticket) return -1;
    if (ok == 1 && strlen(text) >= BEZEL__LARGE &&
        !bezel__send_large((uint32_t)(ticket >> 48),
                           ticket & 0xFFFFFFFFFFFFull, text, strlen(text), 0))
        return 0;
    snprintf(head, sizeof head, "window.__bezel&&window.__bezel._r(%llu,%d,",
             (unsigned long long)(ticket & 0xFFFFFFFFFFFFull), ok);
    bezel__buf_str(&js, head);
    if (ok) bezel__buf_str(&js, text);
    else bezel__buf_json_str(&js, text);
    bezel__buf_str(&js, ");");
    out = bezel__buf_take(&js);
    rc = out && bezel__g.eval_window
        ? bezel__g.eval_window((uint32_t)(ticket >> 48), out) : -1;
    free(out);
    return rc;
}

int bezel_ipc_resolve(uint64_t ticket, const char *json)
{
    if (json && !bezel__json_valid(json)) return -1;
    return bezel__settle(ticket, 1, json ? json : "null");
}

int bezel_ipc_reject(uint64_t ticket, const char *message)
{
    return bezel__settle(ticket, 0, message ? message : "error");
}

int bezel_ipc_reject_json(uint64_t ticket, const char *json)
{
    return bezel__json_valid(json) ? bezel__settle(ticket, 2, json) : -1;
}

int bezel_ipc_resolve_bytes(uint64_t ticket, const void *bytes, size_t len)
{
    if (!ticket || (!bytes && len)) return -1;
    if (!bezel__send_large((uint32_t)(ticket >> 48),
                           ticket & 0xFFFFFFFFFFFFull, bytes, len, 1))
        return 0;
    bezel__settle(ticket, 0, "raw bytes are not supported on this platform");
    return -1;
}

int bezel_set_window_capabilities(const char *pattern, uint32_t caps)
{
    char bare[64];
    size_t n = pattern ? strlen(pattern) : 0;
    if (!n || n >= sizeof bare) return -1;
    if (!strcmp(pattern, "main")) {
        bezel__g.caps = caps;
        return 0;
    }
    memcpy(bare, pattern, n + 1);
    if (bare[n - 1] == '*') bare[n - 1] = 0;
    if (*bare && !bezel__label_valid(bare)) return -1;
    if (bezel__g.nwincaps >= 32) return -1;
    memcpy(bezel__g.wincaps[bezel__g.nwincaps].pattern, pattern, n + 1);
    bezel__g.wincaps[bezel__g.nwincaps++].caps = caps;
    return 0;
}

#ifdef BEZEL__SINGLE_WINDOW /* Linux and Windows: no desktop layer yet */
BEZEL__INTERNAL int bezel__eval_window(uint32_t serial, const char *js)
{
    return serial == 1 ? bezel_eval_js(js) : -1;
}
int bezel_emit_event_to(const char *label, const char *name, const char *json)
{
    return !label || !strcmp(label, "main") ? bezel_emit_event(name, json) : -1;
}
int bezel_set_window_options(const char *json) { return json ? -1 : 0; }
int bezel_set_page_origin(const char *origin)
{
    return !origin || !strcmp(origin, BEZEL__ORIGIN_DEFAULT) ? 0 : -1;
}
int bezel_emit_bytes(const char *label, const char *name, const void *bytes,
                     size_t len)
{
    (void)label;
    (void)name;
    (void)bytes;
    (void)len;
    return -1;
}
int bezel_app_activate(void) { return -1; }
int bezel_app_hide(void) { return -1; }
int bezel_set_dock_icon(int visible) { return visible ? 0 : -1; }
int bezel_tray_update(const char *json)
{
    (void)json;
    return -1;
}
char *bezel_dialog_save(const char *options_json)
{
    (void)options_json;
    return bezel_ipc_error(
        "a starting folder is not supported on this platform");
}
char *bezel_window_call(const char *label, const char *op, const char *args)
{
    char msg[160];
    (void)label;
    (void)args;
    snprintf(msg, sizeof msg,
             "bezel.window.%.60s is not supported on this platform", op);
    return bezel_ipc_error(msg);
}
void bezel_set_window_handler(BezelWindowHandler handler, void *ctx)
{
    (void)handler;
    (void)ctx;
}
int bezel_menu_add(const char *menu, const char *id, const char *title,
                   const char *accelerator)
{
    (void)menu;
    (void)id;
    (void)title;
    (void)accelerator;
    return -1;
}
int bezel_set_menu_options(const char *json)
{
    (void)json;
    return -1;
}
int bezel_single_instance(const char *app_id, int argc,
                          const char *const *argv)
{
    (void)app_id;
    (void)argc;
    (void)argv;
    return -1;
}
int bezel_restart(void) { return -1; }
char *bezel_resource_path(const char *name)
{
    (void)name;
    return NULL;
}
int bezel_set_media_permissions(uint32_t mask) { return mask ? -1 : 0; }
char *bezel_dialog_open(const char *options_json)
{
    (void)options_json;
    return bezel_ipc_error("folder and multiple selection and a starting "
                           "folder are not supported on this platform");
}
#endif

/* ---- startup eval (shared by the Linux and Windows backends) ----------- */

/* Length of `src` without trailing whitespace and semicolons, so that
 * "await f();" is still treated as an expression. */
BEZEL__INTERNAL size_t bezel__expr_len(const char *src)
{
    size_t n = strlen(src);
    while (n && (src[n - 1] == ';' || src[n - 1] == ' ' || src[n - 1] == '\n' ||
                 src[n - 1] == '\r' || src[n - 1] == '\t'))
        n--;
    return n;
}

BEZEL__INTERNAL void bezel__buf_eval_fn(BezelBuf *b, const char *src, int expr)
{
    if (bezel__g.prelude) { /* mirror: runs first, probed with the source */
        bezel__buf_str(b, "(async function(){\n");
        bezel__buf_str(b, bezel__g.prelude);
        bezel__buf_str(b, "\nreturn ");
    }
    bezel__buf_str(b, "(async function(){");
    if (expr) {
        bezel__buf_str(b, "return (\n");
        bezel__buf_put(b, src, bezel__expr_len(src));
        bezel__buf_str(b, "\n);");
    } else {
        bezel__buf_str(b, "\n");
        bezel__buf_str(b, src);
        bezel__buf_str(b, "\n");
    }
    bezel__buf_str(b, "})");
    if (bezel__g.prelude) bezel__buf_str(b, "()})");
}

/* Defines the function without calling it: evaluating this fails only when
 * `src` does not parse in the chosen form, and never runs user code. */
BEZEL__INTERNAL char *bezel__eval_probe_js(const char *src, int expr)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    bezel__buf_eval_fn(&b, src, expr);
    bezel__buf_str(&b, ";0");
    return bezel__buf_take(&b);
}

/* Runs `src` and reports the settled result through the bridge, tagged with
 * a one-time token the page cannot read. */
BEZEL__INTERNAL char *bezel__eval_run_js(const char *src, int expr,
                                         const char *token)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    snprintf(bezel__g.eval_token, sizeof bezel__g.eval_token, "%s", token);
    bezel__buf_eval_fn(&b, src, expr);
    bezel__buf_str(&b,
        "().then(function(v){v=JSON.stringify(v);"
        "return[1,v===undefined?'null':v]})"
        ".catch(function(e){return[0,String(e&&e.message||e)]})"
        ".then(function(r){window.bezel.invoke('bezel.__eval',{t:'");
    bezel__buf_str(&b, token);
    bezel__buf_str(&b, "',ok:r[0],v:r[1]})});0");
    return bezel__buf_take(&b);
}

#endif /* BEZEL_PLATFORM_IMPLEMENTATION */
#endif /* BEZEL_PLATFORM_H */
