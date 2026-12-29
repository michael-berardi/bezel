/* SPDX-License-Identifier: Apache-2.0
 * FFI boundary. Clack borrows string arguments and owns string results.
 * Only this file needs to know both the Clack runtime and Bezel ABIs. */
#if !defined(_WIN32) && !defined(BEZEL_BUNDLE)
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#endif
#include "clack_rt.h"
#include "bezel_platform.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <mach-o/dyld.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#elif defined(__linux__)
#include <elf.h>
#include <sys/syscall.h>
#endif
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#pragma clang attribute push(__attribute__((minsize)),                       \
                             apply_to = function)
#endif

#define str clack_str_from_cstr
static bool clean(ClackString s) { return s.data && !memchr(s.data, 0, s.len); }

ClackString bezel_quote(ClackString s) {
    ClackJson *value = clack_json_str(s);
    ClackString json = clack_json_stringify(value);
    clack_json_free(value);
    return json;
}

/* The backend retains bytes, but copies the path and MIME type. Keep our
 * snapshot for the process lifetime, also for use by the bundle writer. */
typedef struct Asset {
    ClackString path, bytes;
    struct Asset *next;
} Asset;
static Asset *assets;
int64_t bezel_bridge_register_asset(ClackString path, ClackString bytes) {
    Asset *a = clack_alloc(sizeof *a);
    a->path = clack_str_clone(path);
    a->bytes = clack_str_clone(bytes);
    if (!clean(path) || bezel_register_asset(path.data, (uint8_t *)a->bytes.data,
                                             bytes.len, NULL)) {
        clack_str_drop(&a->bytes);
        clack_str_drop(&a->path);
        clack_free(a);
        return -1;
    }
    a->next = assets;
    assets = a;
    return 0;
}

/* The app's own native code: C or Objective-C (c_sources), Clack (clack_sources)
 * or both. The weak functions are what an app gets that leaves one out. */
#if defined(BEZEL_HAS_APP_PLUGIN) || defined(BEZEL_HAS_CLACK_APP)
#define BEZEL_HAS_APP 1
#define OPTIONAL __attribute__((weak))
static ClackString native_commands;
#ifdef BEZEL_HAS_APP_PLUGIN
/* Return bezel_alloc'd JSON or bezel_ipc_error(), NULL if unhandled. */
extern char *bezel_app_ipc(const char *cmd, const char *payload_json);
extern void bezel_app_shutdown(void);
/* Runs before the main window; see bezel_set_start_handler. */
OPTIONAL int bezel_app_start(void) { return 0; }
#endif
#ifdef BEZEL_HAS_CLACK_APP
OPTIONAL int64_t bezel_clack_start(void) { return 0; }
OPTIONAL ClackString bezel_clack_ipc(ClackString cmd, ClackString payload) {
    (void)cmd; (void)payload;
    return clack_str_new();
}
OPTIONAL int64_t bezel_clack_window_event(ClackString window, ClackString event, ClackString json) {
    (void)window; (void)event; (void)json;
    return 0;
}
OPTIONAL void bezel_clack_stop(void) {}
static int on_window(const char *window, const char *event, const char *json, void *ctx) {
    (void)ctx;
    ClackString w = str(window), e = str(event), j = str(json);
    int refused = bezel_clack_window_event(w, e, j) != 0;
    clack_str_drop(&w);
    clack_str_drop(&e);
    clack_str_drop(&j);
    return refused;
}
#endif
static int on_start(void *ctx) {
    (void)ctx;
    int64_t code = 0;
#ifdef BEZEL_HAS_CLACK_APP
    bezel_set_window_handler(on_window, NULL);
#endif
#ifdef BEZEL_HAS_APP_PLUGIN
    code = bezel_app_start();
#endif
#ifdef BEZEL_HAS_CLACK_APP
    if (!code) code = bezel_clack_start();
#endif
    if (code) fprintf(stderr, "bezel: the app refused to start (%lld)\n", (long long)code);
    return code && !(code & 255) ? 1 : (int)code; /* never a success to the shell */
}
static int shutdown_done = 0;
static void on_stop(void) {
    if (shutdown_done) return;
    shutdown_done = 1;
#ifdef BEZEL_HAS_CLACK_APP
    bezel_clack_stop();
#endif
#ifdef BEZEL_HAS_APP_PLUGIN
    bezel_app_shutdown();
#endif
}
#ifdef _WIN32
extern void bezel_win_set_shutdown_handler(void (*fn)(void *), void *ctx);
static void on_stop_hook(void *ctx) { (void)ctx; on_stop(); }
#endif

/* The parser emits one canonical dotted command per line. Match the whole
 * command, never just its prefix or a colon/dot alias. */
static bool listed(ClackString list, const char *cmd) {
    size_t len = strlen(cmd);
    const char *line = list.data, *end;
    while (line && (end = strchr(line, '\n'))) {
        if ((size_t)(end - line) == len && !memcmp(line, cmd, len)) return true;
        line = end + 1;
    }
    return false;
}

/* What src/desktop.cl calls. A result that starts with '!' is an error, one
 * that starts with '?' an error with a JSON value. */
static int64_t run_mode; /* 1 headless, 2 mirror */
static ClackString taken(char *reply) {
    ClackString out = clack_str_new();
    int kind = reply && (*reply == 1 || *reply == 2) ? *reply : 0;
    if (kind) clack_str_push_char(&out, kind == 1 ? '!' : '?');
    clack_str_push_cstr(&out, reply ? reply + !!kind : "null");
    bezel_free(reply);
    return out;
}
ClackString bezel_bridge_window_call(ClackString label, ClackString op, ClackString args) {
    return taken(bezel_window_call(label.len ? label.data : NULL, op.data, args.data));
}
int64_t bezel_bridge_window_options(ClackString json) { return bezel_set_window_options(json.data); }
int64_t bezel_bridge_emit_event_to(ClackString label, ClackString name, ClackString json) {
    return bezel_emit_event_to(label.data, name.data, json.data);
}
int64_t bezel_bridge_menu_add(ClackString menu, ClackString id, ClackString title, ClackString key) {
    return bezel_menu_add(menu.data, id.data, title.data, key.len ? key.data : NULL);
}
int64_t bezel_bridge_menu_options(ClackString json) {
    return bezel_set_menu_options(json.len ? json.data : NULL);
}
int64_t bezel_bridge_defer(void) { return (int64_t)bezel_ipc_defer(); }
int64_t bezel_bridge_resolve(int64_t ticket, ClackString json) { return bezel_ipc_resolve((uint64_t)ticket, json.data); }
int64_t bezel_bridge_reject(int64_t ticket, ClackString why) { return bezel_ipc_reject((uint64_t)ticket, why.data); }
int64_t bezel_bridge_reject_json(int64_t ticket, ClackString json) { return bezel_ipc_reject_json((uint64_t)ticket, json.data); }
int64_t bezel_bridge_resolve_bytes(int64_t ticket, ClackString data) {
    return bezel_ipc_resolve_bytes((uint64_t)ticket, data.data, data.len);
}
int64_t bezel_bridge_emit_bytes(ClackString label, ClackString name, ClackString data) {
    return bezel_emit_bytes(label.len ? label.data : NULL, name.data, data.data, data.len);
}
int64_t bezel_bridge_tray(ClackString json) { return bezel_tray_update(json.len ? json.data : NULL); }
int64_t bezel_bridge_activate(void) { return bezel_app_activate(); }
int64_t bezel_bridge_hide(void) { return bezel_app_hide(); }
int64_t bezel_bridge_dock(int64_t visible) { return bezel_set_dock_icon(visible != 0); }
ClackString bezel_bridge_caller(void) { return str(bezel_ipc_window()); }
ClackString bezel_bridge_resource(ClackString name) {
    char *path = clean(name) ? bezel_resource_path(name.data) : NULL;
    ClackString out = str(path ? path : "");
    bezel_free(path);
    return out;
}
int64_t bezel_bridge_mode(void) { return run_mode; }
#endif

static int64_t grants;
static ClackString app_dir, roots, info;
void bezel_bridge_set_capabilities(int64_t mask, ClackString dir,
                                   ClackString allowed, ClackString metadata,
                                   ClackString commands) {
#ifdef BEZEL_HAS_APP
    native_commands = clack_str_clone(commands);
#else
    (void)commands;
#endif
    grants = mask;
    bezel_set_capabilities((uint32_t)mask & BEZEL_CAP_ALL);
    app_dir = clack_str_clone(dir);
    roots = clack_str_clone(allowed);
    info = clack_str_clone(metadata);
#ifdef BEZEL_APP_ID
    if (info.len && info.data[info.len - 1] == '}') {
        static const char id[] = ",\"identifier\":\"" BEZEL_APP_ID "\"}";
        ClackString all = clack_str_new();
        clack_str_push_len(&all, info.data, info.len - 1);
        clack_str_push_len(&all, id, sizeof id - 1);
        clack_str_drop(&info);
        info = all;
    }
#endif
}
int64_t bezel_grants(void) { return grants; }
ClackString bezel_roots(void) { return clack_str_clone(roots); }
ClackString bezel_info(void) {
#ifdef BEZEL_APP_ID
    if (!info.len) return clack_str_from_cstr("{\"identifier\":\"" BEZEL_APP_ID "\"}"); /* asked before the app is set up */
#endif
    return clack_str_clone(info);
}
int64_t bezel_bridge_set_csp(ClackString s) { return bezel_set_csp(s.data); }
int64_t bezel_bridge_window_set_title(ClackString s) { return bezel_window_set_title(s.data); }
int64_t bezel_bridge_tray_set(ClackString s, ClackString tip) {
    return bezel_tray_set(s.len ? s.data : NULL, tip.len ? tip.data : NULL);
}
BEZEL_API int bezel_plugin_emit_event(const char *name, const char *json) {
    return bezel_emit_event(name, json);
}
int64_t bezel_bridge_emit_event(ClackString name, ClackString json) {
    return bezel_emit_event(name.data, json.data);
}
int64_t bezel_bridge_eval_js(ClackString s) { return bezel_eval_js(s.data); }
void bezel_bridge_quit(int64_t code) { bezel_quit((int)code); }

/* Mirror mode: a hidden, non-persistent, effect-denied twin of the app. The
 * policy is bezel_clack_mirror_gate in src/main.cl; every page command asks
 * it before anything else runs. Nothing here runs in a normal launch. */
extern int64_t bezel_clack_mirror_gate(ClackString);
static bool mirror, mirror_json, allow_chrome_overlap;
static int64_t mirror_denied, want_w, want_h;
static ClackString hot_css, hot_js;
static ClackString mirror_allow; /* native commands the operator calls read-only */
static ClackString mirror_page; /* what the prelude saw: url and viewport */

/* Run options the Clack parser passes on. Returns the number of arguments
 * used, -1 when `arg` is not a Bezel option, or 0 after reporting a bad value. */
int64_t bezel_bridge_option(ClackString arg, ClackString value) {
    static const char *const names[] = { "--mirror", "--json", "--allow-chrome-overlap",
                                         "--width", "--height", "--hot-css", "--hot-js",
                                         "--allow-mirror-read" };
    const char *a = arg.data, *problem = "missing or invalid value";
    int which = 0;
    while (which < 8 && strcmp(a, names[which])) ++which;
    if (which == 0) mirror = true;
    if (which == 1) mirror_json = true;
    if (which == 2) allow_chrome_overlap = true;
    if (which < 3) return 1;
    if (which == 8) return -1;
    if (!value.len || !clean(value)) goto bad;
    if (which < 5) {
        char *end;
        long n = strtol(value.data, &end, 10);
        if (*end || n < 1 || n > 16384) goto bad;
        if (which == 3) want_w = n; else want_h = n;
    } else if (which < 7) {
        *(which == 5 ? &hot_css : &hot_js) = clack_str_clone(value);
    } else {
        if (!mirror_allow.data) mirror_allow = clack_str_new();
        for (size_t i = 0; i < value.len; ++i)
            clack_str_push_char(&mirror_allow, value.data[i] == ':' ? '.' : value.data[i]);
        clack_str_push_char(&mirror_allow, '\n');
    }
    return 2;
bad:
    fprintf(stderr, "bezel: %s: %s\n", problem, a);
    return 0;
}

static ClackString instance_id;

/* The window, menu and permission settings of bezel.toml. `setup` is one
 * "c<TAB>pattern<TAB>mask", "m<TAB>Menu|id|Title|Accelerator",
 * "o<TAB>scheme://host" (the page origin) or "d<TAB>0" (no Dock icon) per
 * line. */
int64_t bezel_bridge_desktop(ClackString options, ClackString single,
                             int64_t media, ClackString setup) {
    if (options.len && bezel_set_window_options(options.data)) {
#if defined(__APPLE__) || defined(__linux__) || defined(_WIN32)
        return 1;
#else
        fputs("bezel: extra window options are not supported on this platform\n", stderr);
#endif
    }
    if (single.len) instance_id = clack_str_clone(single);
    if (media && bezel_set_media_permissions((uint32_t)media))
        fputs("bezel: media permissions are not supported on this platform\n", stderr);
    ClackString copy = clack_str_clone(setup);
    for (char *line = copy.len ? copy.data : NULL; line && *line;) {
        char *next = strchr(line, '\n'), *part[4] = { NULL, NULL, NULL, NULL };
        if (next) *next++ = 0;
        if (line[0] == 'o') {
            if (bezel_set_page_origin(line + 2)) {
#if defined(__APPLE__) || defined(__linux__) || defined(_WIN32)
                /* Starting elsewhere would hide the user's saved data. */
                fprintf(stderr, "bezel: %s cannot be the page origin\n", line + 2);
                return 1;
#else
                fputs("bezel: a page origin is not supported on this platform\n", stderr);
#endif
            }
        } else if (line[0] == 'd') {
            if (bezel_set_dock_icon(0))
                fputs("bezel: there is no Dock icon to hide on this platform\n", stderr);
        } else if (line[0] == 'c') {
            char *mask = strrchr(line + 2, '\t');
            if (!mask) return 1;
            *mask++ = 0;
            if (bezel_set_window_capabilities(line + 2, (uint32_t)strtoul(mask, NULL, 10))) return 1;
        } else if (line[0] == 'M') {
            if (bezel_set_menu_options(line + 2)) return 1;
        } else {
            char *p = line + 2;
            for (int i = 0; i < 4 && p; ++i) {
                part[i] = p;
                p = i < 3 ? strchr(p, '|') : NULL;
                if (p) *p++ = 0;
            }
            if (!part[2]) return 1;
            if (bezel_menu_add(part[0], part[1], part[2], part[3] && *part[3] ? part[3] : NULL))
                fprintf(stderr, "bezel: menu item %s was not added\n", part[1]);
        }
        line = next;
    }
    clack_str_drop(&copy);
    return 0;
}

/* A Clack result as the platform wants it: JSON, or '!' and an error message. */
static char *answer(const ClackString *result) {
    char *out;
    if (result->len && result->data[0] == '?')
        return bezel_ipc_error_json(result->data + 1);
    if (!result->len || result->data[0] == '!')
        return bezel_ipc_error(result->len ? result->data + 1 : "empty IPC result");
    out = bezel_alloc(result->len + 1);
    if (out) memcpy(out, result->data, result->len + 1);
    return out;
}

extern ClackString bezel_clack_ipc_dispatch(ClackString, ClackString);
#ifdef BEZEL_UPDATE_NOTICE
static ClackString member(const char *json, const char *key);
#include "bezel_update.h"
#endif
static char *on_ipc(const char *cmd, const char *payload, void *ctx) {
    (void)ctx;
    if (mirror) {
        if (!strcmp(cmd, "bezel.mirror.page")) { /* sent by the prelude */
            if (mirror_page.data) clack_str_drop(&mirror_page);
            mirror_page = str(payload);
            return NULL;
        }
        ClackString name = str(cmd);
        bool permitted = bezel_clack_mirror_gate(name) == 1;
        clack_str_drop(&name);
#ifdef BEZEL_HAS_APP
        if (!strncmp(cmd, "native.", 7) && listed(mirror_allow, cmd)) permitted = true;
#endif
        if (!permitted) { /* command names are at most 128 safe ASCII bytes */
            char denial[192];
            snprintf(denial, sizeof denial,
                     "{\"ok\":false,\"denied_by\":\"mirror\",\"command\":\"%s\"}", cmd);
            ++mirror_denied;
            return bezel_ipc_error(denial);
        }
    }
#ifdef BEZEL_UPDATE_NOTICE
    int update = update_command(cmd);
    if (update) return update > 0 ? NULL : bezel_ipc_error("no update notice to act on");
#endif
    /* The platform has already validated the payload and dispatches built-ins
     * separately. Ungranted native commands fall through to the default deny. */
#ifdef BEZEL_HAS_APP
    if (!strncmp(cmd, "native.", 7) && listed(native_commands, cmd)) {
        char *reply = NULL;
#ifdef BEZEL_HAS_CLACK_APP
        ClackString nc = str(cmd), np = str(payload), text = bezel_clack_ipc(nc, np);
        clack_str_drop(&nc);
        clack_str_drop(&np);
        if (text.len) reply = answer(&text);
        clack_str_drop(&text);
        if (reply) return reply;
#endif
#ifdef BEZEL_HAS_APP_PLUGIN
        reply = bezel_app_ipc(cmd, payload);
#endif
        return reply ? reply : bezel_ipc_error("unknown command");
    }
#endif
    ClackString c = str(cmd), p = str(payload);
    ClackString result = bezel_clack_ipc_dispatch(c, p);
    clack_str_drop(&c);
    clack_str_drop(&p);
    char *out = answer(&result);
    clack_str_drop(&result);
    return out;
}

/* One member of a JSON object as JSON text, or "null". */
static ClackString member(const char *json, const char *key) {
    ClackString text = str(json ? json : ""), name = str(key), error = clack_str_new();
    ClackJson *root = clack_json_parse(text, &error);
    ClackJson *value = root ? clack_json_object_get(root, name) : NULL;
    ClackString out = value ? clack_json_stringify(value) : str("null");
    if (root) clack_json_free(root);
    clack_str_drop(&text);
    clack_str_drop(&name);
    clack_str_drop(&error);
    return out;
}

/* The prelude hot-swaps CSS and JS after the page has loaded, before the eval
 * and the screenshot, then reports the page it sees. A mirror always ends:
 * with its work, or at a deadline. */
static bool hot_file(ClackString path, ClackString *text) {
    ClackString error = clack_str_new();
    if (clack_fs_read_to_string(path, text, &error) && clean(*text)) return true;
    fprintf(stderr, "bezel: cannot read %s\n", path.data);
    return false;
}
static int64_t mirror_run(BezelWindowConfig *cfg, ClackString eval, ClackString shot, int64_t timeout) {
    ClackString pre = clack_str_new(), text = clack_str_new();
    if (hot_css.len) {
        if (!hot_file(hot_css, &text)) return BEZEL_EXIT_FAILED;
        ClackString css = bezel_quote(text);
        clack_str_push_cstr(&pre, "{let s=document.getElementById('__bezel_mirror_hot_css');"
            "if(!s){s=document.createElement('style');s.id='__bezel_mirror_hot_css';"
            "(document.head||document.documentElement).appendChild(s)}s.textContent=");
        clack_str_push_str(&pre, css);
        clack_str_push_cstr(&pre, "}\n");
    }
    if (hot_js.len) {
        if (!hot_file(hot_js, &text)) return BEZEL_EXIT_FAILED;
        clack_str_push_cstr(&pre, "await (async function(){\n");
        clack_str_push_str(&pre, text);
        clack_str_push_cstr(&pre, "\n})();\n");
    }
    clack_str_push_cstr(&pre, "await new Promise(function(r){var d=0,f=function(){if(!d){d=1;r()}};requestAnimationFrame(f);setTimeout(f,50)});"
        "await window.bezel.invoke('bezel.mirror.page',{url:location.href,"
        "viewport:{width:innerWidth,height:innerHeight},"
        "chrome:window.__bezelCheckChrome?window.__bezelCheckChrome():null});");
    bezel_set_capabilities(0);
    bezel_set_mirror(pre.data);
    cfg->headless = 1;
    int64_t code = bezel_run(cfg, NULL, eval.len ? eval.data : "null",
                             shot.len ? shot.data : NULL, timeout ? (int)timeout : 30000);
    ClackString chrome = member(mirror_page.data, "chrome");
    size_t chrome_hits = 0;
    {
        ClackString err = clack_str_new(), ckey = str("collisions");
        ClackJson *cj = clack_json_parse(chrome, &err);
        ClackJson *arr = cj ? clack_json_object_get(cj, ckey) : NULL;
        if (arr) chrome_hits = clack_json_len(arr);
        if (cj) clack_json_free(cj);
        clack_str_drop(&err);
        clack_str_drop(&ckey);
    }
    if (chrome_hits > 0) {
        fprintf(stderr, "bezel: traffic-light collision detected (%zu) — reserve space with var(--bezel-safe-area-top) / var(--bezel-safe-area-left)\n",
                chrome_hits);
        if (!allow_chrome_overlap && code == 0) code = BEZEL_EXIT_FAILED;
    }
    const char *value = eval.len ? bezel_mirror_result() : NULL;
    if (!mirror_json) {
        if (value) puts(value);
        return code;
    }
    ClackString app = member(info.data, "name"), url = member(mirror_page.data, "url");
    ClackString view = member(mirror_page.data, "viewport"), png = bezel_quote(shot);
    printf("{\"ok\":%s,\"mirror\":true,\"app\":%s,\"url\":%s,\"viewport\":%s,\"eval\":%s,"
           "\"screenshot\":%s,\"denied_count\":%lld,\"effect_denied\":true,\"chrome\":%s}\n",
           code ? "false" : "true", app.data, url.data, view.data, value ? value : "null",
           shot.len && !code ? png.data : "null", (long long)mirror_denied, chrome.data);
    return code;
}

/* The [updates] section of an app's bezel.toml. */
void bezel_bridge_set_updates(ClackString name, ClackString repo, ClackString version) {
#ifdef BEZEL_UPDATE_NOTICE
    update_setup(name.data, repo.data, version.data);
#else
    (void)name; (void)repo; (void)version;
#endif
}

int64_t bezel_bridge_run(ClackString title, int64_t w, int64_t h, int64_t flags,
                         ClackString eval, ClackString shot, int64_t timeout) {
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.title = title.data;
    cfg.width = (int32_t)(want_w ? want_w : w);
    cfg.height = (int32_t)(want_h ? want_h : h);
    cfg.resizable = !!(flags & 1);
    cfg.frameless = !!(flags & 2);
    cfg.transparent = !!(flags & 4);
    cfg.vibrancy = !!(flags & 8);
    cfg.devtools = !!(flags & 16);
    cfg.headless = !!(flags & 32);
    if (!mirror && (mirror_json || allow_chrome_overlap || hot_css.len || hot_js.len || mirror_allow.len)) {
        fputs("bezel: mirror options need --mirror\n", stderr);
        return BEZEL_EXIT_FAILED;
    }
    bezel_set_ipc_handler(on_ipc, NULL);
    /* Headless and mirror runs never join, or disturb, the user's instance. */
    if (!mirror && !cfg.headless && instance_id.len) {
        int first = bezel_single_instance(instance_id.data, 0, NULL);
        if (!first) return BEZEL_EXIT_OK;
#if defined(__APPLE__) || defined(__linux__) || defined(_WIN32)
        if (first < 0) { /* two copies may damage the data of an app that asked for one */
            fputs("bezel: cannot tell whether the app is already running\n", stderr);
            return BEZEL_EXIT_FAILED;
        }
#endif
    }
#ifdef BEZEL_HAS_APP
    run_mode = mirror ? 2 : cfg.headless;
    if (atexit(on_stop)) return BEZEL_EXIT_FAILED;
    bezel_set_start_handler(on_start, NULL);
#ifdef _WIN32
    bezel_win_set_shutdown_handler(on_stop_hook, NULL);
#endif
#endif
    if (mirror) return mirror_run(&cfg, eval, shot, timeout);
#ifdef BEZEL_UPDATE_NOTICE
    if (!cfg.headless) update_start();
#endif
    return bezel_run(&cfg, NULL, eval.len ? eval.data : NULL,
                     shot.len ? shot.data : NULL, (int)timeout);
}

/* Where an app in a bundle keeps its fs_roots: started from the Finder it has
 * "/" as its working directory. Makes the folders, unless `look` is 1. "" when
 * this is no bundle. */
ClackString bezel_bundle_home(ClackString allowed, int64_t look) {
#ifdef __APPLE__
    char id[256], path[PATH_MAX];
    CFStringRef name = CFBundleGetIdentifier(CFBundleGetMainBundle());
    const char *home = getenv("HOME");
    char exe[PATH_MAX];
    uint32_t size = sizeof exe;
    if (!name || !home || *home != '/' || _NSGetExecutablePath(exe, &size) || !strstr(exe, ".app/Contents/MacOS/") ||
        !CFStringGetCString(name, id, sizeof id, kCFStringEncodingUTF8) || strchr(id, '/')) return clack_str_new();
    int n = snprintf(path, sizeof path, "%s/Library/Application Support/%s", home, id);
    if (n < 0 || (size_t)n >= sizeof path) return clack_str_new();
    if (look) return access(path, F_OK) == 0 ? str(path) : clack_str_new();
    ClackString error = clack_str_new();
    if (mkdir(path, 0700) && errno != EEXIST) fprintf(stderr, "bezel: cannot create %s\n", path);
    for (const char *line = allowed.data, *end; line && (end = strchr(line, '\n')); line = end + 1) {
        ClackString folder = str(path);
        clack_str_push_char(&folder, '/');
        for (const char *c = line; c < end; ++c) clack_str_push_char(&folder, *c);
        if (!clack_fs_create_dir_all(folder, &error)) fprintf(stderr, "bezel: cannot create %s\n", folder.data);
        clack_str_drop(&folder);
    }
    clack_str_drop(&error);
    return str(path);
#elif defined(__linux__)
    const char *id = getenv("BEZEL_BUNDLE_ID"); /* set by AppRun: this is a bundle */
#ifdef BEZEL_APP_ID
    if (id) id = BEZEL_APP_ID; /* and not that of an app that started this one */
#endif
    const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    char path[PATH_MAX];
    if (!id || !*id || strchr(id, '/') || strstr(id, "..")) return clack_str_new();
    int n = -1;
    if (xdg && xdg[0] == '/') n = snprintf(path, sizeof path, "%s/%s", xdg, id);
    else if (home && home[0] == '/') n = snprintf(path, sizeof path, "%s/.local/share/%s", home, id);
    if (n < 0 || (size_t)n >= sizeof path) return clack_str_new();
    if (look) return access(path, F_OK) == 0 ? str(path) : clack_str_new();
    ClackString error = clack_str_new();
    ClackString base = str(path);
    if (!clack_fs_create_dir_all(base, &error)) fprintf(stderr, "bezel: cannot create %s\n", path);
    clack_str_drop(&base);
    chmod(path, 0700);
    for (const char *line = allowed.data, *end; line && (end = strchr(line, '\n')); line = end + 1) {
        ClackString folder = str(path);
        clack_str_push_char(&folder, '/');
        for (const char *c = line; c < end; ++c) clack_str_push_char(&folder, *c);
        if (!clack_fs_create_dir_all(folder, &error)) fprintf(stderr, "bezel: cannot create %s\n", folder.data);
        clack_str_drop(&folder);
    }
    clack_str_drop(&error);
    return str(path);
#elif defined(_WIN32)
    char exe[MAX_PATH], dir[MAX_PATH], check[MAX_PATH + 32], path[MAX_PATH * 2];
    const char *base = getenv("LOCALAPPDATA");
    DWORD n = GetModuleFileNameA(NULL, exe, MAX_PATH);
    if (!base || !*base || !n || n >= MAX_PATH) return clack_str_new();
    snprintf(dir, sizeof dir, "%s", exe);
    char *slash = strrchr(dir, '\\');
    if (!slash) return clack_str_new();
    *slash = '\0';
    snprintf(check, sizeof check, "%s\\Uninstall.exe", dir);
    if (GetFileAttributesA(check) == INVALID_FILE_ATTRIBUTES) return clack_str_new();
    char *stem = slash + 1;
    char *dot = strrchr(stem, '.');
    if (dot) *dot = '\0';
    if (!*stem) return clack_str_new();
#ifdef BEZEL_APP_ID
    stem = (char *)BEZEL_APP_ID;
#endif
    int len = snprintf(path, sizeof path, "%s\\%s", base, stem);
    if (len < 0 || (size_t)len >= sizeof path) return clack_str_new();
    if (look) return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES ? str(path) : clack_str_new();
    CreateDirectoryA(path, NULL);
    ClackString error = clack_str_new();
    for (const char *line = allowed.data, *end; line && (end = strchr(line, '\n')); line = end + 1) {
        ClackString folder = str(path);
        clack_str_push_char(&folder, '\\');
        for (const char *c = line; c < end; ++c) clack_str_push_char(&folder, *c == '/' ? '\\' : *c);
        if (!clack_fs_create_dir_all(folder, &error)) fprintf(stderr, "bezel: cannot create %s\n", folder.data);
        clack_str_drop(&folder);
    }
    clack_str_drop(&error);
    return str(path);
#else
    (void)allowed; (void)look;
    return clack_str_new();
#endif
}

/* Reject symlinks before walking web/ or loading a config. */
int64_t bezel_file_kind(ClackString path) {
    if (!clean(path)) return -1;
#ifdef _WIN32
    DWORD a = GetFileAttributesA(path.data);
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_REPARSE_POINT)) return -1;
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? 2 : 1;
#else
    struct stat st;
    if (lstat(path.data, &st)) return -1;
    return S_ISDIR(st.st_mode) ? 2 : S_ISREG(st.st_mode) ? 1 : -1;
#endif
}

static int compare_names(const void *a, const void *b) {
    return strcmp(((const ClackString *)a)->data, ((const ClackString *)b)->data);
}
static ClackString sorted_names(ClackVec *names) {
    if (names->len) qsort(names->data, names->len, sizeof(ClackString), compare_names);
    ClackString s = str("[");
    for (size_t i = 0; i < names->len; ++i) {
        ClackString *name = (ClackString *)names->data + i;
        ClackString item = bezel_quote(*name);
        if (i) clack_str_push_char(&s, ',');
        clack_str_push_str(&s, item);
        clack_str_drop(&item);
        clack_str_drop(name);
    }
    clack_vec_drop(names);
    clack_str_push_char(&s, ']');
    return s;
}

#ifndef _WIN32
/* The policy engine has already required a segment-boundary root match.
 * Canonicalize the existing parent (including for new files), and *also*
 * walk from the app descriptor with O_NOFOLLOW, never following links
 * even if somebody replaces a component after realpath. */
static ClackString list_files(int fd) {
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return str("!directory unavailable"); }
    ClackVec names = clack_vec_new(sizeof(ClackString));
    struct dirent *ent;
    while ((ent = readdir(dir))) {
        struct stat st;
        if (fstatat(fd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) ||
            !S_ISREG(st.st_mode) || st.st_nlink != 1) continue;
        ClackString name = str(ent->d_name);
        clack_vec_push_raw(&names, &name);
    }
    closedir(dir);
    return sorted_names(&names);
}

ClackString bezel_scoped_file(int64_t op, ClackString path, ClackString content) {
    const char *denied = "!capability denied: unsafe or unavailable path";
    if (!clean(path) || !path.len || *path.data == '/' || (op != 16 && op != 32 && op != 64)) return str(denied);
    char *rel = strdup(path.data);
    if (!rel) return str(denied);
    char *leaf = strrchr(rel, '/');
    if (op != 64) {
        if (!leaf) { free(rel); return str(denied); }
        *leaf++ = 0;
    }
    char full[PATH_MAX], canonical[PATH_MAX];
    int n = snprintf(full, sizeof full, "%s/%s", app_dir.data, rel);
    if (n < 0 || (size_t)n >= sizeof full || !realpath(full, canonical) || strcmp(full, canonical)) {
        free(rel);
        return str(denied);
    }
    int dir = open(app_dir.data, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    char *state = NULL;
    for (char *p = strtok_r(rel, "/", &state); p && dir >= 0; p = strtok_r(NULL, "/", &state)) {
        int child = openat(dir, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(dir);
        dir = child;
    }
    if (dir < 0) { free(rel); return str(denied); }
    if (op == 64) { free(rel); return list_files(dir); }
    int flags = op == 32 ? O_WRONLY | O_CREAT : O_RDONLY;
    int fd = openat(dir, leaf, flags | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    close(dir);
    free(rel);
    if (fd < 0) return str(denied);
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1) {
        close(fd);
        return str(denied);
    }
    FILE *f = fdopen(fd, op == 32 ? "wb" : "rb");
    if (!f) { close(fd); return str(denied); }
    if (op == 32) {
        bool ok = !ftruncate(fd, 0) && fwrite(content.data, 1, content.len, f) == content.len;
        return str(!fclose(f) && ok ? "true" : "!write failed");
    }
    ClackString data = clack_str_new();
    char buf[8192];
    size_t len;
    while ((len = fread(buf, 1, sizeof buf, f))) clack_str_push_len(&data, buf, len);
    ClackString result = ferror(f) ? str("!read failed") : bezel_quote(data);
    fclose(f);
    clack_str_drop(&data);
    return result;
}
#else
/* Pin every directory without FILE_SHARE_DELETE and never traverse a reparse
 * point. Reject Win32 path aliases, alternate streams and device handles. */
ClackString bezel_scoped_file(int64_t op, ClackString path, ClackString content) {
    ClackString out = str("!capability denied: unsafe or unavailable path");
    if (!clean(path) || !path.len || (op != 16 && op != 32 && op != 64) || strpbrk(path.data, ":\\*?")) return out;
    HANDLE locks[128];
    int count = 0;
    ClackString full = clack_str_clone(app_dir), rel = clack_str_clone(path);
    char *p = rel.data;
    while (p) {
        char *next = strchr(p, '/');
        if (next) *next++ = 0;
        if (!*p || count == 128 || strchr(". ", p[strlen(p)-1])) goto end;
        clack_str_push_char(&full, '\\');
        clack_str_push_cstr(&full, p);
        bool dir = next || op == 64;
        HANDLE h = CreateFileA(full.data, dir ? FILE_LIST_DIRECTORY : op == 32 ? GENERIC_WRITE : GENERIC_READ,
            FILE_SHARE_READ, NULL, !dir && op == 32 ? OPEN_ALWAYS : OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h == INVALID_HANDLE_VALUE) goto end;
        locks[count++] = h;
        BY_HANDLE_FILE_INFORMATION st;
        if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &st) ||
            (st.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            dir != !!(st.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (!dir && st.nNumberOfLinks != 1)) goto end;
        p = next;
    }
    HANDLE h = locks[count-1];
    if (op == 64) {
        bool ok;
        ClackVec names = clack_fs_read_dir(full, &ok);
        if (ok) { clack_str_drop(&out); out = sorted_names(&names); }
    } else if (op == 32) {
        DWORD len;
        if (content.len <= MAXDWORD && SetEndOfFile(h) && WriteFile(h, content.data, (DWORD)content.len, &len, NULL) && len == content.len) {
            clack_str_drop(&out); out = str("true");
        }
    } else {
        ClackString data = clack_str_new();
        char buf[8192]; DWORD len;
        while (ReadFile(h, buf, sizeof buf, &len, NULL)) {
            if (!len) { clack_str_drop(&out); out = bezel_quote(data); break; }
            clack_str_push_len(&data, buf, len);
        }
        clack_str_drop(&data);
    }
end:
    while (count) CloseHandle(locks[--count]);
    clack_str_drop(&full); clack_str_drop(&rel);
    return out;
}
#endif

#ifdef BEZEL_BUNDLE
ClackString bezel_embedded_config(void) { return clack_str_from_len((const char *)config_bytes, sizeof config_bytes - 1); }
ClackString bezel_embedded_manifest(void) { return clack_str_from_len((const char *)manifest_bytes, sizeof manifest_bytes - 1); }
int64_t bezel_load_embedded(void) { return register_bundle(); }
ClackString bezel_stage(void) { return clack_str_new(); }
ClackString bezel_self(void) { return clack_str_new(); }
int64_t bezel_write_bundle(ClackString dst, ClackString config, ClackString manifest) { return -1; }
#else
ClackString bezel_embedded_config(void) { return clack_str_new(); }
ClackString bezel_embedded_manifest(void) { return clack_str_new(); }
int64_t bezel_load_embedded(void) { return -1; }
/* Real path of this program. argv[0] is just "bezel" when found on PATH. */
ClackString bezel_self(void) {
#ifdef _WIN32
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    return n && n < MAX_PATH ? str(path) : clack_str_new();
#else
#ifdef __APPLE__
    char link[4096];
    uint32_t size = sizeof link;
    if (_NSGetExecutablePath(link, &size)) return clack_str_new();
#else
    const char *link = "/proc/self/exe";
#endif
    char *path = realpath(link, NULL);
    ClackString out = path ? str(path) : clack_str_new();
    free(path);
    return out;
#endif
}
ClackString bezel_stage(void) {
#ifdef _WIN32
    char base[MAX_PATH], name[MAX_PATH];
    if (GetTempPathA(MAX_PATH, base) && GetTempFileNameA(base, "bzl", 0, name) &&
        DeleteFileA(name) && CreateDirectoryA(name, NULL)) return str(name);
    return clack_str_new();
#else
    char dir[] = "/tmp/bezel.XXXXXX";
    return mkdtemp(dir) ? str(dir) : clack_str_new();
#endif
}

/* The rest of this block serves `bezel update` in src/update.cl; built apps
 * have none of it. Windows has no terminal notice and no background check. */
int64_t bezel_tty(int64_t fd) {
#ifdef _WIN32
    (void)fd;
    return 0;
#else
    return isatty((int)fd) != 0;
#endif
}
/* Start a low-priority helper that outlives this command and its terminal. */
int64_t bezel_detach(ClackString program, ClackString a, ClackString b) {
#ifdef _WIN32
    (void)program; (void)a; (void)b;
    return -1;
#else
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid) {
        int status;
        return waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status) ? 0 : -1;
    }
    if (setsid() < 0) _exit(1);
    pid = fork();
    if (pid) _exit(pid < 0);
    int null = open("/dev/null", O_RDWR);
    if (null < 0 || dup2(null, 0) < 0 || dup2(null, 1) < 0 || dup2(null, 2) < 0 || chdir("/")) _exit(1);
    for (int fd = 3; fd < 256; ++fd) close(fd);
    setpriority(PRIO_PROCESS, 0, 10);
    execl(program.data, "bezel", a.data, b.data, (char *)NULL);
    _exit(127);
#endif
}
/* Lock a folder until bezel_unlock or the end of this process; two at most.
 * Tries are a tenth of a second apart. */
#ifndef _WIN32
static int locks[2] = {-1, -1};
#endif
int64_t bezel_lock(ClackString dir, int64_t tries) {
#ifdef _WIN32
    (void)dir; (void)tries;
    return 0;
#else
    int *fd = locks[0] < 0 ? &locks[0] : &locks[1];
    if (!clean(dir) || *fd >= 0) return -1;
    *fd = open(dir.data, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    while (*fd >= 0 && flock(*fd, LOCK_EX | LOCK_NB)) {
        struct timespec pause = {0, 100000000};
        if (--tries < 1) { close(*fd); *fd = -1; }
        else nanosleep(&pause, NULL);
    }
    return *fd < 0 ? -1 : 0;
#endif
}
int64_t bezel_unlock(void) {
#ifndef _WIN32
    for (int i = 1; i >= 0; --i) {
        if (locks[i] >= 0) close(locks[i]);
        locks[i] = -1;
    }
#endif
    return 0;
}
/* Two paths trade places in one step, or nothing changes. */
int64_t bezel_exchange(ClackString a, ClackString b) {
#ifdef __APPLE__
    return clean(a) && clean(b) ? renamex_np(a.data, b.data, RENAME_SWAP) : -1;
#elif defined(__linux__) && defined(SYS_renameat2)
    return clean(a) && clean(b) ? syscall(SYS_renameat2, AT_FDCWD, a.data, AT_FDCWD, b.data, 2 /* RENAME_EXCHANGE */) : -1;
#else
    (void)a; (void)b;
    return -1;
#endif
}
/* A new folder that only its owner can open. */
int64_t bezel_private_dir(ClackString path) {
#ifdef _WIN32
    (void)path;
    return -1;
#else
    return clean(path) ? mkdir(path.data, 0700) : -1;
#endif
}
/* 1 only if nothing is there; 0 also when we are not allowed to look. */
int64_t bezel_missing(ClackString path) {
    struct stat st;
    return clean(path) && stat(path.data, &st) && errno == ENOENT;
}
/* Seconds since the file changed, or -1. */
int64_t bezel_age(ClackString path) {
    struct stat st;
    return clean(path) && !stat(path.data, &st) ? (int64_t)(time(NULL) - st.st_mtime) : -1;
}
/* At most `limit` bytes without C0, DEL and UTF-8 C1 control codes. Line
 * breaks stay, and a character is never cut in half. */
ClackString bezel_plain(ClackString s, int64_t limit) {
    ClackString out = clack_str_new();
    for (size_t i = 0; i < s.len; ++i) {
        unsigned char c = (unsigned char)s.data[i];
        if ((int64_t)out.len >= limit || ((c & 0xC0) != 0x80 && (int64_t)out.len + 4 > limit)) break;
        if (c == 0xC2 && i + 1 < s.len && ((unsigned char)s.data[i + 1] & 0xE0) == 0x80) { ++i; continue; }
        if ((c >= 32 && c != 127) || c == '\n') clack_str_push_char(&out, (char)c);
    }
    return out;
}

/* 1 for a Mach-O program, 2 for one that is loaded into another (a library or
 * plug-in), 0 for anything else, object files included. */
int64_t bezel_program_kind(ClackString path) {
#ifdef __APPLE__
    uint32_t head[4] = {0};
    int fd = clean(path) ? open(path.data, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC) : -1;
    ssize_t n = fd < 0 ? 0 : pread(fd, head, sizeof head, 0);
    uint32_t arches = OSSwapBigToHostInt32(head[1]), type;
    /* Java classes start with the same number, then a version above 40. */
    if (n == sizeof head && (OSSwapBigToHostInt32(head[0]) == FAT_MAGIC || OSSwapBigToHostInt32(head[0]) == FAT_MAGIC_64) && arches && arches < 40) {
        bool wide = OSSwapBigToHostInt32(head[0]) == FAT_MAGIC_64;
        struct fat_arch a;
        struct fat_arch_64 b;
        off_t at = 0;
        if (wide && pread(fd, &b, sizeof b, 8) == sizeof b) at = (off_t)OSSwapBigToHostInt64(b.offset);
        if (!wide && pread(fd, &a, sizeof a, 8) == sizeof a) at = OSSwapBigToHostInt32(a.offset);
        n = at ? pread(fd, head, sizeof head, at) : 0;
    }
    if (fd >= 0) close(fd);
    if (n != sizeof head || (head[0] != MH_MAGIC_64 && head[0] != MH_MAGIC)) return 0;
    type = head[3];
    return type == MH_EXECUTE ? 1 : type == MH_DYLIB || type == MH_BUNDLE || type == MH_DYLINKER ? 2 : 0;
#elif defined(__linux__)
    unsigned char hdr[64] = {0};
    int fd = clean(path) ? open(path.data, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC) : -1;
    ssize_t n = fd < 0 ? 0 : pread(fd, hdr, sizeof hdr, 0);
    if (n < (ssize_t)sizeof(Elf64_Ehdr) || memcmp(hdr, ELFMAG, SELFMAG) != 0) {
        if (fd >= 0) close(fd);
        return 0;
    }
    int64_t kind = 0;
    if (hdr[EI_CLASS] == ELFCLASS64) {
        Elf64_Ehdr eh;
        memcpy(&eh, hdr, sizeof eh);
        if (eh.e_type == ET_EXEC) kind = 1;
        else if (eh.e_type == ET_DYN) {
            kind = 2;
            for (uint16_t i = 0; i < eh.e_phnum && i < 64; ++i) {
                Elf64_Phdr ph;
                if (pread(fd, &ph, sizeof ph, (off_t)(eh.e_phoff + (uint64_t)i * eh.e_phentsize)) != (ssize_t)sizeof ph) break;
                if (ph.p_type == PT_INTERP) { kind = 1; break; }
            }
        }
    } else if (hdr[EI_CLASS] == ELFCLASS32) {
        Elf32_Ehdr eh;
        memcpy(&eh, hdr, sizeof eh);
        if (eh.e_type == ET_EXEC) kind = 1;
        else if (eh.e_type == ET_DYN) {
            kind = 2;
            for (uint16_t i = 0; i < eh.e_phnum && i < 64; ++i) {
                Elf32_Phdr ph;
                if (pread(fd, &ph, sizeof ph, (off_t)(eh.e_phoff + (uint32_t)i * eh.e_phentsize)) != (ssize_t)sizeof ph) break;
                if (ph.p_type == PT_INTERP) { kind = 1; break; }
            }
        }
    }
    if (fd >= 0) close(fd);
    return kind;
#else
    (void)path;
    return 0;
#endif
}

/* Bytes as C. Compilers read a string literal in a fraction of the time and
 * memory that a list of numbers takes, which matters for a large frontend. All
 * but plain ASCII goes in as three octal digits, so nothing in an app's files
 * can end the literal. MSVC has a low limit on literals and gets numbers. */
static void array(FILE *f, const char *name, ClackString data) {
#ifndef _WIN32
    static const char digits[] = "01234567";
    fprintf(f, "static const unsigned char %s[] =\n\"", name);
    for (size_t i = 0; i < data.len; ++i) {
        unsigned char c = (unsigned char)data.data[i];
        if (i && !(i % 1024)) fputs("\"\n\"", f);
        if (c >= ' ' && c < 127 && c != '"' && c != '\\' && c != '?') {
            putc(c, f);
        } else {
            char escape[5] = { '\\', digits[c >> 6], digits[c >> 3 & 7], digits[c & 7], 0 };
            fputs(escape, f);
        }
    }
    fputs("\";\n", f);
#else
    fprintf(f, "static const unsigned char %s[] = {", name);
    for (size_t i = 0; i < data.len; ++i) {
        if (!(i % 32)) fputc('\n', f);
        fprintf(f, "%u,", (unsigned char)data.data[i]);
    }
    fputs("0};\n", f);
#endif
}
int64_t bezel_write_bundle(ClackString dst, ClackString config, ClackString manifest) {
    FILE *f = fopen(dst.data, "wb");
    if (!f) return -1;
    fputs("#define BEZEL_BUNDLE 1\n#ifndef _WIN32\n#define _DARWIN_C_SOURCE\n"
          "#define _POSIX_C_SOURCE 200809L\n#define _XOPEN_SOURCE 700\n#endif\n#include \"bezel_platform.h\"\n", f);
    array(f, "config_bytes", config);
    array(f, "manifest_bytes", manifest);
    int i = 0;
    for (Asset *a = assets; a; a = a->next, ++i) {
        char name[40];
        snprintf(name, sizeof name, "path_%d", i);
        array(f, name, a->path);
        snprintf(name, sizeof name, "data_%d", i);
        array(f, name, a->bytes);
    }
    fputs("static int register_bundle(void) {\n", f);
    for (int j = 0; j < i; ++j)
        fprintf(f, "if (bezel_register_asset((const char *)path_%d, data_%d, sizeof data_%d - 1, NULL)) return -1;\n", j, j, j);
    fputs("return 0; }\n#include \"bridge_impl.h\"\n", f);
    int bad = ferror(f);
    return fclose(f) || bad ? -1 : 0;
}
#endif

#ifdef __APPLE__
#pragma clang attribute pop
#endif
