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
 *               bezel_eval_js, bezel_emit_event and bezel_quit, which may be
 *               called from any thread. The IPC handler always runs on the
 *               main thread.
 *   Memory      Every `char *` returned by this API is owned by the caller and
 *               released with bezel_free(). Strings returned by a
 *               BezelIpcHandler must come from bezel_alloc() (or malloc on the
 *               same C runtime) and are released by the platform layer.
 *   Assets      Served from memory at bezel://app/<path>. There is no HTTP
 *               server and no TCP port.
 *   Security    Page JavaScript reaches native code only through the IPC
 *               bridge, only from the main frame, and only from a trusted
 *               origin (bezel://app, plus the origin of a non-default
 *               entry_url). Built-in commands are denied until granted with
 *               bezel_set_capabilities().
 */
#ifndef BEZEL_PLATFORM_H
#define BEZEL_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BEZEL_VERSION "0.4.6"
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

/* Content-Security-Policy sent with every HTML asset. The default allows only
 * bezel://app content plus inline script/style and blocks remote network
 * loads. Pass a policy string to replace it, "" to send no policy, or NULL to
 * restore the default. Returns 0, or -1 on no memory. */
BEZEL_API int bezel_set_csp(const char *csp);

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

/* Built-in commands page JavaScript may use. Default: none. Native code can
 * always call the C functions below; this mask only gates the JS side. */
#define BEZEL_CAP_WINDOW          (1u << 0) /* bezel.window.setTitle */
#define BEZEL_CAP_CLIPBOARD_READ  (1u << 1) /* bezel.clipboard.read */
#define BEZEL_CAP_CLIPBOARD_WRITE (1u << 2) /* bezel.clipboard.write */
#define BEZEL_CAP_DIALOG          (1u << 3) /* bezel.dialog.openFile/saveFile */
#define BEZEL_CAP_ALL             0x0000000Fu

BEZEL_API void bezel_set_capabilities(uint32_t caps);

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

/* ---- Native OS primitives ---------------------------------------------- */

/* Modal file pickers. `extensions_csv` filters by extension ("png,jpg");
 * NULL allows every file. Return the chosen absolute path, or NULL when the
 * user cancels or the app is headless (dialogs never block an agent). */
BEZEL_API char *bezel_dialog_open_file(const char *title,
                                       const char *extensions_csv);
BEZEL_API char *bezel_dialog_save_file(const char *title,
                                       const char *default_name);

/* Plain-text clipboard. get returns NULL when the clipboard has no text. */
BEZEL_API char *bezel_clipboard_get(void);
BEZEL_API int bezel_clipboard_set(const char *text);

/* Menu-bar / system tray item. Both NULL removes it. A no-op in headless
 * mode. May be called before bezel_run. Returns 0, or -1 if unsupported. */
BEZEL_API int bezel_tray_set(const char *title, const char *tooltip);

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
#define BEZEL__ENTRY_DEFAULT "bezel://app/index.html"
#define BEZEL__CSP_DEFAULT                                                    \
    "default-src 'self' bezel: data: blob: 'unsafe-inline' "                  \
    "'wasm-unsafe-eval'; object-src 'none'; base-uri 'self'"

/* BEGIN runtime/bezel.js - byte-for-byte copy; see CONTRIBUTING.md to
 * regenerate after editing runtime/bezel.js. */
static const char bezel__runtime_js[] =
    "/*! Bezel bridge 0.1.0 | Apache-2.0 | paretocybernetics.com */\n"
    "(function(w){'use strict';\n"
    "if(w.bezel)return;\n"
    "var n=0,p={},l={},F=Object.freeze;\n"
    "function send(s){var h=w.webkit&&w.webkit.messageHandlers&&w.webkit.messageHandlers.bezel,c=w.chrome&&w.chrome.webview;\n"
    "if(h)h.postMessage(s);else if(c)c.postMessage(s);else throw new Error('bezel: native bridge unavailable')}\n"
    "function invoke(cmd,payload){return new Promise(function(res,rej){var id=++n;p[id]=[res,rej];\n"
    "try{send(JSON.stringify({id:id,cmd:String(cmd),payload:payload===undefined?null:payload}))}catch(e){delete p[id];rej(e)}})}\n"
    "function on(ev,fn){(l[ev]=l[ev]||[]).push(fn);return function(){var a=l[ev]||[],i=a.indexOf(fn);if(i>=0)a.splice(i,1)}}\n"
    "Object.defineProperty(w,'__bezel',{value:F({\n"
    "_r:function(id,ok,v){var q=p[id];if(q){delete p[id];ok?q[0](v):q[1](new Error(v))}},\n"
    "_e:function(ev,d){(l[ev]||[]).slice().forEach(function(f){try{f(d)}catch(e){console.error(e)}})}})});\n"
    "Object.defineProperty(w,'bezel',{value:F({version:'0.1.0',invoke:invoke,on:on,\n"
    "window:F({setTitle:function(t){return invoke('bezel.window.setTitle',{title:String(t)})}}),\n"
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
    uint32_t caps;
    char *csp; /* NULL means the default */
    int headless;
    int diag;
    int mirror;
    const char *prelude; /* mirror: runs before the startup eval; borrowed */
    char *eval_out; /* mirror: the startup eval result */
    char entry_origin[256]; /* extra trusted origin, or "" */
    /* Linux/Windows headless eval: result arrives over the bridge. */
    void (*eval_sink)(int ok, const char *text);
    char eval_token[40];
} bezel__g;

/* ---- small helpers ----------------------------------------------------- */

BEZEL__INTERNAL char *bezel__strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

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
    };
    const char *dot = strrchr(path, '.');
    size_t i, j;
    char ext[8];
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

/* Maps a full URL to an asset. Returns an HTTP status: 200 with *out set,
 * 400 for a rejected path, 404 for a wrong host or an unknown path. */
BEZEL__INTERNAL int bezel__resolve_url(const char *url, const BezelAsset **out)
{
    static const char base[] = "bezel://app";
    char norm[BEZEL__PATH_MAX];
    const char *path;
    *out = NULL;
    if (!url || strncmp(url, base, sizeof base - 1)) return 404;
    path = url + sizeof base - 1;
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
    return bezel__g.csp ? bezel__g.csp : BEZEL__CSP_DEFAULT;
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
    if (bezel__has_origin(url, "bezel://app")) return 1;
    return bezel__g.entry_origin[0] &&
           bezel__has_origin(url, bezel__g.entry_origin);
}

/* Resolves the entry URL and records its origin as trusted when it is not
 * bezel://app (for example a local dev server chosen by native code). */
BEZEL__INTERNAL const char *bezel__set_entry(const char *entry_url)
{
    const char *p;
    size_t n;
    bezel__g.entry_origin[0] = 0;
    if (!entry_url || !*entry_url) return BEZEL__ENTRY_DEFAULT;
    if (bezel__has_origin(entry_url, "bezel://app")) return entry_url;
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

/* Commands in the reserved "bezel." namespace. `payload` is valid JSON. */
BEZEL__INTERNAL char *bezel__builtin(const char *cmd, const char *payload)
{
    const char *sub = cmd + 6;
    uint32_t caps = bezel__g.caps;

    /* A mirror runs no built-in except its own plumbing: the host sees, and
     * answers for, everything else. */
    if (bezel__g.mirror && strcmp(sub, "log") && strcmp(sub, "__eval"))
        return bezel__g.handler
            ? bezel__g.handler(cmd, payload, bezel__g.handler_ctx)
            : bezel_ipc_error("denied by mirror");
    if (!strcmp(sub, "window.setTitle")) {
        char *title;
        int rc;
        if (!(caps & BEZEL_CAP_WINDOW)) return bezel__deny("window");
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
        if (!(caps & BEZEL_CAP_DIALOG)) return bezel__deny("dialog");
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
    return bezel_ipc_error("unknown built-in command");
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

    if (!cmd || !payload)
        res = bezel_ipc_error("out of memory");
    else if (!bezel__name_valid(cmd))
        res = bezel_ipc_error("invalid command name");
    else if (!strncmp(cmd, "bezel.", 6))
        res = bezel__builtin(cmd, payload);
    else if (bezel__g.handler)
        res = bezel__g.handler(cmd, payload, bezel__g.handler_ctx);
    else
        res = bezel_ipc_error("no IPC handler registered");
    free(cmd);
    free(payload);

    if (id == 0) { /* fire-and-forget */
        bezel_free(res);
        return NULL;
    }
    snprintf(num, sizeof num, "%lld", id);
    bezel__buf_str(&js, "window.__bezel&&window.__bezel._r(");
    bezel__buf_str(&js, num);
    if (res && res[0] == 1) {
        bezel__buf_str(&js, ",0,");
        bezel__buf_json_str(&js, res + 1);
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
