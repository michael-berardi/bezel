/* SPDX-License-Identifier: Apache-2.0
 *
 * bezel_linux.c - Bezel platform layer for Linux (GTK 3 + WebKit2GTK 4.1).
 *
 * Build:  cc -O2 -Iplatform -c platform/linux/bezel_linux.c \
 *            $(pkg-config --cflags gtk+-3.0 webkit2gtk-4.1)
 * Link:   $(pkg-config --libs gtk+-3.0 webkit2gtk-4.1)
 *
 * Supports multi-window apps, per-window capabilities, custom page origins
 * (such as tauri://localhost), Range requests, large replies and raw bytes via
 * one-shot self-fetch, file drops with paths and coordinates, menus and
 * accelerators, system tray via dlopen'd Ayatana/AppIndicator (with a named
 * warning when absent), native file dialogs, clipboard, opener, media
 * permissions, single instance (Unix socket + flock), restart, resource paths,
 * headless automation, mirror mode and screenshots.
 *
 * Platform limits: `vibrancy` is accepted and tracked in state but Linux/GTK3
 * has no equivalent backdrop blur; `transparent` requires a compositor;
 * AppIndicator does not distinguish left vs right tray clicks separately from
 * its menu; headless mode still requires a display (X11, Wayland or Xvfb).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include <glib-unix.h>
#include <gtk/gtk.h>
#include <jsc/jsc.h>
#include <webkit2/webkit2.h>

#define BEZEL_PLATFORM_IMPLEMENTATION
#include "bezel_platform.h"

#define BZ_MAX_WINDOWS 24
#define BZ_INSTANCE_MAX (4u << 20)
#define BZ_RESTARTED "BEZEL_HEADLESS_RESTARTED"
#define BZ_NO_BYTES "this page cannot get raw bytes"
#define BZ_GONE "the value could not be fetched"

typedef struct BzPane {
    char *label;
    uint32_t serial;
    GtkWidget *window; /* GtkWindow or GtkOffscreenWindow */
    GtkWidget *vbox;
    GtkWidget *menubar;
    WebKitWebView *view;
    WebKitUserContentManager *content;
    char key[33]; /* starts every message of the top frame's bridge */
    GtkAccelGroup *accel;
    char *url;
    char *title;
    char *theme; /* NULL = system, "light", "dark" */
    char *material;
    char *material_state;
    int x, y;
    int width, height;
    int outer_w, outer_h;
    int min_w, min_h;
    int restore_x, restore_y, restore_w, restore_h;
    int level;
    int last_sent_x, last_sent_y, last_sent_w, last_sent_h;
    gboolean visible;
    gboolean focused;
    gboolean minimized;
    gboolean maximized;
    gboolean fullscreen;
    gboolean on_top;
    gboolean vibrancy;
    gboolean close_guard;
    gboolean file_drops;
    gboolean frameless;
    gboolean borderless;
    gboolean transparent;
    gboolean resizable;
    gboolean overlay_bar;
    gboolean no_fetch;
    gboolean quarantine;
    gboolean closed;
    gboolean is_main;
    /* File drop state */
    gboolean drag_entered;
    gboolean drag_entering;
    gboolean drag_dropping;
    int drag_x, drag_y;
    /* Web process crash tracking (max 3 per 60s) */
    gint64 crash_times[3];
    int crash_count;
} BzPane;

typedef struct BzBlob {
    uint32_t serial;
    uint8_t *data;
    size_t len;
    int bytes;
} BzBlob;

typedef struct BzMenuSpec {
    char *menu;
    char *id;
    char *title;
    guint keyval;
    GdkModifierType mods;
} BzMenuSpec;

typedef struct BzSyncCall {
    void (*fn)(void *);
    void *arg;
    GMutex mu;
    GCond cond;
    gboolean done;
    gboolean ran;
    guint source; /* the idle source that will run it */
} BzSyncCall;

/* Optional libayatana-appindicator3 / libappindicator3 via dlopen. */
typedef void *(*BzAiNewFn)(const char *id, const char *icon_name, int category);
typedef void (*BzAiSetStatusFn)(void *ind, int status);
typedef void (*BzAiSetMenuFn)(void *ind, GtkMenu *menu);
typedef void (*BzAiSetTitleFn)(void *ind, const char *title);
typedef void (*BzAiSetLabelFn)(void *ind, const char *label, const char *guide);
typedef void (*BzAiSetIconFullFn)(void *ind, const char *icon, const char *desc);
typedef void (*BzAiSetThemePathFn)(void *ind, const char *path);

static struct {
    gboolean tried;
    gboolean available;
    gboolean warned;
    void *handle;
    BzAiNewFn new_fn;
    BzAiSetStatusFn set_status;
    BzAiSetMenuFn set_menu;
    BzAiSetTitleFn set_title;
    BzAiSetLabelFn set_label;
    BzAiSetIconFullFn set_icon_full;
    BzAiSetThemePathFn set_theme_path;
} bz_ai;

typedef struct BzTrayState {
    gboolean active;
    char *icon;
    char *title;
    char *tooltip;
    char *menu_json; /* NULL = never set (default menu), "null" = no menu */
    gboolean has_menu_key;
    gboolean template_icon;
    gboolean menu_on_left;
    void *indicator;
    GtkWidget *gtk_menu;
    char *temp_icon_dir;
    char *temp_icon_file;
} BzTrayState;

static struct {
    GThread *main_thread;
    volatile gint ended;
    gboolean starting;
    gboolean running;
    gboolean stopping;
    gboolean started;
    gboolean has_tasks;
    gboolean tasks_pending;
    gboolean loaded;
    gboolean failed;
    gboolean no_dock;
    gboolean restart;
    int exit_code;
    int auto_exit_ms;
    guint deadline_id;
    BezelWindowConfig cfg;
    char *entry;
    char *eval_js;
    char *shot_path;
    char *main_options_json;
    char *menu_options_json;
    gboolean menu_window_close;
    GPtrArray *menu_items; /* BzMenuSpec* */
    WebKitWebContext *web_context;
    GPtrArray *panes;      /* BzPane* */
    uint32_t next_serial;
    GHashTable *blobs;     /* char* token -> BzBlob* */
    BezelWindowHandler window_handler;
    void *window_ctx;
    uint32_t media_mask;
    uint32_t media_asked;   /* devices the user was asked about */
    uint32_t media_granted; /* and allowed, until the app ends */
    GSList *media_queue;    /* WebKitPermissionRequest*, oldest first */
    GtkWidget *media_dialog;
    BzTrayState tray;
    GMutex tray_mu;
    /* Single instance */
    int instance_lock_fd;
    int instance_sock_fd;
    char instance_sock_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    guint instance_watch_id;
    GPtrArray *pending_instances; /* char* json */
    /* Sync call tracking so worker threads never hang after run ends */
    GMutex sync_mu;
    GSList *pending_sync;
} bz = {
    .menu_window_close = TRUE,
    .instance_lock_fd = -1,
    .instance_sock_fd = -1,
};

typedef struct BzShot {
    char *path;
    int state; /* 0 pending, 1 written, -1 failed */
    gboolean task;
    gboolean abandoned;
} BzShot;

/* Forward declarations */
static void bz_stop(int code);
static void bz_run_screenshot(void);
static void bz_apply_tray(void);
static void bz_deliver_instances(void);
static void bz_build_pane_menu(BzPane *pane);
static void bz_close_pane(BzPane *pane, gboolean force);
static BzPane *bz_find_pane_by_label(const char *label);
static BzPane *bz_find_pane_by_serial(uint32_t serial);
static BzPane *bz_find_pane_by_view(WebKitWebView *view);
static void bz_eval_on_pane(BzPane *pane, const char *js);
static void bz_drop_blobs(uint32_t serial);
static gboolean bz_parse_accel(const char *accel, guint *keyval,
                               GdkModifierType *mods);

static int bz_round(double v) { return (int)(v >= 0.0 ? v + 0.5 : v - 0.5); }

/* ---- random bytes & process helpers ------------------------------------ */

static void bz_random_hex(char *out, size_t nbytes)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t buf[32];
    size_t got = 0;
    if (nbytes > sizeof buf) nbytes = sizeof buf;
    while (got < nbytes) {
        ssize_t r = getrandom(buf + got, nbytes - got, 0);
        if (r > 0) {
            got += (size_t)r;
        } else if (errno != EINTR) {
            int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
            if (fd >= 0) {
                while (got < nbytes) {
                    r = read(fd, buf + got, nbytes - got);
                    if (r <= 0) break;
                    got += (size_t)r;
                }
                close(fd);
            }
            break;
        }
    }
    for (size_t i = 0; i < nbytes; i++) {
        out[i * 2] = hex[buf[i] >> 4];
        out[i * 2 + 1] = hex[buf[i] & 0x0f];
    }
    out[nbytes * 2] = '\0';
}

static char *bz_self_exe(void)
{
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return NULL;
    buf[n] = '\0';
    return g_strdup(buf);
}

static GPtrArray *bz_read_cmdline(void)
{
    GPtrArray *arr = g_ptr_array_new_with_free_func(g_free);
    gchar *data = NULL;
    gsize len = 0;
    if (g_file_get_contents("/proc/self/cmdline", &data, &len, NULL) && data) {
        gsize i = 0;
        while (i < len) {
            g_ptr_array_add(arr, g_strdup(data + i));
            i += strlen(data + i) + 1;
        }
        g_free(data);
    }
    return arr;
}

/* $APPDIR if this program is inside it. A program started from another
 * AppImage inherits that one's variables, which must not be used. */
static char *bz_own_appdir(void)
{
    const char *env = getenv("APPDIR");
    char *dir = env && env[0] == '/' ? realpath(env, NULL) : NULL;
    char *exe = bz_self_exe();
    size_t n = dir ? strlen(dir) : 0;
    char *own = n > 1 && exe && !strncmp(exe, dir, n) && exe[n] == '/'
                    ? g_strdup(dir)
                    : NULL;
    free(dir);
    g_free(exe);
    return own;
}

/* ---- main-thread dispatch ---------------------------------------------- */

static gboolean bz_is_main_thread(void)
{
    if (!bz.main_thread) return TRUE;
    return g_thread_self() == bz.main_thread;
}

static gboolean bz_sync_trampoline(gpointer data)
{
    BzSyncCall *call = data;
    gboolean run_it = FALSE;

    g_mutex_lock(&bz.sync_mu);
    if (g_slist_find(bz.pending_sync, call)) {
        bz.pending_sync = g_slist_remove(bz.pending_sync, call);
        run_it = !g_atomic_int_get(&bz.ended);
    }
    g_mutex_unlock(&bz.sync_mu);

    if (run_it) {
        call->fn(call->arg);
        call->ran = TRUE;
    }

    g_mutex_lock(&call->mu);
    call->done = TRUE;
    g_cond_signal(&call->cond);
    g_mutex_unlock(&call->mu);
    return G_SOURCE_REMOVE;
}

static void bz_abort_pending_sync(void)
{
    g_mutex_lock(&bz.sync_mu);
    GSList *list = bz.pending_sync;
    bz.pending_sync = NULL;
    g_mutex_unlock(&bz.sync_mu);

    for (GSList *it = list; it; it = it->next) {
        BzSyncCall *call = it->data;
        /* `call` is on the waiting thread's stack: a later run must not
         * find it. */
        g_source_remove(call->source);
        g_mutex_lock(&call->mu);
        call->done = TRUE;
        g_cond_signal(&call->cond);
        g_mutex_unlock(&call->mu);
    }
    g_slist_free(list);
}

/* Runs fn on the main thread synchronously. Returns TRUE if fn ran, FALSE if
 * the run loop has already ended. */
static gboolean bz_on_main_sync(void (*fn)(void *), void *arg)
{
    if (bz_is_main_thread()) {
        if (g_atomic_int_get(&bz.ended)) return FALSE;
        fn(arg);
        return TRUE;
    }
    if (g_atomic_int_get(&bz.ended)) return FALSE;
    if (!bz.running && !bz.starting) return FALSE;

    BzSyncCall call;
    memset(&call, 0, sizeof call);
    call.fn = fn;
    call.arg = arg;
    g_mutex_init(&call.mu);
    g_cond_init(&call.cond);

    g_mutex_lock(&bz.sync_mu);
    if (g_atomic_int_get(&bz.ended) || (!bz.running && !bz.starting)) {
        g_mutex_unlock(&bz.sync_mu);
        g_mutex_clear(&call.mu);
        g_cond_clear(&call.cond);
        return FALSE;
    }
    bz.pending_sync = g_slist_prepend(bz.pending_sync, &call);
    call.source = g_idle_add_full(G_PRIORITY_HIGH_IDLE, bz_sync_trampoline,
                                  &call, NULL);
    g_mutex_unlock(&bz.sync_mu);

    g_mutex_lock(&call.mu);
    while (!call.done) g_cond_wait(&call.cond, &call.mu);
    g_mutex_unlock(&call.mu);

    gboolean ran = call.ran;
    g_mutex_clear(&call.mu);
    g_cond_clear(&call.cond);
    return ran;
}

/* ---- JSON helpers (pure C11 over bezel__json_*) ------------------------ */

static gboolean bz_json_is_object(const char *json)
{
    if (!json || !bezel__json_valid(json)) return FALSE;
    return *bezel__json_ws(json) == '{';
}

static gboolean bz_json_has(const char *obj, const char *key)
{
    return obj && bezel__json_field(obj, key, NULL) != NULL;
}

static gboolean bz_json_is_null(const char *obj, const char *key)
{
    const char *v = obj ? bezel__json_field(obj, key, NULL) : NULL;
    return v && !strncmp(v, "null", 4);
}

static char *bz_json_str(const char *obj, const char *key)
{
    if (!obj) return NULL;
    char *raw = bezel__json_get_string(obj, key);
    if (!raw) return NULL;
    char *dup = g_strdup(raw);
    free(raw);
    return dup;
}

static gboolean bz_json_num(const char *obj, const char *key, double *out)
{
    const char *v = obj ? bezel__json_field(obj, key, NULL) : NULL;
    if (!v || (*v != '-' && !(*v >= '0' && *v <= '9'))) return FALSE;
    if (out) *out = g_ascii_strtod(v, NULL);
    return TRUE;
}

static gboolean bz_json_bool(const char *obj, const char *key,
                             gboolean fallback)
{
    const char *v = obj ? bezel__json_field(obj, key, NULL) : NULL;
    if (!v) return fallback;
    if (!strncmp(v, "true", 4)) return TRUE;
    if (!strncmp(v, "false", 5)) return FALSE;
    return fallback;
}

static char *bz_json_raw(const char *obj, const char *key)
{
    const char *end = NULL;
    const char *v = obj ? bezel__json_field(obj, key, &end) : NULL;
    if (!v || !end) return NULL;
    return g_strndup(v, (gsize)(end - v));
}

typedef gboolean (*BzJsonKvCb)(const char *key, const char *val,
                               const char *val_end, void *ctx);

static gboolean bz_json_obj_each(const char *obj, BzJsonKvCb cb, void *ctx)
{
    if (!obj) return FALSE;
    const char *p = bezel__json_ws(obj);
    if (*p != '{') return FALSE;
    p = bezel__json_ws(p + 1);
    if (*p == '}') return TRUE;
    for (;;) {
        if (*p != '"') return FALSE;
        char *key = bezel__json_decode_string(p);
        p = bezel__json_skip_string(p);
        if (!key || !p) {
            free(key);
            return FALSE;
        }
        p = bezel__json_ws(p);
        if (*p++ != ':') {
            free(key);
            return FALSE;
        }
        const char *v = bezel__json_ws(p);
        const char *ve = bezel__json_skip_value(v, 0);
        if (!ve) {
            free(key);
            return FALSE;
        }
        gboolean cont = cb(key, v, ve, ctx);
        free(key);
        if (!cont) return FALSE;
        p = bezel__json_ws(ve);
        if (*p == '}') return TRUE;
        if (*p++ != ',') return FALSE;
        p = bezel__json_ws(p);
    }
}

typedef gboolean (*BzJsonElemCb)(const char *val, const char *val_end,
                                 void *ctx);

static gboolean bz_json_arr_each(const char *arr, BzJsonElemCb cb, void *ctx)
{
    if (!arr) return FALSE;
    const char *p = bezel__json_ws(arr);
    if (*p != '[') return FALSE;
    p = bezel__json_ws(p + 1);
    if (*p == ']') return TRUE;
    for (;;) {
        const char *v = bezel__json_ws(p);
        const char *ve = bezel__json_skip_value(v, 0);
        if (!ve) return FALSE;
        if (!cb(v, ve, ctx)) return FALSE;
        p = bezel__json_ws(ve);
        if (*p == ']') return TRUE;
        if (*p++ != ',') return FALSE;
    }
}

static void bz_buf_kv_str(BezelBuf *b, const char *k, const char *v, int first)
{
    if (!first) bezel__buf_str(b, ",");
    bezel__buf_json_str(b, k);
    bezel__buf_str(b, ":");
    bezel__buf_json_str(b, v ? v : "");
}

static void bz_buf_kv_int(BezelBuf *b, const char *k, long long v, int first)
{
    char n[32];
    if (!first) bezel__buf_str(b, ",");
    bezel__buf_json_str(b, k);
    snprintf(n, sizeof n, ":%lld", v);
    bezel__buf_str(b, n);
}

static void bz_buf_kv_bool(BezelBuf *b, const char *k, gboolean v, int first)
{
    if (!first) bezel__buf_str(b, ",");
    bezel__buf_json_str(b, k);
    bezel__buf_str(b, v ? ":true" : ":false");
}

/* ---- window options & materials validation ----------------------------- */

static gboolean bz_material_valid(const char *name)
{
    static const char *const mats[] = {
        "titlebar", "selection", "menu", "popover", "sidebar", "headerView",
        "sheet", "windowBackground", "hudWindow", "fullScreenUI", "tooltip",
        "contentBackground", "underWindowBackground", "underPageBackground",
    };
    if (!name) return FALSE;
    for (size_t i = 0; i < G_N_ELEMENTS(mats); i++)
        if (!strcmp(name, mats[i])) return TRUE;
    return FALSE;
}

static gboolean bz_material_state_valid(const char *name)
{
    return name && (!strcmp(name, "followsWindow") ||
                    !strcmp(name, "active") || !strcmp(name, "inactive"));
}

static const char *bz_option_problem(const char *o)
{
    double level = 0;
    if (!o) return NULL;
    if (bz_json_num(o, "level", &level)) {
        if (!(level >= 0.0 && level <= 25.0))
            return "level is a number from 0 to 25";
    }
    char *vib = bz_json_str(o, "vibrancy");
    if (vib) {
        gboolean ok = bz_material_valid(vib);
        g_free(vib);
        if (!ok) return "unknown window material";
    }
    char *vs = bz_json_str(o, "vibrancyState");
    if (vs) {
        gboolean ok = bz_material_state_valid(vs);
        g_free(vs);
        if (!ok) return "vibrancyState is followsWindow, active or inactive";
    }
    return NULL;
}

static gboolean bz_wants_material(const char *o, gboolean fallback)
{
    if (!o) return fallback;
    char *s = bz_json_str(o, "vibrancy");
    if (s) {
        g_free(s);
        return TRUE;
    }
    return bz_json_bool(o, "vibrancy", fallback);
}

/* ---- scheme & large values / raw bytes --------------------------------- */

static void bz_scheme_name(char *out, size_t size)
{
    const char *origin = bezel__origin();
    size_t n = strcspn(origin, ":");
    if (n >= size) n = size - 1;
    memcpy(out, origin, n);
    out[n] = '\0';
}

static void bz_blob_free(gpointer p)
{
    BzBlob *b = p;
    if (!b) return;
    g_free(b->data);
    g_free(b);
}

static void bz_drop_blobs(uint32_t serial)
{
    if (!bz.blobs) return;
    GHashTableIter iter;
    gpointer k, v;
    g_hash_table_iter_init(&iter, bz.blobs);
    while (g_hash_table_iter_next(&iter, &k, &v)) {
        BzBlob *b = v;
        if (b->serial == serial) g_hash_table_iter_remove(&iter);
    }
}

typedef struct BzBlobEvalCtx {
    char *token;
} BzBlobEvalCtx;

static void bz_blob_eval_done(GObject *src, GAsyncResult *res, gpointer data)
{
    BzBlobEvalCtx *ctx = data;
    GError *err = NULL;
    gboolean taken = FALSE;
#if WEBKIT_CHECK_VERSION(2, 40, 0)
    JSCValue *val = webkit_web_view_evaluate_javascript_finish(
        WEBKIT_WEB_VIEW(src), res, &err);
    if (val) {
        taken = jsc_value_is_boolean(val) && jsc_value_to_boolean(val);
        g_object_unref(val);
    }
#else
    WebKitJavascriptResult *jr =
        webkit_web_view_run_javascript_finish(WEBKIT_WEB_VIEW(src), res, &err);
    if (jr) {
        JSCValue *val = webkit_javascript_result_get_js_value(jr);
        taken = val && jsc_value_is_boolean(val) && jsc_value_to_boolean(val);
        webkit_javascript_result_unref(jr);
    }
#endif
    g_clear_error(&err);
    if (ctx->token && !taken && bz.blobs)
        g_hash_table_remove(bz.blobs, ctx->token);
    g_free(ctx->token);
    g_free(ctx);
}

typedef struct BzSendJob {
    uint32_t serial;
    char *head;
    uint8_t *data;
    size_t len;
    int bytes;
} BzSendJob;

static gboolean bz_send_body_idle(gpointer arg)
{
    BzSendJob *job = arg;
    BzPane *pane = bz_find_pane_by_serial(job->serial);
    if (!pane || !pane->view || bz.stopping) {
        g_free(job->head);
        g_free(job->data);
        g_free(job);
        return G_SOURCE_REMOVE;
    }
    const char *uri = webkit_web_view_get_uri(pane->view);
    char *token = NULL;
    BezelBuf js = { NULL, 0, 0, 0 };
    bezel__buf_str(&js, job->head);
    bezel__buf_str(&js, "function(){return(");

    if (!pane->no_fetch && uri && bezel__has_origin(uri, bezel__origin())) {
        char hex[33];
        bz_random_hex(hex, 16);
        token = g_strdup(hex);
        BzBlob *blob = g_new0(BzBlob, 1);
        blob->serial = job->serial;
        blob->data = job->data;
        blob->len = job->len;
        blob->bytes = job->bytes;
        job->data = NULL; /* ownership transferred to blob */
        if (!bz.blobs)
            bz.blobs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                             bz_blob_free);
        g_hash_table_insert(bz.blobs, g_strdup(token), blob);
        bezel__buf_str(&js, "window.__bezel._f('");
        bezel__buf_str(&js, bezel__origin());
        bezel__buf_str(&js, "/__bezel/");
        bezel__buf_str(&js, token);
        bezel__buf_str(&js, job->bytes ? "',1)" : "',0)");
    } else if (!job->bytes && job->data &&
               g_utf8_validate((const char *)job->data, (gssize)job->len, NULL)) {
        bezel__buf_put(&js, (const char *)job->data, job->len);
    } else {
        bezel__buf_str(&js, "Promise.reject(new Error('");
        bezel__buf_str(&js, job->bytes ? BZ_NO_BYTES : BZ_GONE);
        bezel__buf_str(&js, "'))");
    }
    bezel__buf_str(&js, ")});");

    char *script = bezel__buf_take(&js);
    if (script) {
        BzBlobEvalCtx *ectx = g_new0(BzBlobEvalCtx, 1);
        ectx->token = token; /* ownership transferred */
        token = NULL;
#if WEBKIT_CHECK_VERSION(2, 40, 0)
        webkit_web_view_evaluate_javascript(pane->view, script, -1, NULL, NULL,
                                            NULL, bz_blob_eval_done, ectx);
#else
        webkit_web_view_run_javascript(pane->view, script, NULL,
                                       bz_blob_eval_done, ectx);
#endif
        free(script);
    }
    if (token) {
        if (bz.blobs) g_hash_table_remove(bz.blobs, token);
        g_free(token);
    }
    g_free(job->head);
    g_free(job->data);
    g_free(job);
    return G_SOURCE_REMOVE;
}

static int bz_send_data(uint32_t serial, const char *head, const void *data,
                        size_t len, int bytes)
{
    if (!head || (!data && len) || g_atomic_int_get(&bz.ended)) return -1;
    BzSendJob *job = g_new0(BzSendJob, 1);
    job->serial = serial ? serial : 1;
    job->head = g_strdup(head);
    if (len) {
        job->data = g_malloc(len + 1);
        memcpy(job->data, data, len);
        job->data[len] = '\0';
    } else {
        job->data = g_malloc0(1);
    }
    job->len = len;
    job->bytes = bytes;
    g_idle_add(bz_send_body_idle, job);
    return 0;
}

static char *bz_take_data(uint32_t serial, const char *payload)
{
    char *url = bezel__json_decode_string(payload);
    const char *slash = url ? strrchr(url, '/') : NULL;
    const char *token = slash ? slash + 1 : "";
    BzPane *pane = bz_find_pane_by_serial(serial ? serial : 1);
    BzBlob *blob = (bz.blobs && *token) ? g_hash_table_lookup(bz.blobs, token)
                                        : NULL;
    if (!pane || !blob || blob->serial != pane->serial) {
        free(url);
        return bezel_ipc_error(BZ_GONE);
    }
    pane->no_fetch = TRUE;
    int is_bytes = blob->bytes;
    char *out = NULL;
    if (!is_bytes && blob->data &&
        g_utf8_validate((const char *)blob->data, (gssize)blob->len, NULL)) {
        out = bezel_alloc(blob->len + 1);
        if (out) {
            memcpy(out, blob->data, blob->len);
            out[blob->len] = '\0';
        }
    }
    g_hash_table_remove(bz.blobs, token);
    free(url);
    if (is_bytes) return bezel_ipc_error(BZ_NO_BYTES);
    return out ? out : bezel_ipc_error(BZ_GONE);
}

/* ---- events ------------------------------------------------------------ */

/* The app's handler may close any window: after this call, look a pane up
 * again by its serial before using it. */
static gboolean bz_notify(BzPane *pane, const char *event, const char *json,
                          gboolean page)
{
    const char *payload = json ? json : "{}";
    uint32_t serial = pane ? pane->serial : 0;
    char *label = g_strdup(pane ? pane->label : "main");
    gboolean refused = bz.window_handler &&
                       bz.window_handler(label, event, payload,
                                         bz.window_ctx) != 0;
    g_free(label);
    pane = bz_find_pane_by_serial(serial);
    if (page && !refused && !bz.stopping && pane && pane->view) {
        char evname[160];
        snprintf(evname, sizeof evname, "bezel:%s", event);
        char *js = bezel__event_js(evname, payload);
        if (js) {
            bz_eval_on_pane(pane, js);
            bezel_free(js);
        }
    }
    return refused;
}

static void bz_window_event(BzPane *pane, const char *event, const char *json)
{
    if (!pane || bz.stopping) return;
    gboolean page =
        (bezel__caps_for(pane->label) & BEZEL_CAP_WINDOW_CONTROL) != 0;
    bz_notify(pane, event, json, page);
}

static const char *bz_pane_theme(BzPane *pane)
{
    if (pane && pane->theme) return pane->theme;
    GtkSettings *s = gtk_settings_get_default();
    if (s) {
        gboolean dark = FALSE;
        g_object_get(s, "gtk-application-prefer-dark-theme", &dark, NULL);
        if (dark) return "dark";
        char *theme_name = NULL;
        g_object_get(s, "gtk-theme-name", &theme_name, NULL);
        gboolean is_dark = theme_name && strcasestr(theme_name, "dark") != NULL;
        g_free(theme_name);
        if (is_dark) return "dark";
    }
    return "light";
}

/* ---- monitors & pane lookups ------------------------------------------- */

static BzPane *bz_find_pane_by_label(const char *label)
{
    const char *want = (label && *label) ? label : "main";
    if (!bz.panes) return NULL;
    for (guint i = 0; i < bz.panes->len; i++) {
        BzPane *p = g_ptr_array_index(bz.panes, i);
        if (!strcmp(p->label, want)) return p;
    }
    return NULL;
}

static BzPane *bz_find_pane_by_serial(uint32_t serial)
{
    if (!bz.panes) return NULL;
    for (guint i = 0; i < bz.panes->len; i++) {
        BzPane *p = g_ptr_array_index(bz.panes, i);
        if (p->serial == serial) return p;
    }
    return NULL;
}

static BzPane *bz_find_pane_by_view(WebKitWebView *view)
{
    if (!bz.panes || !view) return NULL;
    for (guint i = 0; i < bz.panes->len; i++) {
        BzPane *p = g_ptr_array_index(bz.panes, i);
        if (p->view == view) return p;
    }
    return NULL;
}

static GdkMonitor *bz_primary_monitor(void)
{
    GdkDisplay *disp = gdk_display_get_default();
    if (!disp) return NULL;
    GdkMonitor *mon = gdk_display_get_primary_monitor(disp);
    if (!mon && gdk_display_get_n_monitors(disp) > 0)
        mon = gdk_display_get_monitor(disp, 0);
    return mon;
}

static GdkMonitor *bz_pane_monitor(BzPane *pane)
{
    GdkDisplay *disp = gdk_display_get_default();
    if (!disp) return NULL;
    if (pane && pane->window && !bezel__g.headless) {
        GdkWindow *gw = gtk_widget_get_window(pane->window);
        if (gw) {
            GdkMonitor *m = gdk_display_get_monitor_at_window(disp, gw);
            if (m) return m;
        }
    }
    return bz_primary_monitor();
}

static void bz_monitor_workarea(GdkMonitor *mon, GdkRectangle *wa)
{
    if (mon) {
        gdk_monitor_get_workarea(mon, wa);
        if (wa->width <= 0 || wa->height <= 0)
            gdk_monitor_get_geometry(mon, wa);
    } else {
        wa->x = 0;
        wa->y = 0;
        wa->width = 1280;
        wa->height = 800;
    }
}

static void bz_append_rect(BezelBuf *b, const GdkRectangle *r)
{
    bezel__buf_str(b, "{");
    bz_buf_kv_int(b, "x", r->x, 1);
    bz_buf_kv_int(b, "y", r->y, 0);
    bz_buf_kv_int(b, "width", r->width, 0);
    bz_buf_kv_int(b, "height", r->height, 0);
    bezel__buf_str(b, "}");
}

static void bz_append_monitor(BezelBuf *b, GdkMonitor *mon, gboolean primary,
                              int include_current, gboolean current)
{
    GdkRectangle geom = { 0, 0, 1280, 800 };
    GdkRectangle wa = { 0, 0, 1280, 800 };
    const char *name = "";
    int scale = 1;
    if (mon) {
        gdk_monitor_get_geometry(mon, &geom);
        bz_monitor_workarea(mon, &wa);
        name = gdk_monitor_get_model(mon);
        if (!name) name = "";
        scale = gdk_monitor_get_scale_factor(mon);
        if (scale < 1) scale = 1;
    }
    bezel__buf_str(b, "{");
    bz_buf_kv_int(b, "x", geom.x, 1);
    bz_buf_kv_int(b, "y", geom.y, 0);
    bz_buf_kv_int(b, "width", geom.width, 0);
    bz_buf_kv_int(b, "height", geom.height, 0);
    bz_buf_kv_str(b, "name", name, 0);
    bezel__buf_str(b, ",\"workArea\":");
    bz_append_rect(b, &wa);
    bz_buf_kv_int(b, "scaleFactor", scale, 0);
    bz_buf_kv_bool(b, "primary", primary, 0);
    if (include_current) bz_buf_kv_bool(b, "current", current, 0);
    bezel__buf_str(b, "}");
}

static char *bz_state_json(BzPane *p)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    int x = p->x, y = p->y, w = p->width, h = p->height;
    int ow = p->outer_w > 0 ? p->outer_w : w;
    int oh = p->outer_h > 0 ? p->outer_h : h;
    gboolean focused = p->focused;
    int scale = 1;

    if (!bezel__g.headless && p->window && GTK_IS_WINDOW(p->window)) {
        if (gtk_widget_get_visible(p->window)) {
            gtk_window_get_position(GTK_WINDOW(p->window), &x, &y);
            gtk_window_get_size(GTK_WINDOW(p->window), &ow, &oh);
            if (p->view) {
                GtkAllocation alloc;
                gtk_widget_get_allocation(GTK_WIDGET(p->view), &alloc);
                if (alloc.width > 0 && alloc.height > 0) {
                    w = alloc.width;
                    h = alloc.height;
                }
            }
        }
        focused = gtk_window_is_active(GTK_WINDOW(p->window));
        scale = gtk_widget_get_scale_factor(p->window);
        if (scale < 1) scale = 1;
    }

    const char *uri = p->view ? webkit_web_view_get_uri(p->view) : NULL;
    if (!uri) uri = p->url ? p->url : "";
    GdkMonitor *mon = bz_pane_monitor(p);
    GdkMonitor *prim = bz_primary_monitor();

    bezel__buf_str(&b, "{");
    bz_buf_kv_str(&b, "label", p->label, 1);
    bz_buf_kv_str(&b, "title", p->title ? p->title : "", 0);
    bz_buf_kv_str(&b, "url", uri, 0);
    bz_buf_kv_int(&b, "x", x, 0);
    bz_buf_kv_int(&b, "y", y, 0);
    bz_buf_kv_int(&b, "width", w, 0);
    bz_buf_kv_int(&b, "height", h, 0);
    bz_buf_kv_int(&b, "outerWidth", ow, 0);
    bz_buf_kv_int(&b, "outerHeight", oh, 0);
    bz_buf_kv_int(&b, "scaleFactor", scale, 0);
    bz_buf_kv_bool(&b, "visible", p->visible, 0);
    bz_buf_kv_bool(&b, "focused", focused, 0);
    bz_buf_kv_bool(&b, "minimized", p->minimized, 0);
    bz_buf_kv_bool(&b, "maximized", p->maximized, 0);
    bz_buf_kv_bool(&b, "fullscreen", p->fullscreen, 0);
    bz_buf_kv_bool(&b, "alwaysOnTop", p->on_top, 0);
    bz_buf_kv_int(&b, "level", p->level, 0);
    bz_buf_kv_bool(&b, "vibrancy", p->vibrancy, 0);
    bz_buf_kv_bool(&b, "closeGuard", p->close_guard, 0);
    bz_buf_kv_str(&b, "theme", bz_pane_theme(p), 0);
    bz_buf_kv_int(&b, "titleBarInset", 0, 0);
    bezel__buf_str(&b, ",\"monitor\":");
    bz_append_monitor(&b, mon, mon == prim, 0, FALSE);
    if (p->vibrancy && p->material)
        bz_buf_kv_str(&b, "material", p->material, 0);
    bezel__buf_str(&b, "}");
    return bezel__buf_take(&b);
}

static char *bz_monitors_json(BzPane *pane)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    GdkDisplay *disp = gdk_display_get_default();
    GdkMonitor *prim = bz_primary_monitor();
    GdkMonitor *here = bz_pane_monitor(pane);
    int n = disp ? gdk_display_get_n_monitors(disp) : 0;

    bezel__buf_str(&b, "[");
    if (n <= 0) {
        bz_append_monitor(&b, NULL, TRUE, 1, TRUE);
    } else {
        for (int i = 0; i < n; i++) {
            GdkMonitor *m = gdk_display_get_monitor(disp, i);
            if (i) bezel__buf_str(&b, ",");
            bz_append_monitor(&b, m, m == prim, 1, m == here);
        }
    }
    bezel__buf_str(&b, "]");
    return bezel__buf_take(&b);
}

/* ---- WebKit evaluation & URL policy ------------------------------------ */

static void bz_eval_on_pane(BzPane *pane, const char *js)
{
    if (!pane || !pane->view || !js) return;
#if WEBKIT_CHECK_VERSION(2, 40, 0)
    webkit_web_view_evaluate_javascript(pane->view, js, -1, NULL, NULL, NULL,
                                        NULL, NULL);
#else
    webkit_web_view_run_javascript(pane->view, js, NULL, NULL, NULL);
#endif
}

static gboolean bz_uri_allowed(const char *uri)
{
    return uri && (bezel__origin_trusted(uri) || !strcmp(uri, "about:blank"));
}

static gboolean bz_url_external_valid(const char *uri)
{
    return uri && (g_str_has_prefix(uri, "https://") ||
                   g_str_has_prefix(uri, "http://") ||
                   g_str_has_prefix(uri, "mailto:") ||
                   g_str_has_prefix(uri, "tel:"));
}

static gboolean bz_open_external(const char *uri)
{
    if (!bz_url_external_valid(uri)) return FALSE;
    if (bezel__g.headless) return TRUE;
    BzPane *main_pane = bz_find_pane_by_label("main");
    GtkWindow *parent = (main_pane && main_pane->window &&
                         GTK_IS_WINDOW(main_pane->window))
                            ? GTK_WINDOW(main_pane->window)
                            : NULL;
    GError *err = NULL;
    if (gtk_show_uri_on_window(parent, uri, GDK_CURRENT_TIME, &err))
        return TRUE;
    g_clear_error(&err);
    char *argv[] = { "/usr/bin/xdg-open", (char *)uri, NULL };
    return g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL,
                         NULL, NULL);
}

/* ---- URI scheme handler (assets, Range, CSP, one-shot blobs) ----------- */

static void bz_finish_scheme_error(WebKitURISchemeRequest *request, int status,
                                   const char *uri)
{
    GError *error = g_error_new(
        G_IO_ERROR,
        status == 404 ? G_IO_ERROR_NOT_FOUND : G_IO_ERROR_INVALID_ARGUMENT,
        "%d %s", status, uri ? uri : "");
    if (bezel__g.diag || (bz.entry && !g_strcmp0(uri, bz.entry)))
        g_printerr("[bezel:asset] %d %s\n", status, uri ? uri : "");
    webkit_uri_scheme_request_finish_error(request, error);
    g_error_free(error);
}

static void bz_on_scheme(WebKitURISchemeRequest *request, gpointer data)
{
    (void)data;
    const char *uri = webkit_uri_scheme_request_get_uri(request);
    const char *method = "GET";
    const char *origin = bezel__origin();
    size_t olen = strlen(origin);

#if WEBKIT_CHECK_VERSION(2, 36, 0)
    method = webkit_uri_scheme_request_get_http_method(request);
#endif

    /* One-shot large reply / raw bytes fetch: <origin>/__bezel/<token> */
    if (uri && !strncmp(uri, origin, olen) &&
        !strncmp(uri + olen, "/__bezel/", 9)) {
        const char *token = uri + olen + 9;
        WebKitWebView *rv = webkit_uri_scheme_request_get_web_view(request);
        BzPane *pane = bz_find_pane_by_view(rv);
        BzBlob *blob = (bz.blobs && pane) ? g_hash_table_lookup(bz.blobs, token)
                                          : NULL;
        if (!blob || blob->serial != pane->serial ||
            (g_strcmp0(method, "GET") && g_strcmp0(method, "HEAD"))) {
            /* Return an HTTP 404 response so fetch() sees r.status === 404. */
#if WEBKIT_CHECK_VERSION(2, 36, 0)
            GInputStream *empty = g_memory_input_stream_new();
            WebKitURISchemeResponse *resp =
                webkit_uri_scheme_response_new(empty, 0);
            webkit_uri_scheme_response_set_status(resp, 404, "Not Found");
            webkit_uri_scheme_response_set_content_type(resp, "text/plain");
            webkit_uri_scheme_request_finish_with_response(request, resp);
            g_object_unref(resp);
            g_object_unref(empty);
#else
            bz_finish_scheme_error(request, 404, uri);
#endif
            return;
        }
        uint8_t *buf = blob->data;
        size_t len = blob->len;
        const char *mime = blob->bytes ? "application/octet-stream"
                                       : "application/json";
        blob->data = NULL; /* transfer ownership to stream */
        g_hash_table_remove(bz.blobs, token);
        GInputStream *stream =
            g_memory_input_stream_new_from_data(buf, (gssize)len, g_free);
#if WEBKIT_CHECK_VERSION(2, 36, 0)
        WebKitURISchemeResponse *resp =
            webkit_uri_scheme_response_new(stream, (gint64)len);
        SoupMessageHeaders *headers =
            soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
        soup_message_headers_append(headers, "Content-Type", mime);
        soup_message_headers_append(headers, "Cache-Control", "no-store");
        soup_message_headers_append(headers, "X-Content-Type-Options",
                                    "nosniff");
        webkit_uri_scheme_response_set_status(resp, 200, "OK");
        webkit_uri_scheme_response_set_content_type(resp, mime);
        webkit_uri_scheme_response_set_http_headers(resp, headers);
        webkit_uri_scheme_request_finish_with_response(request, resp);
        g_object_unref(resp);
#else
        webkit_uri_scheme_request_finish(request, stream, (gint64)len, mime);
#endif
        g_object_unref(stream);
        return;
    }

    const BezelAsset *asset = NULL;
    int status = 405;
    if (!g_strcmp0(method, "GET") || !g_strcmp0(method, "HEAD"))
        status = bezel__resolve_url(uri, &asset);

    if (status != 200) {
        if (bezel__g.diag || (bz.entry && !g_strcmp0(uri, bz.entry)))
            g_printerr("[bezel:asset] %d %s\n", status, uri ? uri : "");
#if WEBKIT_CHECK_VERSION(2, 36, 0)
        /* For subresources (fetch/XHR), return a real HTTP status code so
         * fetch() resolves with response.status == 404/400/405. For a missing
         * main entry document, finish_error triggers load-failed. */
        if (bz.entry && !g_strcmp0(uri, bz.entry)) {
            bz_finish_scheme_error(request, status, uri);
            return;
        }
        GInputStream *empty = g_memory_input_stream_new();
        WebKitURISchemeResponse *resp =
            webkit_uri_scheme_response_new(empty, 0);
        webkit_uri_scheme_response_set_status(
            resp, (guint)status,
            status == 404 ? "Not Found"
                          : status == 400 ? "Bad Request" : "Method Not Allowed");
        webkit_uri_scheme_response_set_content_type(resp, "text/plain");
        webkit_uri_scheme_request_finish_with_response(request, resp);
        g_object_unref(resp);
        g_object_unref(empty);
#else
        bz_finish_scheme_error(request, status, uri);
#endif
        return;
    }

    const uint8_t *bytes = asset->bytes;
    size_t len = asset->len;
    guint http_status = 200;
    const char *reason = "OK";
    char content_range[96] = "";

#if WEBKIT_CHECK_VERSION(2, 36, 0)
    SoupMessageHeaders *req_hdrs =
        webkit_uri_scheme_request_get_http_headers(request);
    const char *range_hdr =
        req_hdrs ? soup_message_headers_get_one(req_hdrs, "Range") : NULL;
    size_t first = 0, last = 0;
    if (range_hdr && bezel__parse_range(range_hdr, asset->len, &first, &last)) {
        bytes = asset->bytes + first;
        len = last - first + 1;
        http_status = 206;
        reason = "Partial Content";
        snprintf(content_range, sizeof content_range, "bytes %zu-%zu/%zu",
                 first, last, asset->len);
    }
    GInputStream *stream =
        g_memory_input_stream_new_from_data(bytes, (gssize)len, NULL);
    WebKitURISchemeResponse *response =
        webkit_uri_scheme_response_new(stream, (gint64)len);
    SoupMessageHeaders *headers =
        soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
    soup_message_headers_append(headers, "Content-Type", asset->mime);
    soup_message_headers_append(headers, "Cache-Control", "no-store");
    soup_message_headers_append(headers, "X-Content-Type-Options", "nosniff");
    soup_message_headers_append(headers, "Accept-Ranges", "bytes");
    if (content_range[0])
        soup_message_headers_append(headers, "Content-Range", content_range);
    if (*bezel__csp())
        soup_message_headers_append(headers, "Content-Security-Policy",
                                    bezel__csp());
    webkit_uri_scheme_response_set_status(response, http_status, reason);
    webkit_uri_scheme_response_set_content_type(response, asset->mime);
    webkit_uri_scheme_response_set_http_headers(response, headers);
    webkit_uri_scheme_request_finish_with_response(request, response);
    g_object_unref(response);
    g_object_unref(stream);
#else
    GInputStream *stream =
        g_memory_input_stream_new_from_data(bytes, (gssize)len, NULL);
    webkit_uri_scheme_request_finish(request, stream, (gint64)len, asset->mime);
    g_object_unref(stream);
#endif
}

/* ---- IPC --------------------------------------------------------------- */

static void bz_on_message(WebKitUserContentManager *manager,
                          WebKitJavascriptResult *result, gpointer data)
{
    (void)manager;
    BzPane *pane = data;
    JSCValue *value = webkit_javascript_result_get_js_value(result);
    const char *page = (pane && pane->view) ? webkit_web_view_get_uri(pane->view)
                                            : NULL;

    if (!pane || pane->quarantine || !page || !bezel__origin_trusted(page)) {
        g_printerr("bezel: dropped IPC message from untrusted page %s\n",
                   page ? page : "");
        return;
    }
    if (!jsc_value_is_string(value)) return;
    char *text = jsc_value_to_string(value);
    size_t klen = strlen(pane->key);
    if (strncmp(text, pane->key, klen)) {
        g_printerr("bezel: dropped IPC message from untrusted subframe of %s\n",
                   page);
        g_free(text);
        return;
    }

    /* The page may close its own window: nothing of the pane after dispatch. */
    const char *prev_from = bezel__g.from;
    uint32_t prev_serial = bezel__g.serial, serial = pane->serial;
    char *from = pane->is_main ? NULL : g_strdup(pane->label);
    bezel__g.from = from;
    bezel__g.serial = serial;
    char *reply = bezel__dispatch(text + klen);
    bezel__g.from = prev_from;
    bezel__g.serial = prev_serial;
    g_free(from);
    g_free(text);

    if (reply) {
        bz_eval_on_pane(bz_find_pane_by_serial(serial), reply);
        bezel_free(reply);
    }
}

/* ---- startup eval and screenshot --------------------------------------- */

static void bz_tasks_finished(void)
{
    bz.tasks_pending = FALSE;
    if (bezel__g.headless)
        bz_stop(bz.failed ? BEZEL_EXIT_FAILED : BEZEL_EXIT_OK);
}

static void bz_snapshot_done(GObject *source, GAsyncResult *result,
                             gpointer data)
{
    BzShot *shot = data;
    GError *error = NULL;
    cairo_surface_t *surface = webkit_web_view_get_snapshot_finish(
        WEBKIT_WEB_VIEW(source), result, &error);
    gboolean ok = FALSE;

    if (surface) {
        ok = cairo_surface_write_to_png(surface, shot->path) ==
             CAIRO_STATUS_SUCCESS;
        cairo_surface_destroy(surface);
    }
    if (!ok)
        g_printerr("bezel: screenshot to %s failed: %s\n", shot->path,
                   error ? error->message : "could not write the PNG");
    g_clear_error(&error);
    shot->state = ok ? 1 : -1;
    if (shot->task) {
        if (!ok) bz.failed = TRUE;
        bz_tasks_finished();
    }
    if (shot->task || shot->abandoned) {
        g_free(shot->path);
        g_free(shot);
    }
}

static BzShot *bz_snapshot(WebKitWebView *view, const char *path, gboolean task)
{
    BzShot *shot = g_new0(BzShot, 1);
    shot->path = g_strdup(path);
    shot->task = task;
    webkit_web_view_get_snapshot(view, WEBKIT_SNAPSHOT_REGION_VISIBLE,
                                 WEBKIT_SNAPSHOT_OPTIONS_NONE, NULL,
                                 bz_snapshot_done, shot);
    return shot;
}

static gboolean bz_run_screenshot_delayed(gpointer unused)
{
    (void)unused;
    BzPane *main_pane = bz_find_pane_by_label("main");
    if (bz.shot_path && main_pane && main_pane->view && !bz.stopping)
        bz_snapshot(main_pane->view, bz.shot_path, TRUE);
    else
        bz_tasks_finished();
    return G_SOURCE_REMOVE;
}

static void bz_run_screenshot(void)
{
    BzPane *main_pane = bz_find_pane_by_label("main");
    if (bz.shot_path && main_pane && main_pane->view) {
        /* Let WebKit flush at least one composite frame after DOM/CSS updates. */
        gtk_widget_queue_draw(GTK_WIDGET(main_pane->view));
        g_timeout_add(40, bz_run_screenshot_delayed, NULL);
    } else {
        bz_tasks_finished();
    }
}

static void bz_eval_result(int ok, const char *text)
{
    bezel__g.eval_sink = NULL;
    if (ok) {
        bezel__eval_done(text);
    } else {
        g_printerr("bezel: eval failed: %s\n", text);
        bz.failed = TRUE;
    }
    bz_run_screenshot();
}

static void bz_launch_eval(int expr)
{
    BzPane *main_pane = bz_find_pane_by_label("main");
    if (!main_pane || !main_pane->view) {
        bz_eval_result(0, "main window unavailable");
        return;
    }
    char token[40];
    bz_random_hex(token, 16);
    char *js = bezel__eval_run_js(bz.eval_js, expr, token);
    if (!js) {
        bz_eval_result(0, "out of memory");
        return;
    }
    bezel__g.eval_sink = bz_eval_result;
    bz_eval_on_pane(main_pane, js);
    free(js);
}

/* Probe syntax inside the WebProcess instead of creating a UI-process JSC VM,
 * which interferes with WebKit2GTK WebProcess spawning. */
static void bz_probe_done(GObject *src, GAsyncResult *res, gpointer data)
{
    int expr = GPOINTER_TO_INT(data);
    GError *err = NULL;
#if WEBKIT_CHECK_VERSION(2, 40, 0)
    JSCValue *val = webkit_web_view_evaluate_javascript_finish(
        WEBKIT_WEB_VIEW(src), res, &err);
    g_clear_object(&val);
#else
    WebKitJavascriptResult *jr =
        webkit_web_view_run_javascript_finish(WEBKIT_WEB_VIEW(src), res, &err);
    if (jr) webkit_javascript_result_unref(jr);
#endif
    if (bz.stopping) {
        g_clear_error(&err);
        return;
    }
    if (!err) {
        bz_launch_eval(expr);
        return;
    }
    if (expr == 1) {
        g_clear_error(&err);
        char *probe = bezel__eval_probe_js(bz.eval_js, 0);
        if (!probe) {
            bz_eval_result(0, "out of memory");
            return;
        }
#if WEBKIT_CHECK_VERSION(2, 40, 0)
        webkit_web_view_evaluate_javascript(WEBKIT_WEB_VIEW(src), probe, -1,
                                            NULL, NULL, NULL, bz_probe_done,
                                            GINT_TO_POINTER(0));
#else
        webkit_web_view_run_javascript(WEBKIT_WEB_VIEW(src), probe, NULL,
                                       bz_probe_done, GINT_TO_POINTER(0));
#endif
        free(probe);
        return;
    }
    bz_eval_result(0, err->message ? err->message : "SyntaxError");
    g_clear_error(&err);
}

static void bz_run_eval(void)
{
    BzPane *main_pane = bz_find_pane_by_label("main");
    if (!main_pane || !main_pane->view) {
        bz_eval_result(0, "main window unavailable");
        return;
    }
    char *probe = bezel__eval_probe_js(bz.eval_js, 1);
    if (!probe) {
        bz_eval_result(0, "out of memory");
        return;
    }
#if WEBKIT_CHECK_VERSION(2, 40, 0)
    webkit_web_view_evaluate_javascript(main_pane->view, probe, -1, NULL, NULL,
                                        NULL, bz_probe_done,
                                        GINT_TO_POINTER(1));
#else
    webkit_web_view_run_javascript(main_pane->view, probe, NULL, bz_probe_done,
                                   GINT_TO_POINTER(1));
#endif
    free(probe);
}

static void bz_first_load_settled(gboolean failed)
{
    if (bz.loaded) return;
    bz.loaded = TRUE;
    if (failed) bz.failed = TRUE;
    bz_deliver_instances();
    if (!bz.has_tasks) return;
    if (bz.failed) bz_tasks_finished();
    else if (bz.eval_js) bz_run_eval();
    else bz_run_screenshot();
}

static gboolean bz_on_deadline(gpointer data)
{
    (void)data;
    bz.deadline_id = 0;
    if (bz.tasks_pending)
        g_printerr("bezel: auto-exit after %d ms with the eval or screenshot "
                   "still pending\n", bz.auto_exit_ms);
    bz_stop(bz.tasks_pending ? BEZEL_EXIT_TIMEOUT
            : bz.failed ? BEZEL_EXIT_FAILED : BEZEL_EXIT_OK);
    return G_SOURCE_REMOVE;
}

/* ---- navigation, media permissions, crashes ---------------------------- */

static gboolean bz_on_decide_policy(WebKitWebView *view,
                                    WebKitPolicyDecision *decision,
                                    WebKitPolicyDecisionType type,
                                    gpointer data)
{
    (void)data;
    WebKitNavigationAction *action;
    const char *uri;
    gboolean trusted, clicked;

    if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
#if WEBKIT_CHECK_VERSION(2, 40, 0)
        WebKitResponsePolicyDecision *response =
            WEBKIT_RESPONSE_POLICY_DECISION(decision);
        uri = webkit_uri_request_get_uri(
            webkit_response_policy_decision_get_request(response));
        if (webkit_response_policy_decision_is_main_frame_main_resource(
                response) &&
            !bz_uri_allowed(uri)) {
            g_printerr("bezel: blocked navigation to %s\n", uri ? uri : "");
            webkit_policy_decision_ignore(decision);
            return TRUE;
        }
#endif
        return FALSE;
    }
    action = webkit_navigation_policy_decision_get_navigation_action(
        WEBKIT_NAVIGATION_POLICY_DECISION(decision));
    uri = webkit_uri_request_get_uri(
        webkit_navigation_action_get_request(action));
    trusted = bz_uri_allowed(uri);
    clicked = webkit_navigation_action_get_navigation_type(action) ==
              WEBKIT_NAVIGATION_TYPE_LINK_CLICKED;

    if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION) {
        webkit_policy_decision_ignore(decision);
        if (trusted) webkit_web_view_load_uri(view, uri);
        else if (clicked) bz_open_external(uri);
        return TRUE;
    }
    if (!trusted) {
        webkit_policy_decision_ignore(decision);
        if (clicked) bz_open_external(uri);
        else g_printerr("bezel: blocked navigation to %s\n", uri ? uri : "");
        return TRUE;
    }
    return FALSE;
}

static void bz_on_load_changed(WebKitWebView *view, WebKitLoadEvent event,
                               gpointer data)
{
    BzPane *pane = data;
    const char *uri = webkit_web_view_get_uri(view);

    if (event == WEBKIT_LOAD_COMMITTED) {
        bz_drop_blobs(pane->serial);
        pane->no_fetch = FALSE;
        if (!bz_uri_allowed(uri)) {
            g_printerr("bezel: blocked navigation to %s\n", uri ? uri : "");
            pane->quarantine = TRUE;
            webkit_web_view_stop_loading(view);
            webkit_web_view_load_uri(view, pane->url ? pane->url : bz.entry);
        } else {
            pane->quarantine = FALSE;
        }
    } else if (event == WEBKIT_LOAD_FINISHED && !pane->quarantine) {
        if (pane->is_main) bz_first_load_settled(FALSE);
    }
}

static gboolean bz_on_load_failed(WebKitWebView *view, WebKitLoadEvent event,
                                  char *failing_uri, GError *error,
                                  gpointer data)
{
    (void)view;
    (void)event;
    BzPane *pane = data;
    if (g_error_matches(error, WEBKIT_NETWORK_ERROR,
                        WEBKIT_NETWORK_ERROR_CANCELLED) ||
        g_error_matches(error, WEBKIT_POLICY_ERROR,
            WEBKIT_POLICY_ERROR_FRAME_LOAD_INTERRUPTED_BY_POLICY_CHANGE))
        return FALSE;
    g_printerr("bezel: page load failed: %s (%s)\n", error->message,
               failing_uri ? failing_uri : "");
    if (pane->is_main) bz_first_load_settled(TRUE);
    return FALSE;
}

static void bz_on_web_process_terminated(WebKitWebView *view,
                                         WebKitWebProcessTerminationReason why,
                                         gpointer data)
{
    (void)why;
    BzPane *pane = data;
    g_printerr("bezel: the web content process exited unexpectedly\n");
    bz_drop_blobs(pane->serial);

    if (pane->is_main && bezel__g.headless && bz.tasks_pending) {
        bz_notify(pane, "web-process-gone", "{\"recovered\":false}", FALSE);
        bz.failed = TRUE;
        bz_stop(BEZEL_EXIT_FAILED);
        return;
    }

    /* Reload at most 3 times within 60 seconds. */
    gint64 now = g_get_monotonic_time();
    int recent = 0;
    for (int i = 0; i < pane->crash_count; i++) {
        if (now - pane->crash_times[i] < 60 * G_USEC_PER_SEC)
            pane->crash_times[recent++] = pane->crash_times[i];
    }
    pane->crash_count = recent;
    gboolean recover = recent < 3;
    if (recover) pane->crash_times[pane->crash_count++] = now;
    uint32_t serial = pane->serial;
    bz_notify(pane, "web-process-gone",
              recover ? "{\"recovered\":true}" : "{\"recovered\":false}",
              FALSE);
    if (recover && bz_find_pane_by_serial(serial)) webkit_web_view_reload(view);
}

static gboolean bz_on_script_dialog(WebKitWebView *view,
                                    WebKitScriptDialog *dialog, gpointer data)
{
    (void)view;
    (void)data;
    if (!bezel__g.headless) return FALSE;
    const char *kind = "dialog";
    switch (webkit_script_dialog_get_dialog_type(dialog)) {
    case WEBKIT_SCRIPT_DIALOG_ALERT: kind = "alert"; break;
    case WEBKIT_SCRIPT_DIALOG_CONFIRM: kind = "confirm"; break;
    case WEBKIT_SCRIPT_DIALOG_PROMPT: kind = "prompt"; break;
    default: break;
    }
    g_printerr("[bezel:js:%s] %s\n", kind,
               webkit_script_dialog_get_message(dialog));
    return TRUE;
}

static uint32_t bz_media_need(gpointer req)
{
    WebKitUserMediaPermissionRequest *um = req;
    return (webkit_user_media_permission_is_for_audio_device(um)
                ? BEZEL_MEDIA_MICROPHONE : 0) |
           (webkit_user_media_permission_is_for_video_device(um)
                ? BEZEL_MEDIA_CAMERA : 0);
}

static void bz_media_next(void);

static void bz_media_answered(GtkDialog *dialog, int response, gpointer ask)
{
    if (!bz.stopping) {
        bz.media_asked |= GPOINTER_TO_UINT(ask);
        if (response == GTK_RESPONSE_ACCEPT)
            bz.media_granted |= GPOINTER_TO_UINT(ask);
    }
    bz.media_dialog = NULL;
    gtk_widget_destroy(GTK_WIDGET(dialog));
    bz_media_next();
}

/* The system does not ask on Linux, so Bezel does: once for each device. The
 * name is the app's own, not the window title, which a page can change. */
static void bz_media_ask(BzPane *pane, uint32_t ask)
{
    const char *name = bz.cfg.title && *bz.cfg.title ? bz.cfg.title
                                                     : g_get_application_name();
    const char *what = ask == BEZEL_MEDIA_CAMERA ? "the camera"
                       : ask == BEZEL_MEDIA_MICROPHONE
                           ? "the microphone"
                           : "the camera and the microphone";
    bz.media_dialog = gtk_message_dialog_new(
        GTK_WINDOW(pane->window), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_NONE, "Allow \"%s\" to use %s?",
        name ? name : "This app", what);
    gtk_dialog_add_buttons(GTK_DIALOG(bz.media_dialog), "_Don't Allow",
                           GTK_RESPONSE_CANCEL, "_Allow", GTK_RESPONSE_ACCEPT,
                           NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(bz.media_dialog),
                                    GTK_RESPONSE_CANCEL);
    g_signal_connect(bz.media_dialog, "response", G_CALLBACK(bz_media_answered),
                     GUINT_TO_POINTER(ask));
    gtk_window_present(GTK_WINDOW(bz.media_dialog));
}

/* Answers the waiting requests, up to one that needs the user. */
static void bz_media_next(void)
{
    while (bz.media_queue && !bz.media_dialog) {
        gpointer req = bz.media_queue->data;
        uint32_t need = bz_media_need(req);
        BzPane *pane = bz_find_pane_by_serial(
            GPOINTER_TO_UINT(g_object_get_data(req, "bezel-window")));
        if (bz.stopping) pane = NULL;
        if (pane && !(need & bz.media_asked & ~bz.media_granted) &&
            (need & ~bz.media_asked)) {
            bz_media_ask(pane, need & ~bz.media_asked);
            return;
        }
        bz.media_queue = g_slist_remove(bz.media_queue, req);
        if (pane && (need & bz.media_granted) == need)
            webkit_permission_request_allow(req);
        else
            webkit_permission_request_deny(req);
        g_object_unref(req);
    }
}

static gboolean bz_on_permission_request(WebKitWebView *view,
                                         WebKitPermissionRequest *req,
                                         gpointer data)
{
    BzPane *pane = data;
    const char *uri = webkit_web_view_get_uri(view);
    uint32_t need =
        WEBKIT_IS_USER_MEDIA_PERMISSION_REQUEST(req) ? bz_media_need(req) : 0;
    /* A headless or mirror run has nobody to ask. */
    if (!need || (bz.media_mask & need) != need || bezel__g.headless ||
        bezel__g.mirror || !uri || !bezel__origin_trusted(uri)) {
        webkit_permission_request_deny(req);
        return TRUE;
    }
    g_object_set_data(G_OBJECT(req), "bezel-window",
                      GUINT_TO_POINTER(pane->serial));
    bz.media_queue = g_slist_append(bz.media_queue, g_object_ref(req));
    bz_media_next();
    return TRUE;
}

/* ---- file drops (GTK3 drag-and-drop) ----------------------------------- */

static void bz_emit_drop_event(BzPane *pane, const char *event, int x, int y,
                               char *const *paths)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    bezel__buf_str(&b, "{");
    bz_buf_kv_int(&b, "x", x, 1);
    bz_buf_kv_int(&b, "y", y, 0);
    if (paths) {
        bezel__buf_str(&b, ",\"paths\":[");
        for (int i = 0; paths[i]; i++) {
            if (i) bezel__buf_str(&b, ",");
            bezel__buf_json_str(&b, paths[i]);
        }
        bezel__buf_str(&b, "]");
    }
    bezel__buf_str(&b, "}");
    char *json = bezel__buf_take(&b);
    if (json) {
        bz_window_event(pane, event, json);
        free(json);
    }
}

static gboolean bz_drag_has_uris(GdkDragContext *context)
{
    GdkAtom uri_atom = gdk_atom_intern_static_string("text/uri-list");
    for (GList *l = gdk_drag_context_list_targets(context); l; l = l->next) {
        if (GDK_POINTER_TO_ATOM(l->data) == uri_atom) return TRUE;
    }
    return FALSE;
}

static gboolean bz_on_drag_motion(GtkWidget *widget, GdkDragContext *context,
                                  gint x, gint y, guint time, gpointer data)
{
    BzPane *pane = data;
    if (!pane->file_drops || !bz_drag_has_uris(context)) return FALSE;
    pane->drag_x = x;
    pane->drag_y = y;
    if (!pane->drag_entered) {
        pane->drag_entered = TRUE;
        pane->drag_entering = TRUE;
        gtk_drag_get_data(widget, context,
                          gdk_atom_intern_static_string("text/uri-list"), time);
    } else {
        bz_emit_drop_event(pane, "drag-over", x, y, NULL);
    }
    gdk_drag_status(context, GDK_ACTION_COPY, time);
    g_signal_stop_emission_by_name(widget, "drag-motion");
    return TRUE;
}

static void bz_on_drag_leave(GtkWidget *widget, GdkDragContext *context,
                             guint time, gpointer data)
{
    (void)context;
    (void)time;
    BzPane *pane = data;
    if (!pane->file_drops || !pane->drag_entered) return;
    pane->drag_entered = FALSE;
    pane->drag_entering = FALSE;
    bz_emit_drop_event(pane, "drag-leave", pane->drag_x, pane->drag_y, NULL);
    g_signal_stop_emission_by_name(widget, "drag-leave");
}

static gboolean bz_on_drag_drop(GtkWidget *widget, GdkDragContext *context,
                                gint x, gint y, guint time, gpointer data)
{
    BzPane *pane = data;
    if (!pane->file_drops || !bz_drag_has_uris(context)) return FALSE;
    pane->drag_x = x;
    pane->drag_y = y;
    pane->drag_dropping = TRUE;
    gtk_drag_get_data(widget, context,
                      gdk_atom_intern_static_string("text/uri-list"), time);
    g_signal_stop_emission_by_name(widget, "drag-drop");
    return TRUE;
}

static void bz_on_drag_data_received(GtkWidget *widget, GdkDragContext *context,
                                     gint x, gint y, GtkSelectionData *sel,
                                     guint info, guint time, gpointer data)
{
    (void)info;
    BzPane *pane = data;
    if (!pane->file_drops || (!pane->drag_entering && !pane->drag_dropping))
        return;

    char **uris = gtk_selection_data_get_uris(sel);
    GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
    if (uris) {
        for (int i = 0; uris[i]; i++) {
            char *fname = g_filename_from_uri(uris[i], NULL, NULL);
            if (fname) g_ptr_array_add(paths, fname);
        }
        g_strfreev(uris);
    }
    g_ptr_array_add(paths, NULL);

    int px = x ? x : pane->drag_x;
    int py = y ? y : pane->drag_y;
    if (pane->drag_dropping) {
        pane->drag_dropping = FALSE;
        pane->drag_entered = FALSE;
        bz_emit_drop_event(pane, "drop", px, py, (char *const *)paths->pdata);
        gtk_drag_finish(context, TRUE, FALSE, time);
    } else if (pane->drag_entering) {
        pane->drag_entering = FALSE;
        bz_emit_drop_event(pane, "drag-enter", px, py,
                           (char *const *)paths->pdata);
    }
    g_ptr_array_free(paths, TRUE);
    g_signal_stop_emission_by_name(widget, "drag-data-received");
}

/* ---- GTK window events & close/quit handling --------------------------- */

/* FALSE also when the handler closed the window itself. */
static gboolean bz_may_close(BzPane *pane)
{
    uint32_t serial = pane->serial;
    if (bz_notify(pane, "close-requested", "{}", pane->close_guard))
        return FALSE;
    pane = bz_find_pane_by_serial(serial);
    return pane && !pane->close_guard;
}

static gboolean bz_request_quit(gboolean session)
{
    BzPane *main_pane = bz_find_pane_by_label("main");
    if (main_pane) {
        if (bz_notify(main_pane, "quit-requested",
                      session ? "{\"session\":true}" : "{\"session\":false}",
                      FALSE))
            return FALSE;
        main_pane = bz_find_pane_by_label("main");
        if (main_pane && main_pane->close_guard) {
            bz_notify(main_pane, "close-requested", "{}", TRUE);
            return FALSE;
        }
    }
    bz_stop(BEZEL_EXIT_OK);
    return TRUE;
}

static gboolean bz_on_configure(GtkWidget *widget, GdkEventConfigure *ev,
                                gpointer data)
{
    (void)widget;
    BzPane *pane = data;
    if (!pane || bezel__g.headless || bz.stopping) return FALSE;
    int x = ev->x, y = ev->y;
    int w = ev->width, h = ev->height;
    pane->outer_w = w;
    pane->outer_h = h;
    if (pane->view) {
        GtkAllocation alloc;
        gtk_widget_get_allocation(GTK_WIDGET(pane->view), &alloc);
        if (alloc.width > 0 && alloc.height > 0) {
            w = alloc.width;
            h = alloc.height;
        }
    }
    gboolean moved = (x != pane->last_sent_x || y != pane->last_sent_y);
    gboolean resized = (w != pane->last_sent_w || h != pane->last_sent_h);
    pane->x = x;
    pane->y = y;
    pane->width = w;
    pane->height = h;
    uint32_t serial = pane->serial;
    if (moved) {
        char buf[64];
        pane->last_sent_x = x;
        pane->last_sent_y = y;
        snprintf(buf, sizeof buf, "{\"x\":%d,\"y\":%d}", x, y);
        bz_window_event(pane, "move", buf);
    }
    if (resized && (pane = bz_find_pane_by_serial(serial))) {
        char buf[64];
        pane->last_sent_w = w;
        pane->last_sent_h = h;
        snprintf(buf, sizeof buf, "{\"width\":%d,\"height\":%d}", w, h);
        bz_window_event(pane, "resize", buf);
    }
    return FALSE;
}

static gboolean bz_on_window_state(GtkWidget *widget, GdkEventWindowState *ev,
                                   gpointer data)
{
    (void)widget;
    BzPane *pane = data;
    if (!pane || bezel__g.headless) return FALSE;
    pane->minimized = (ev->new_window_state & GDK_WINDOW_STATE_ICONIFIED) != 0;
    pane->maximized = (ev->new_window_state & GDK_WINDOW_STATE_MAXIMIZED) != 0;
    pane->fullscreen = (ev->new_window_state & GDK_WINDOW_STATE_FULLSCREEN) != 0;
    return FALSE;
}

static gboolean bz_on_focus_in(GtkWidget *widget, GdkEventFocus *ev,
                               gpointer data)
{
    (void)widget;
    (void)ev;
    BzPane *pane = data;
    if (!pane || pane->focused) return FALSE;
    pane->focused = TRUE;
    bz_window_event(pane, "focus", "{}");
    return FALSE;
}

static gboolean bz_on_focus_out(GtkWidget *widget, GdkEventFocus *ev,
                                gpointer data)
{
    (void)widget;
    (void)ev;
    BzPane *pane = data;
    if (!pane || !pane->focused) return FALSE;
    pane->focused = FALSE;
    bz_window_event(pane, "blur", "{}");
    return FALSE;
}

static gboolean bz_on_delete(GtkWidget *widget, GdkEvent *ev, gpointer data)
{
    (void)widget;
    (void)ev;
    BzPane *pane = data;
    if (!pane) return FALSE;
    if (!bz_may_close(pane)) return TRUE;
    bz_close_pane(pane, TRUE);
    return TRUE;
}

static gboolean bz_on_key(GtkWidget *widget, GdkEventKey *event, gpointer data)
{
    BzPane *pane = data;
    guint mods = event->state & gtk_accelerator_get_default_mod_mask();
    guint key = gdk_keyval_to_lower(event->keyval);

    /* Custom menu shortcuts */
    if (bz.menu_items) {
        for (guint i = 0; i < bz.menu_items->len; i++) {
            BzMenuSpec *sp = g_ptr_array_index(bz.menu_items, i);
            if (sp->keyval && sp->keyval == key && sp->mods == mods) {
                BezelBuf b = { NULL, 0, 0, 0 };
                bezel__buf_str(&b, "{");
                bz_buf_kv_str(&b, "id", sp->id, 1);
                bezel__buf_str(&b, "}");
                char *json = bezel__buf_take(&b);
                if (json) {
                    bz_notify(pane, "menu", json, TRUE);
                    free(json);
                }
                return TRUE;
            }
        }
    }
    if (mods == GDK_CONTROL_MASK && key == GDK_KEY_q) {
        bz_request_quit(FALSE);
        return TRUE;
    }
    if (mods == GDK_CONTROL_MASK && key == GDK_KEY_w && bz.menu_window_close) {
        if (!bz_on_delete(widget, NULL, pane)) gtk_window_close(GTK_WINDOW(widget));
        return TRUE;
    }
    return FALSE;
}

static void bz_pane_free(BzPane *pane)
{
    if (!pane) return;
    g_free(pane->label);
    g_free(pane->url);
    g_free(pane->title);
    g_free(pane->theme);
    g_free(pane->material);
    g_free(pane->material_state);
    g_free(pane);
}

static void bz_forget_pane(BzPane *pane)
{
    if (!pane) return;
    bz_drop_blobs(pane->serial);
    if (bz.panes) g_ptr_array_remove(bz.panes, pane);
}

static void bz_close_pane(BzPane *pane, gboolean force)
{
    if (!pane || pane->closed) return;
    if (!force && !bz_may_close(pane)) return;
    pane->closed = TRUE;
    gboolean is_main = pane->is_main;
    char *label_copy = g_strdup(pane->label);

    /* Remove before notifying `closed` so a handler can reuse the label. */
    bz_forget_pane(pane);
    if (pane->window) {
        GtkWidget *w = pane->window;
        /* A script that still runs keeps the view alive for a moment. */
        if (pane->content)
            g_signal_handlers_disconnect_by_data(pane->content, pane);
        if (pane->view) g_signal_handlers_disconnect_by_data(pane->view, pane);
        g_signal_handlers_disconnect_by_data(w, pane);
        pane->window = NULL;
        pane->view = NULL;
        gtk_widget_destroy(w);
    }
    if (bz.window_handler)
        bz.window_handler(label_copy, "closed", "{}", bz.window_ctx);
    g_free(label_copy);
    bz_pane_free(pane);
    if (is_main) bz_stop(BEZEL_EXIT_OK);
}

/* ---- context & webview creation ---------------------------------------- */

static void bz_ensure_context(void)
{
    if (bz.web_context) return;
    if (bezel__g.headless) {
        bz.web_context = webkit_web_context_new_ephemeral();
    } else {
        /* An app with an identifier in [bundle] stores
         * localStorage/IndexedDB under $XDG_DATA_HOME/<id>, so an app migrating
         * from Tauri/wry finds its saved data at the same origin. */
#ifdef BEZEL_APP_ID
        const char *bid = BEZEL_APP_ID;
#else
        const char *bid = getenv("BEZEL_BUNDLE_ID");
#endif
        if (bid && *bid && !strchr(bid, '/')) {
            const char *data_base = g_get_user_data_dir();
            const char *cache_base = g_get_user_cache_dir();
            char *ddir = g_build_filename(data_base, bid, NULL);
            char *cdir = g_build_filename(cache_base, bid, NULL);
            g_mkdir_with_parents(ddir, 0700);
            g_mkdir_with_parents(cdir, 0700);
            WebKitWebsiteDataManager *dm = webkit_website_data_manager_new(
                "base-data-directory", ddir, "base-cache-directory", cdir,
                NULL);
            bz.web_context =
                webkit_web_context_new_with_website_data_manager(dm);
            g_object_unref(dm);
            g_free(ddir);
            g_free(cdir);
        } else {
            bz.web_context = webkit_web_context_new();
        }
    }
    char scheme[40];
    bz_scheme_name(scheme, sizeof scheme);
    WebKitSecurityManager *sec =
        webkit_web_context_get_security_manager(bz.web_context);
    webkit_web_context_register_uri_scheme(bz.web_context, scheme, bz_on_scheme,
                                           NULL, NULL);
    webkit_security_manager_register_uri_scheme_as_secure(sec, scheme);
    webkit_security_manager_register_uri_scheme_as_cors_enabled(sec, scheme);
}

static WebKitWebView *bz_create_webview(BzPane *pane)
{
    bz_ensure_context();
    WebKitUserContentManager *content = webkit_user_content_manager_new();
    WebKitUserScript *script;

    /* Inject window.__bezelWindow before runtime/bezel.js. */
    char label_js[128];
    snprintf(label_js, sizeof label_js, "window.__bezelWindow='%s';",
             pane->label);
    script = webkit_user_script_new(label_js,
                                    WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
                                    WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                    NULL, NULL);
    webkit_user_content_manager_add_script(content, script);
    webkit_user_script_unref(script);

    /* WebKitGTK does not say which frame sent a message, and every frame can
     * reach the handler. So the runtime, which only the top frame gets, runs
     * with a stand-in for `window` that puts this window's key before each
     * message. Nothing on the real `window` holds the key. */
    bz_random_hex(pane->key, 16);
    char *runtime = g_strconcat(
        "(function(top){if(top.bezel)return;"
        "var h=top.webkit.messageHandlers.bezel,"
        "window={__bezelWindow:top.__bezelWindow,fetch:top.fetch.bind(top),"
        "webkit:{messageHandlers:{bezel:{postMessage:function(s){"
        "h.postMessage('", pane->key, "'+s)}}}}};\n", bezel__runtime_js,
        "\nObject.defineProperty(top,'__bezel',{value:window.__bezel});"
        "Object.defineProperty(top,'bezel',{value:window.bezel})})(window);",
        NULL);
    script = webkit_user_script_new(runtime,
                                    WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
                                    WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                    NULL, NULL);
    g_free(runtime);
    webkit_user_content_manager_add_script(content, script);
    webkit_user_script_unref(script);

    if (bezel__g.diag) {
        script = webkit_user_script_new(
            bezel__diag_js, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, NULL, NULL);
        webkit_user_content_manager_add_script(content, script);
        webkit_user_script_unref(script);
    }

    if (pane->overlay_bar || pane->frameless || pane->borderless) {
        static const char drag_js[] =
            "addEventListener('mousedown',function(e){"
            "if(e.button===0&&e.target&&e.target.hasAttribute&&"
            "e.target.hasAttribute('data-bezel-drag-region'))"
            "bezel.invoke('bezel.window.'+(e.detail===2?"
            "'toggleMaximize':'startDragging')).catch(console.error)});";
        script = webkit_user_script_new(
            drag_js, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, NULL, NULL);
        webkit_user_content_manager_add_script(content, script);
        webkit_user_script_unref(script);
    }

    g_signal_connect(content, "script-message-received::bezel",
                     G_CALLBACK(bz_on_message), pane);
    webkit_user_content_manager_register_script_message_handler(content,
                                                                "bezel");

    WebKitWebView *view = WEBKIT_WEB_VIEW(g_object_new(
        WEBKIT_TYPE_WEB_VIEW, "web-context", bz.web_context,
        "user-content-manager", content, NULL));
    pane->content = content;
    g_object_unref(content);

    WebKitSettings *settings = webkit_web_view_get_settings(view);
    webkit_settings_set_enable_developer_extras(settings, bz.cfg.devtools != 0);
    webkit_settings_set_javascript_can_access_clipboard(settings, FALSE);
    webkit_settings_set_javascript_can_open_windows_automatically(settings,
                                                                  FALSE);

    g_signal_connect(view, "decide-policy", G_CALLBACK(bz_on_decide_policy),
                     pane);
    g_signal_connect(view, "load-changed", G_CALLBACK(bz_on_load_changed),
                     pane);
    g_signal_connect(view, "load-failed", G_CALLBACK(bz_on_load_failed), pane);
    g_signal_connect(view, "web-process-terminated",
                     G_CALLBACK(bz_on_web_process_terminated), pane);
    g_signal_connect(view, "script-dialog", G_CALLBACK(bz_on_script_dialog),
                     pane);
    g_signal_connect(view, "permission-request",
                     G_CALLBACK(bz_on_permission_request), pane);

    if (pane->file_drops) {
        g_signal_connect(view, "drag-motion", G_CALLBACK(bz_on_drag_motion),
                         pane);
        g_signal_connect(view, "drag-leave", G_CALLBACK(bz_on_drag_leave),
                         pane);
        g_signal_connect(view, "drag-drop", G_CALLBACK(bz_on_drag_drop), pane);
        g_signal_connect(view, "drag-data-received",
                         G_CALLBACK(bz_on_drag_data_received), pane);
    }
    return view;
}

static void bz_place_pane(BzPane *pane, gboolean has_xy, double x, double y,
                          gboolean center)
{
    if (has_xy) {
        if (x < -1e6) x = -1e6;
        if (x > 1e6) x = 1e6;
        if (y < -1e6) y = -1e6;
        if (y > 1e6) y = 1e6;
        pane->x = bz_round(x);
        pane->y = bz_round(y);
        if (!bezel__g.headless && pane->window && GTK_IS_WINDOW(pane->window))
            gtk_window_move(GTK_WINDOW(pane->window), pane->x, pane->y);
        return;
    }
    if (center) {
        GdkRectangle wa;
        bz_monitor_workarea(bz_primary_monitor(), &wa);
        int ow = pane->outer_w > 0 ? pane->outer_w : pane->width;
        int oh = pane->outer_h > 0 ? pane->outer_h : pane->height;
        pane->x = wa.x + (wa.width - ow) / 2;
        pane->y = wa.y + (wa.height - oh) / 2;
        if (!bezel__g.headless && pane->window && GTK_IS_WINDOW(pane->window))
            gtk_window_move(GTK_WINDOW(pane->window), pane->x, pane->y);
    }
}

static void bz_apply_min_size(BzPane *pane)
{
    if (bezel__g.headless || !pane->window || !GTK_IS_WINDOW(pane->window))
        return;
    if (pane->resizable && (pane->min_w > 0 || pane->min_h > 0)) {
        GdkGeometry hints;
        memset(&hints, 0, sizeof hints);
        hints.min_width = pane->min_w > 0 ? pane->min_w : 1;
        hints.min_height = pane->min_h > 0 ? pane->min_h : 1;
        gtk_window_set_geometry_hints(GTK_WINDOW(pane->window), NULL, &hints,
                                      GDK_HINT_MIN_SIZE);
    }
}

static void bz_show_pane(BzPane *pane, gboolean focus)
{
    if (!pane) return;
    pane->visible = TRUE;
    if (bezel__g.headless) {
        if (focus) pane->focused = TRUE;
        return;
    }
    if (!pane->window) return;
    gtk_widget_show_all(pane->window);
    if (focus) {
        gtk_window_present(GTK_WINDOW(pane->window));
        gtk_widget_grab_focus(GTK_WIDGET(pane->view));
    }
}

static char *bz_resolve_page_url(const char *rel)
{
    const char *origin = bezel__origin();
    if (!rel || !*rel) return g_strdup_printf("%s/index.html", origin);
    if (strstr(rel, "://")) return g_strdup(rel);
    if (rel[0] == '/') return g_strdup_printf("%s%s", origin, rel);
    return g_strdup_printf("%s/%s", origin, rel);
}

static char *bz_open_pane(const char *label, const char *opts, gboolean is_main,
                          const BezelWindowConfig *base_cfg,
                          const char *entry_url)
{
    if (!bezel__label_valid(label)) return g_strdup("bad window label");
    if (!is_main && (bz_find_pane_by_label(label) || !strcmp(label, "main")))
        return g_strdup("a window with this label is open");
    if (bz.panes && bz.panes->len >= BZ_MAX_WINDOWS)
        return g_strdup("too many windows");

    const char *prob = bz_option_problem(opts);
    if (prob) return g_strdup(prob);

    char *rel_url = bz_json_str(opts, "url");
    char *url = is_main ? g_strdup(entry_url) : bz_resolve_page_url(rel_url);
    g_free(rel_url);
    if (!url || !bezel__origin_trusted(url)) {
        g_free(url);
        return g_strdup("a window can only load the app's own pages");
    }

    double w = is_main ? (base_cfg->width > 0 ? base_cfg->width : 1024) : 800;
    double h = is_main ? (base_cfg->height > 0 ? base_cfg->height : 720) : 600;
    bz_json_num(opts, "width", &w);
    bz_json_num(opts, "height", &h);
    if (w < 1 || h < 1 || w > 16384 || h > 16384) {
        g_free(url);
        return g_strdup("invalid window size");
    }

    BzPane *p = g_new0(BzPane, 1);
    p->label = g_strdup(label);
    p->serial = ++bz.next_serial;
    p->is_main = is_main;
    p->url = url;
    p->width = bz_round(w);
    p->height = bz_round(h);
    p->outer_w = p->width;
    p->outer_h = p->height;
    p->last_sent_w = p->width;
    p->last_sent_h = p->height;

    double mw = is_main ? base_cfg->min_w : 1;
    double mh = is_main ? base_cfg->min_h : 1;
    bz_json_num(opts, "minWidth", &mw);
    bz_json_num(opts, "minHeight", &mh);
    p->min_w = bz_round(mw > 0 ? mw : 1);
    p->min_h = bz_round(mh > 0 ? mh : 1);

    p->resizable = bz_json_bool(opts, "resizable",
                               is_main ? (base_cfg->resizable != 0) : TRUE);
    p->borderless = !is_main && bz_json_bool(opts, "borderless", FALSE);
    p->frameless = bz_json_bool(opts, "frameless",
                               is_main ? (base_cfg->frameless != 0) : FALSE);
    p->transparent = bz_json_bool(opts, "transparent",
                                 is_main ? (base_cfg->transparent != 0) : FALSE);
    p->vibrancy = bz_wants_material(opts,
                                    is_main ? (base_cfg->vibrancy != 0) : FALSE);
    p->material = bz_json_str(opts, "vibrancy");
    if (p->vibrancy && !p->material)
        p->material = g_strdup("underWindowBackground");
    p->material_state = bz_json_str(opts, "vibrancyState");
    if (!p->material_state) p->material_state = g_strdup("followsWindow");

    char *tb = bz_json_str(opts, "titleBar");
    p->overlay_bar = tb && !strcmp(tb, "overlay");
    g_free(tb);

    p->on_top = bz_json_bool(opts, "alwaysOnTop", FALSE);
    double lv = p->on_top ? 3 : 0;
    if (bz_json_num(opts, "level", &lv)) p->level = bz_round(lv);
    else p->level = p->on_top ? 3 : 0;

    p->file_drops = bz_json_bool(opts, "fileDrops", FALSE);
    p->close_guard = bz_json_bool(opts, "closeGuard", FALSE);
    p->theme = bz_json_str(opts, "theme");

    char *opt_title = bz_json_str(opts, "title");
    if (opt_title) p->title = opt_title;
    else if (is_main && base_cfg->title && *base_cfg->title)
        p->title = g_strdup(base_cfg->title);
    else
        p->title = g_strdup(g_get_prgname() ? g_get_prgname() : "Bezel");

    p->view = bz_create_webview(p);

    if (bezel__g.headless) {
        p->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        GtkWindow *win = GTK_WINDOW(p->window);
        gtk_window_set_decorated(win, FALSE);
        gtk_window_set_skip_taskbar_hint(win, TRUE);
        gtk_window_set_skip_pager_hint(win, TRUE);
        gtk_window_set_accept_focus(win, FALSE);
        gtk_window_set_focus_on_map(win, FALSE);
        gtk_window_set_resizable(win, FALSE);
        gtk_widget_set_opacity(p->window, 0.0);
        gtk_widget_set_size_request(GTK_WIDGET(p->view), p->width, p->height);
        gtk_window_set_default_size(win, p->width, p->height);
        gtk_container_add(GTK_CONTAINER(p->window), GTK_WIDGET(p->view));
    } else {
        p->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        GtkWindow *win = GTK_WINDOW(p->window);
        gtk_window_set_title(win, p->title);
        gtk_window_set_default_size(win, p->width, p->height);
        gtk_window_set_decorated(win, !(p->frameless || p->borderless));
        gtk_window_set_resizable(win, p->resizable);
        if (!p->resizable)
            gtk_widget_set_size_request(GTK_WIDGET(p->view), p->width,
                                        p->height);
        bz_apply_min_size(p);
        if (p->on_top || p->level > 0) gtk_window_set_keep_above(win, TRUE);
        if (bz.no_dock) gtk_window_set_skip_taskbar_hint(win, TRUE);

        p->vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_box_pack_end(GTK_BOX(p->vbox), GTK_WIDGET(p->view), TRUE, TRUE, 0);
        gtk_container_add(GTK_CONTAINER(p->window), p->vbox);
        bz_build_pane_menu(p);

        g_signal_connect(p->window, "configure-event",
                         G_CALLBACK(bz_on_configure), p);
        g_signal_connect(p->window, "window-state-event",
                         G_CALLBACK(bz_on_window_state), p);
        g_signal_connect(p->window, "focus-in-event",
                         G_CALLBACK(bz_on_focus_in), p);
        g_signal_connect(p->window, "focus-out-event",
                         G_CALLBACK(bz_on_focus_out), p);
        g_signal_connect(p->window, "delete-event",
                         G_CALLBACK(bz_on_delete), p);
        g_signal_connect(p->window, "key-press-event",
                         G_CALLBACK(bz_on_key), p);
    }

    if (p->transparent) {
        GdkScreen *screen = gtk_widget_get_screen(p->window);
        GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
        GdkRGBA clear = { 0, 0, 0, 0 };
        if (visual &&
            (bezel__g.headless || gdk_screen_is_composited(screen))) {
            gtk_widget_set_visual(p->window, visual);
            gtk_widget_set_app_paintable(p->window, TRUE);
            webkit_web_view_set_background_color(p->view, &clear);
        }
    }

    double ox = 0, oy = 0;
    gboolean has_xy = bz_json_num(opts, "x", &ox) && bz_json_num(opts, "y", &oy);
    gboolean center = bz_json_bool(opts, "center", FALSE);
    bz_place_pane(p, has_xy, ox, oy, center || (!has_xy && !bezel__g.headless));
    p->last_sent_x = p->x;
    p->last_sent_y = p->y;

    if (!bz.panes) bz.panes = g_ptr_array_new();
    if (is_main) g_ptr_array_insert(bz.panes, 0, p);
    else g_ptr_array_add(bz.panes, p);

    gboolean want_visible = bz_json_bool(opts, "visible", TRUE);
    gboolean want_focus = bz_json_bool(opts, "focus", TRUE);
    p->visible = want_visible;
    if (bezel__g.headless) {
        /* GtkOffscreenWindow must be shown to allocate/composite offscreen. */
        gtk_widget_show_all(p->window);
    } else if (want_visible) {
        bz_show_pane(p, want_focus);
    }
    webkit_web_view_load_uri(p->view, p->url);
    return NULL;
}

/* ---- window operations ------------------------------------------------- */

typedef struct BzWinCallArg {
    const char *label;
    const char *op;
    const char *args_json;
    char *result;
} BzWinCallArg;

static void bz_window_op_main(void *argp)
{
    BzWinCallArg *a = argp;
    const char *label = (a->label && *a->label) ? a->label : "main";
    const char *op = a->op;
    const char *args = (a->args_json && bz_json_is_object(a->args_json))
                           ? a->args_json
                           : NULL;

    if (!strcmp(op, "open")) {
        char *err = bz_open_pane(label, args, FALSE, NULL, NULL);
        if (err) {
            a->result = bezel_ipc_error(err);
            g_free(err);
        }
        goto done;
    }
    if (!strcmp(op, "list")) {
        BezelBuf b = { NULL, 0, 0, 0 };
        bezel__buf_str(&b, "[");
        if (bz.panes) {
            for (guint i = 0; i < bz.panes->len; i++) {
                BzPane *p = g_ptr_array_index(bz.panes, i);
                if (i) bezel__buf_str(&b, ",");
                bezel__buf_json_str(&b, p->label);
            }
        }
        bezel__buf_str(&b, "]");
        a->result = bezel__buf_take(&b);
        goto done;
    }
    if (!strcmp(op, "monitors")) {
        a->result = bz_monitors_json(bz_find_pane_by_label(label));
        goto done;
    }

    BzPane *p = bz_find_pane_by_label(label);
    if (!p) {
        a->result = bezel_ipc_error("no window with this label");
        goto done;
    }

    if (!strcmp(op, "state")) {
        a->result = bz_state_json(p);
    } else if (!strcmp(op, "setTitle")) {
        char *title = bz_json_str(args, "title");
        if (!title) {
            a->result = bezel_ipc_error("expected {title: string}");
        } else {
            g_free(p->title);
            p->title = title;
            if (!bezel__g.headless && p->window && GTK_IS_WINDOW(p->window))
                gtk_window_set_title(GTK_WINDOW(p->window), p->title);
        }
    } else if (!strcmp(op, "show")) {
        bz_show_pane(p, bz_json_bool(args, "focus", FALSE));
    } else if (!strcmp(op, "hide")) {
        p->visible = FALSE;
        p->focused = FALSE;
        if (!bezel__g.headless && p->window) gtk_widget_hide(p->window);
    } else if (!strcmp(op, "focus")) {
        bz_show_pane(p, TRUE);
    } else if (!strcmp(op, "close")) {
        bz_close_pane(p, FALSE);
    } else if (!strcmp(op, "destroy")) {
        bz_close_pane(p, TRUE);
    } else if (!strcmp(op, "minimize") || !strcmp(op, "unminimize")) {
        p->minimized = !strcmp(op, "minimize");
        if (!bezel__g.headless && p->window && GTK_IS_WINDOW(p->window)) {
            if (p->minimized) gtk_window_iconify(GTK_WINDOW(p->window));
            else gtk_window_deiconify(GTK_WINDOW(p->window));
        }
    } else if (!strcmp(op, "maximize") || !strcmp(op, "unmaximize") ||
               !strcmp(op, "toggleMaximize")) {
        gboolean want = !strcmp(op, "toggleMaximize")
                            ? !p->maximized
                            : !strcmp(op, "maximize");
        if (want != p->maximized) {
            if (bezel__g.headless) {
                if (want) {
                    GdkRectangle wa;
                    bz_monitor_workarea(bz_pane_monitor(p), &wa);
                    p->restore_x = p->x;
                    p->restore_y = p->y;
                    p->restore_w = p->width;
                    p->restore_h = p->height;
                    p->x = wa.x;
                    p->y = wa.y;
                    p->width = wa.width;
                    p->height = wa.height;
                    p->outer_w = wa.width;
                    p->outer_h = wa.height;
                } else {
                    p->x = p->restore_x;
                    p->y = p->restore_y;
                    p->width = p->restore_w;
                    p->height = p->restore_h;
                    p->outer_w = p->restore_w;
                    p->outer_h = p->restore_h;
                }
                p->maximized = want;
                if (p->view)
                    gtk_widget_set_size_request(GTK_WIDGET(p->view), p->width,
                                                p->height);
                if (p->window && GTK_IS_WINDOW(p->window))
                    gtk_window_resize(GTK_WINDOW(p->window), p->width,
                                      p->height);
            } else if (p->window && GTK_IS_WINDOW(p->window)) {
                p->maximized = want;
                if (want) gtk_window_maximize(GTK_WINDOW(p->window));
                else gtk_window_unmaximize(GTK_WINDOW(p->window));
            }
        }
    } else if (!strcmp(op, "setFullscreen")) {
        gboolean val = bz_json_bool(args, "value", TRUE);
        p->fullscreen = val;
        if (!bezel__g.headless && p->window && GTK_IS_WINDOW(p->window)) {
            if (val) gtk_window_fullscreen(GTK_WINDOW(p->window));
            else gtk_window_unfullscreen(GTK_WINDOW(p->window));
        }
    } else if (!strcmp(op, "setSize") || !strcmp(op, "setMinSize")) {
        double w = 0, h = 0;
        if (!bz_json_num(args, "width", &w) || !bz_json_num(args, "height", &h) ||
            w < 1 || h < 1 || w > 16384 || h > 16384) {
            a->result = bezel_ipc_error("expected {width, height}");
        } else if (!strcmp(op, "setMinSize")) {
            p->min_w = bz_round(w);
            p->min_h = bz_round(h);
            bz_apply_min_size(p);
        } else {
            int nw = bz_round(w), nh = bz_round(h);
            p->width = nw;
            p->height = nh;
            p->outer_w = nw;
            p->outer_h = nh;
            if (bezel__g.headless) {
                if (p->view)
                    gtk_widget_set_size_request(GTK_WIDGET(p->view), nw, nh);
                if (p->window && GTK_IS_WINDOW(p->window))
                    gtk_window_resize(GTK_WINDOW(p->window), nw, nh);
                char buf[64];
                p->last_sent_w = nw;
                p->last_sent_h = nh;
                snprintf(buf, sizeof buf, "{\"width\":%d,\"height\":%d}", nw,
                         nh);
                bz_window_event(p, "resize", buf);
            } else if (p->window && GTK_IS_WINDOW(p->window)) {
                gtk_window_resize(GTK_WINDOW(p->window), nw, nh);
            }
        }
    } else if (!strcmp(op, "setPosition")) {
        double x = 0, y = 0;
        if (!bz_json_num(args, "x", &x) || !bz_json_num(args, "y", &y)) {
            a->result = bezel_ipc_error("expected {x, y}");
        } else {
            bz_place_pane(p, TRUE, x, y, FALSE);
            if (bezel__g.headless) {
                char buf[64];
                p->last_sent_x = p->x;
                p->last_sent_y = p->y;
                snprintf(buf, sizeof buf, "{\"x\":%d,\"y\":%d}", p->x, p->y);
                bz_window_event(p, "move", buf);
            }
        }
    } else if (!strcmp(op, "center")) {
        bz_place_pane(p, FALSE, 0, 0, TRUE);
        if (bezel__g.headless) {
            char buf[64];
            p->last_sent_x = p->x;
            p->last_sent_y = p->y;
            snprintf(buf, sizeof buf, "{\"x\":%d,\"y\":%d}", p->x, p->y);
            bz_window_event(p, "move", buf);
        }
    } else if (!strcmp(op, "setAlwaysOnTop")) {
        gboolean val = bz_json_bool(args, "value", TRUE);
        p->on_top = val;
        p->level = val ? 3 : 0;
        if (!bezel__g.headless && p->window && GTK_IS_WINDOW(p->window))
            gtk_window_set_keep_above(GTK_WINDOW(p->window), val);
    } else if (!strcmp(op, "setTheme")) {
        char *t = bz_json_str(args, "value");
        g_free(p->theme);
        p->theme = t;
        if (!bezel__g.headless && p->is_main) {
            GtkSettings *s = gtk_settings_get_default();
            if (s) {
                if (t)
                    g_object_set(s, "gtk-application-prefer-dark-theme",
                                 !strcmp(t, "dark"), NULL);
                else
                    gtk_settings_reset_property(
                        s, "gtk-application-prefer-dark-theme");
            }
        }
        char buf[64];
        snprintf(buf, sizeof buf, "{\"theme\":\"%s\"}", bz_pane_theme(p));
        bz_window_event(p, "theme", buf);
    } else if (!strcmp(op, "setVibrancy")) {
        char *mat = bz_json_str(args, "value");
        char *st = bz_json_str(args, "state");
        if (mat && !bz_material_valid(mat)) {
            g_free(mat);
            g_free(st);
            a->result = bezel_ipc_error("unknown window material");
            goto done;
        }
        if (st && !bz_material_state_valid(st)) {
            g_free(mat);
            g_free(st);
            a->result =
                bezel_ipc_error("state is followsWindow, active or inactive");
            goto done;
        }
        if (mat) {
            g_free(p->material);
            p->material = mat;
            p->vibrancy = TRUE;
        } else {
            p->vibrancy = bz_json_bool(args, "value", TRUE);
            if (p->vibrancy && !p->material)
                p->material = g_strdup("underWindowBackground");
        }
        if (st) {
            g_free(p->material_state);
            p->material_state = st;
        }
    } else if (!strcmp(op, "setCloseGuard")) {
        p->close_guard = bz_json_bool(args, "value", TRUE);
    } else if (!strcmp(op, "startDragging")) {
        if (!bezel__g.headless && p->window && GTK_IS_WINDOW(p->window)) {
            GdkDisplay *disp = gtk_widget_get_display(p->window);
            GdkSeat *seat = disp ? gdk_display_get_default_seat(disp) : NULL;
            GdkDevice *ptr = seat ? gdk_seat_get_pointer(seat) : NULL;
            if (ptr) {
                gint rx = 0, ry = 0;
                gdk_device_get_position(ptr, NULL, &rx, &ry);
                gtk_window_begin_move_drag(GTK_WINDOW(p->window), 1, rx, ry,
                                           GDK_CURRENT_TIME);
            }
        }
    } else {
        a->result = bezel_ipc_error("unknown window operation");
    }

done:
    return;
}

/* ---- menus & accelerators ---------------------------------------------- */

static gboolean bz_parse_accel(const char *accel, guint *keyval,
                               GdkModifierType *mods)
{
    *keyval = 0;
    *mods = 0;
    if (!accel || !*accel) return TRUE;

    char **parts = g_strsplit(accel, "+", -1);
    gboolean ok = TRUE;
    guint found = 0;

    for (int i = 0; parts[i] && ok; i++) {
        char *p = g_ascii_strdown(parts[i], -1);
        if (found) {
            ok = FALSE; /* key must come last */
        } else if (!strcmp(p, "cmdorctrl") || !strcmp(p, "ctrl") ||
                   !strcmp(p, "control")) {
            *mods |= GDK_CONTROL_MASK;
        } else if (!strcmp(p, "cmd") || !strcmp(p, "command") ||
                   !strcmp(p, "super")) {
            *mods |= GDK_SUPER_MASK;
        } else if (!strcmp(p, "shift")) {
            *mods |= GDK_SHIFT_MASK;
        } else if (!strcmp(p, "alt") || !strcmp(p, "option")) {
            *mods |= GDK_MOD1_MASK;
        } else if (strlen(p) == 1) {
            found = gdk_unicode_to_keyval((guint32)(unsigned char)p[0]);
        } else if (!strcmp(p, "enter")) {
            found = GDK_KEY_Return;
        } else if (!strcmp(p, "escape")) {
            found = GDK_KEY_Escape;
        } else if (!strcmp(p, "space")) {
            found = GDK_KEY_space;
        } else if (!strcmp(p, "tab")) {
            found = GDK_KEY_Tab;
        } else if (!strcmp(p, "backspace")) {
            found = GDK_KEY_BackSpace;
        } else if (!strcmp(p, "delete")) {
            found = GDK_KEY_Delete;
        } else if (!strcmp(p, "plus")) {
            found = GDK_KEY_plus;
        } else if (!strcmp(p, "up")) {
            found = GDK_KEY_Up;
        } else if (!strcmp(p, "down")) {
            found = GDK_KEY_Down;
        } else if (!strcmp(p, "left")) {
            found = GDK_KEY_Left;
        } else if (!strcmp(p, "right")) {
            found = GDK_KEY_Right;
        } else if (p[0] == 'f' && p[1] >= '1' && p[1] <= '9') {
            char *end = NULL;
            long f = strtol(p + 1, &end, 10);
            if (*end == '\0' && f >= 1 && f <= 20)
                found = GDK_KEY_F1 + (guint)(f - 1);
            else
                ok = FALSE;
        } else {
            ok = FALSE;
        }
        g_free(p);
    }
    g_strfreev(parts);
    if (!ok || !found) return FALSE;
    *keyval = found;
    return TRUE;
}

static void bz_menu_item_activate(GtkMenuItem *item, gpointer data)
{
    (void)item;
    const char *id = data;
    BzPane *target = NULL;
    if (bz.panes) {
        for (guint i = 0; i < bz.panes->len; i++) {
            BzPane *p = g_ptr_array_index(bz.panes, i);
            if (p->focused) {
                target = p;
                break;
            }
        }
    }
    if (!target) target = bz_find_pane_by_label("main");
    if (!target) return;
    BezelBuf b = { NULL, 0, 0, 0 };
    bezel__buf_str(&b, "{");
    bz_buf_kv_str(&b, "id", id, 1);
    bezel__buf_str(&b, "}");
    char *json = bezel__buf_take(&b);
    if (json) {
        bz_notify(target, "menu", json, TRUE);
        free(json);
    }
}

/* The menu titled `title` on `bar`, made on first use. */
static GtkWidget *bz_menu_sub(GtkWidget *bar, char *title)
{
    GHashTable *menus = g_object_get_data(G_OBJECT(bar), "menus");
    GtkWidget *sub = g_hash_table_lookup(menus, title);
    if (!sub) {
        GtkWidget *top = gtk_menu_item_new_with_label(title);
        sub = gtk_menu_new();
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(top), sub);
        gtk_menu_shell_append(GTK_MENU_SHELL(bar), top);
        g_hash_table_insert(menus, title, sub);
    }
    return sub;
}

static gboolean bz_menu_order_cb(const char *val, const char *val_end,
                                 void *bar)
{
    (void)val_end;
    char *title = bezel__json_decode_string(val);
    for (guint i = 0; title && i < bz.menu_items->len; i++) {
        BzMenuSpec *sp = g_ptr_array_index(bz.menu_items, i);
        if (strcmp(sp->menu, title)) continue;
        bz_menu_sub(bar, sp->menu);
        break;
    }
    free(title);
    return TRUE;
}

static void bz_build_pane_menu(BzPane *pane)
{
    if (!pane || bezel__g.headless || pane->frameless || pane->borderless ||
        pane->overlay_bar || !pane->vbox)
        return;
    if (pane->menubar) {
        gtk_widget_destroy(pane->menubar);
        pane->menubar = NULL;
    }
    if (!bz.menu_items || !bz.menu_items->len) return;

    GtkWidget *bar = gtk_menu_bar_new();
    GHashTable *menus = g_hash_table_new(g_str_hash, g_str_equal);
    g_object_set_data(G_OBJECT(bar), "menus", menus);
    /* The menus named in `order` first, then the others as they were added. */
    char *order = bz_json_raw(bz.menu_options_json, "order");
    bz_json_arr_each(order, bz_menu_order_cb, bar);
    g_free(order);
    for (guint i = 0; i < bz.menu_items->len; i++) {
        BzMenuSpec *sp = g_ptr_array_index(bz.menu_items, i);
        GtkWidget *sub = bz_menu_sub(bar, sp->menu);
        GtkWidget *mi = gtk_menu_item_new_with_label(sp->title);
        g_signal_connect(mi, "activate", G_CALLBACK(bz_menu_item_activate),
                         sp->id);
        gtk_menu_shell_append(GTK_MENU_SHELL(sub), mi);
    }
    g_object_set_data(G_OBJECT(bar), "menus", NULL);
    g_hash_table_destroy(menus);
    pane->menubar = bar;
    gtk_box_pack_start(GTK_BOX(pane->vbox), bar, FALSE, FALSE, 0);
    if (pane->visible) gtk_widget_show_all(bar);
}

static void bz_rebuild_all_menus(void)
{
    if (!bz.panes) return;
    for (guint i = 0; i < bz.panes->len; i++)
        bz_build_pane_menu(g_ptr_array_index(bz.panes, i));
}

/* ---- tray (dlopen libayatana-appindicator3 / libappindicator3) --------- */

static void bz_tray_load_lib(void)
{
    if (bz_ai.tried) return;
    bz_ai.tried = TRUE;
    static const char *const libs[] = {
        "libayatana-appindicator3.so.1",
        "libappindicator3.so.1",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(libs); i++) {
        void *h = dlopen(libs[i], RTLD_LAZY | RTLD_LOCAL);
        if (!h) continue;
        BzAiNewFn fn_new = (BzAiNewFn)dlsym(h, "app_indicator_new");
        BzAiSetStatusFn fn_st =
            (BzAiSetStatusFn)dlsym(h, "app_indicator_set_status");
        BzAiSetMenuFn fn_menu =
            (BzAiSetMenuFn)dlsym(h, "app_indicator_set_menu");
        if (fn_new && fn_st && fn_menu) {
            bz_ai.handle = h;
            bz_ai.new_fn = fn_new;
            bz_ai.set_status = fn_st;
            bz_ai.set_menu = fn_menu;
            bz_ai.set_title =
                (BzAiSetTitleFn)dlsym(h, "app_indicator_set_title");
            bz_ai.set_label =
                (BzAiSetLabelFn)dlsym(h, "app_indicator_set_label");
            bz_ai.set_icon_full =
                (BzAiSetIconFullFn)dlsym(h, "app_indicator_set_icon_full");
            bz_ai.set_theme_path = (BzAiSetThemePathFn)dlsym(
                h, "app_indicator_set_icon_theme_path");
            bz_ai.available = TRUE;
            return;
        }
        dlclose(h);
    }
}

static gboolean bz_tray_icon_resolvable(const char *name)
{
    if (!name || !*name) return FALSE;
    if (name[0] == '/') return access(name, R_OK) == 0;
    char *res = bezel_resource_path(name);
    if (res) {
        bezel_free(res);
        return TRUE;
    }
    char norm[BEZEL__PATH_MAX];
    if (!bezel__normalize_path(name, 0, norm, sizeof norm) &&
        bezel__find_asset(norm))
        return TRUE;
    return FALSE;
}

static gboolean bz_tray_items_valid(const char *items, int depth);

static gboolean bz_tray_item_check_cb(const char *val, const char *val_end,
                                      void *ctx)
{
    int depth = *(int *)ctx;
    char *it = g_strndup(val, (gsize)(val_end - val));
    gboolean ok = bz_json_is_object(it);
    if (ok && !bz_json_bool(it, "separator", FALSE)) {
        char *title = bz_json_str(it, "title");
        if (!title) ok = FALSE;
        g_free(title);
        if (ok && bz_json_has(it, "items") && !bz_json_is_null(it, "items")) {
            char *sub = bz_json_raw(it, "items");
            ok = sub && bz_tray_items_valid(sub, depth + 1);
            g_free(sub);
        } else if (ok) {
            char *id = bz_json_str(it, "id");
            if (!id || !*id) ok = FALSE;
            g_free(id);
        }
        if (ok && bz_json_has(it, "accelerator") &&
            !bz_json_is_null(it, "accelerator")) {
            char *acc = bz_json_str(it, "accelerator");
            guint kv = 0;
            GdkModifierType md = 0;
            if (!acc || !bz_parse_accel(acc, &kv, &md)) ok = FALSE;
            g_free(acc);
        }
    }
    g_free(it);
    return ok;
}

static gboolean bz_tray_items_valid(const char *items, int depth)
{
    if (!items || depth > 3 || *bezel__json_ws(items) != '[') return FALSE;
    return bz_json_arr_each(items, bz_tray_item_check_cb, &depth);
}

static void bz_free_notify(gpointer data, GClosure *closure)
{
    (void)closure;
    g_free(data);
}

static void bz_tray_item_chosen(GtkMenuItem *item, gpointer data)
{
    (void)item;
    const char *id = data;
    BzPane *main_pane = bz_find_pane_by_label("main");
    if (!main_pane) return;
    BezelBuf b = { NULL, 0, 0, 0 };
    bezel__buf_str(&b, "{");
    bz_buf_kv_str(&b, "id", id, 1);
    bz_buf_kv_bool(&b, "tray", TRUE, 0);
    bezel__buf_str(&b, "}");
    char *json = bezel__buf_take(&b);
    if (json) {
        bz_notify(main_pane, "menu", json, TRUE);
        free(json);
    }
}

static void bz_tray_show_main(GtkMenuItem *item, gpointer data)
{
    (void)item;
    (void)data;
    BzPane *main_pane = bz_find_pane_by_label("main");
    if (main_pane) bz_show_pane(main_pane, TRUE);
}

static void bz_tray_quit(GtkMenuItem *item, gpointer data)
{
    (void)item;
    (void)data;
    bz_request_quit(FALSE);
}

static GtkWidget *bz_tray_build_menu_from_json(const char *items);

static gboolean bz_tray_build_item_cb(const char *val, const char *val_end,
                                      void *ctx)
{
    GtkWidget *menu = ctx;
    char *it = g_strndup(val, (gsize)(val_end - val));
    if (bz_json_bool(it, "separator", FALSE)) {
        gtk_menu_shell_append(GTK_MENU_SHELL(menu),
                              gtk_separator_menu_item_new());
        g_free(it);
        return TRUE;
    }
    char *title = bz_json_str(it, "title");
    gboolean enabled = bz_json_bool(it, "enabled", TRUE);
    gboolean checked = bz_json_bool(it, "checked", FALSE);
    GtkWidget *mi = checked
                        ? gtk_check_menu_item_new_with_label(title ? title : "")
                        : gtk_menu_item_new_with_label(title ? title : "");
    if (checked)
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(mi), TRUE);
    gtk_widget_set_sensitive(mi, enabled);
    if (bz_json_has(it, "items") && !bz_json_is_null(it, "items")) {
        char *sub = bz_json_raw(it, "items");
        if (sub) {
            gtk_menu_item_set_submenu(GTK_MENU_ITEM(mi),
                                      bz_tray_build_menu_from_json(sub));
            g_free(sub);
        }
    } else {
        char *id = bz_json_str(it, "id");
        if (id) {
            g_signal_connect_data(mi, "activate",
                                  G_CALLBACK(bz_tray_item_chosen), id,
                                  bz_free_notify, 0);
        }
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), mi);
    g_free(title);
    g_free(it);
    return TRUE;
}

static GtkWidget *bz_tray_build_menu_from_json(const char *items)
{
    GtkWidget *menu = gtk_menu_new();
    bz_json_arr_each(items, bz_tray_build_item_cb, menu);
    return menu;
}

static GtkWidget *bz_tray_default_menu(void)
{
    GtkWidget *menu = gtk_menu_new();
    GtkWidget *show = gtk_menu_item_new_with_label("Show Window");
    g_signal_connect(show, "activate", G_CALLBACK(bz_tray_show_main), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), show);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
    GtkWidget *quit = gtk_menu_item_new_with_label("Quit");
    g_signal_connect(quit, "activate", G_CALLBACK(bz_tray_quit), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), quit);
    return menu;
}

static void bz_tray_cleanup_temp_icon(void)
{
    if (bz.tray.temp_icon_file) {
        unlink(bz.tray.temp_icon_file);
        g_clear_pointer(&bz.tray.temp_icon_file, g_free);
    }
    if (bz.tray.temp_icon_dir) {
        rmdir(bz.tray.temp_icon_dir);
        g_clear_pointer(&bz.tray.temp_icon_dir, g_free);
    }
}

static char *bz_tray_icon_path(const char *name)
{
    if (!name || !*name) return NULL;
    if (name[0] == '/') return g_strdup(name);
    char *res = bezel_resource_path(name);
    if (res) {
        char *copy = g_strdup(res);
        bezel_free(res);
        return copy;
    }
    char norm[BEZEL__PATH_MAX];
    if (!bezel__normalize_path(name, 0, norm, sizeof norm)) {
        const BezelAsset *a = bezel__find_asset(norm);
        if (a) {
            bz_tray_cleanup_temp_icon();
            const char *base = g_get_user_runtime_dir();
            char *tmpl = g_build_filename(base, "bezel-tray-XXXXXX", NULL);
            char *dir = g_mkdtemp_full(tmpl, 0700);
            if (dir) {
                const char *ext = strrchr(name, '.');
                char fname[32];
                snprintf(fname, sizeof fname, "icon%s",
                         (ext && strlen(ext) < 12) ? ext : ".png");
                char *fpath = g_build_filename(dir, fname, NULL);
                if (g_file_set_contents(fpath, (const char *)a->bytes,
                                        (gssize)a->len, NULL)) {
                    bz.tray.temp_icon_dir = dir;
                    bz.tray.temp_icon_file = fpath;
                    return g_strdup(fpath);
                }
                g_free(fpath);
                rmdir(dir);
                g_free(dir);
            } else {
                g_free(tmpl);
            }
        }
    }
    return NULL;
}

static void bz_apply_tray(void)
{
    if (!bz.running) return;
    if (bz.tray.gtk_menu) {
        gtk_widget_destroy(bz.tray.gtk_menu);
        bz.tray.gtk_menu = NULL;
    }
    if (!bz.tray.active) {
        if (bz.tray.indicator && bz_ai.set_status)
            bz_ai.set_status(bz.tray.indicator, 0 /* PASSIVE */);
        g_clear_object(&bz.tray.indicator);
        bz_tray_cleanup_temp_icon();
        return;
    }

    /* Build GTK menu (even in headless mode so state stays consistent). */
    if (!bz.tray.has_menu_key) {
        bz.tray.gtk_menu = bz_tray_default_menu();
    } else if (bz.tray.menu_json && strcmp(bz.tray.menu_json, "null")) {
        bz.tray.gtk_menu = bz_tray_build_menu_from_json(bz.tray.menu_json);
    }

    if (bezel__g.headless) return;

    bz_tray_load_lib();
    if (!bz_ai.available) {
        if (!bz_ai.warned) {
            bz_ai.warned = TRUE;
            g_printerr("bezel: tray unavailable: neither "
                       "libayatana-appindicator3.so.1 nor "
                       "libappindicator3.so.1 is installed\n");
        }
        return;
    }

    if (!bz.tray.indicator) {
        const char *id = g_get_prgname() ? g_get_prgname() : "bezel-app";
        bz.tray.indicator = bz_ai.new_fn(id, "application-x-executable",
                                         0 /* APPLICATION_STATUS */);
    }
    if (!bz.tray.indicator) return;

    char *ipath = bz_tray_icon_path(bz.tray.icon);
    if (ipath && bz_ai.set_icon_full) {
        char *dir = g_path_get_dirname(ipath);
        char *base = g_path_get_basename(ipath);
        char *dot = strrchr(base, '.');
        if (dot) *dot = '\0';
        if (bz_ai.set_theme_path) bz_ai.set_theme_path(bz.tray.indicator, dir);
        bz_ai.set_icon_full(bz.tray.indicator, ipath,
                            bz.tray.tooltip ? bz.tray.tooltip : "");
        g_free(dir);
        g_free(base);
    }
    g_free(ipath);

    if (bz_ai.set_title)
        bz_ai.set_title(bz.tray.indicator,
                        bz.tray.tooltip ? bz.tray.tooltip
                                        : bz.tray.title ? bz.tray.title : "");
    if (bz_ai.set_label)
        bz_ai.set_label(bz.tray.indicator, bz.tray.title ? bz.tray.title : "",
                        "");
    if (bz.tray.gtk_menu) {
        gtk_widget_show_all(bz.tray.gtk_menu);
        bz_ai.set_menu(bz.tray.indicator, GTK_MENU(bz.tray.gtk_menu));
    }
    bz_ai.set_status(bz.tray.indicator, 1 /* ACTIVE */);
}

static gboolean bz_apply_tray_idle(gpointer unused)
{
    (void)unused;
    g_mutex_lock(&bz.tray_mu);
    bz_apply_tray();
    g_mutex_unlock(&bz.tray_mu);
    return G_SOURCE_REMOVE;
}

/* ---- single instance and restart --------------------------------------- */

static gboolean bz_own_peer(int fd)
{
    struct ucred cred;
    socklen_t len = sizeof cred;
    return getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 &&
           cred.uid == getuid();
}

static void bz_sock_timeouts(int fd, int seconds)
{
    struct timeval wait = { .tv_sec = seconds, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof wait);
}

static gboolean bz_hand_over(const struct sockaddr_un *addr, const char *data,
                             size_t len)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return FALSE;
    bz_sock_timeouts(fd, 3);
    gboolean taken = FALSE;
    if (!connect(fd, (const struct sockaddr *)addr, sizeof *addr) &&
        bz_own_peer(fd)) {
        const char *p = data;
        size_t left = len;
        ssize_t n = 0;
        while (left && (n = send(fd, p, left, MSG_NOSIGNAL)) > 0) {
            p += n;
            left -= (size_t)n;
        }
        if (!left && !shutdown(fd, SHUT_WR)) {
            char ack = 0;
            do n = read(fd, &ack, 1);
            while (n < 0 && errno == EINTR);
            taken = (n == 1);
        }
    }
    close(fd);
    return taken;
}

static void bz_deliver_instances(void)
{
    if (!bz.loaded || bz.stopping || !bz.pending_instances ||
        !bz.pending_instances->len)
        return;
    BzPane *main_pane = bz_find_pane_by_label("main");
    if (!main_pane) return;
    gboolean page = (bezel__g.caps & BEZEL_CAP_EVENTS) != 0;
    while (main_pane && bz.pending_instances->len) {
        char *json = g_ptr_array_steal_index(bz.pending_instances, 0);
        bz_notify(main_pane, "second-instance", json, page);
        g_free(json);
        main_pane = bz_find_pane_by_label("main");
    }
    if (!bezel__g.headless) bz_show_pane(main_pane, TRUE);
}

typedef struct BzClientMsg {
    int client_fd;
    char *json;
} BzClientMsg;

static gboolean bz_take_over_main(gpointer data)
{
    BzClientMsg *m = data;
    if (!g_atomic_int_get(&bz.ended) && !bz.stopping) {
        if (!bz.pending_instances)
            bz.pending_instances = g_ptr_array_new_with_free_func(g_free);
        if (bz.pending_instances->len < 32)
            g_ptr_array_add(bz.pending_instances, m->json);
        else
            g_free(m->json);
        m->json = NULL;
        (void)send(m->client_fd, "1", 1, MSG_NOSIGNAL);
        bz_deliver_instances();
    }
    close(m->client_fd);
    g_free(m->json);
    g_free(m);
    return G_SOURCE_REMOVE;
}

static gpointer bz_take_over_thread(gpointer data)
{
    int client = GPOINTER_TO_INT(data);
    fcntl(client, F_SETFD, FD_CLOEXEC);
    fcntl(client, F_SETFL, 0);
    bz_sock_timeouts(client, 1);

    GByteArray *in = g_byte_array_new();
    gint64 end = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
    char buf[4096];
    ssize_t got = -1;

    if (bz_own_peer(client)) {
        while (in->len <= BZ_INSTANCE_MAX && g_get_monotonic_time() < end &&
               (got = read(client, buf, sizeof buf)) > 0) {
            g_byte_array_append(in, (const guint8 *)buf, (guint)got);
        }
    }
    gboolean ok = (got == 0 && in->len > 0 && in->len <= BZ_INSTANCE_MAX &&
                   g_utf8_validate((const char *)in->data, (gssize)in->len,
                                   NULL) &&
                   !g_atomic_int_get(&bz.ended));
    if (!ok) {
        g_byte_array_free(in, TRUE);
        close(client);
        return NULL;
    }
    guint8 nul = 0;
    g_byte_array_append(in, &nul, 1);
    BzClientMsg *m = g_new0(BzClientMsg, 1);
    m->client_fd = client;
    m->json = (char *)g_byte_array_free(in, FALSE);
    g_idle_add(bz_take_over_main, m);
    return NULL;
}

static gboolean bz_instance_accept(gint fd, GIOCondition cond, gpointer data)
{
    (void)cond;
    (void)data;
    for (;;) {
        int client = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
        if (client < 0) break;
        GThread *t = g_thread_try_new("bz-inst", bz_take_over_thread,
                                      GINT_TO_POINTER(client), NULL);
        if (t) g_thread_unref(t);
        else close(client);
    }
    return G_SOURCE_CONTINUE;
}

static void bz_stop_instance_listener(void)
{
    if (bz.instance_watch_id) {
        g_source_remove(bz.instance_watch_id);
        bz.instance_watch_id = 0;
    }
    if (bz.instance_sock_fd >= 0) {
        close(bz.instance_sock_fd);
        bz.instance_sock_fd = -1;
    }
    if (bz.instance_sock_path[0]) {
        unlink(bz.instance_sock_path);
        bz.instance_sock_path[0] = '\0';
    }
    if (bz.instance_lock_fd >= 0) {
        close(bz.instance_lock_fd);
        bz.instance_lock_fd = -1;
    }
}

static gboolean bz_instance_dir(char *out, size_t size)
{
    struct stat st;
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg && xdg[0] == '/' && stat(xdg, &st) == 0 && S_ISDIR(st.st_mode) &&
        st.st_uid == getuid() && (st.st_mode & 0777) == 0700) {
        int n = snprintf(out, size, "%s/bezel", xdg);
        if (n > 0 && (size_t)n < size) {
            mkdir(out, 0700);
            if (stat(out, &st) == 0 && S_ISDIR(st.st_mode) &&
                st.st_uid == getuid())
                return TRUE;
        }
    }
    const char *cache = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    int n = -1;
    if (cache && cache[0] == '/')
        n = snprintf(out, size, "%s/bezel", cache);
    else if (home && home[0] == '/')
        n = snprintf(out, size, "%s/.cache/bezel", home);
    if (n <= 0 || (size_t)n >= size) return FALSE;
    g_mkdir_with_parents(out, 0700);
    chmod(out, 0700);
    return stat(out, &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid();
}

static char *bz_build_instance_json(int argc, const char *const *argv)
{
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof cwd)) cwd[0] = '\0';
    GPtrArray *own = argv ? NULL : bz_read_cmdline();
    int count = argv ? argc : (int)own->len;

    for (int pass = 0; pass < 2; pass++) {
        BezelBuf b = { NULL, 0, 0, 0 };
        bezel__buf_str(&b, "{\"args\":[");
        if (pass == 0) {
            for (int i = 0; i < count; i++) {
                const char *s = argv ? argv[i] : g_ptr_array_index(own, i);
                if (i) bezel__buf_str(&b, ",");
                bezel__buf_json_str(&b, s ? s : "");
            }
        }
        bezel__buf_str(&b, "],\"cwd\":");
        bezel__buf_json_str(&b, cwd);
        bezel__buf_str(&b, "}");
        char *out = bezel__buf_take(&b);
        if (out && strlen(out) <= BZ_INSTANCE_MAX) {
            if (own) g_ptr_array_free(own, TRUE);
            return out;
        }
        free(out);
        g_printerr("bezel: the arguments are too long to hand over\n");
    }
    if (own) g_ptr_array_free(own, TRUE);
    return NULL;
}

int bezel_single_instance(const char *app_id, int argc, const char *const *argv)
{
    char dir[512], lock_path[600];
    struct sockaddr_un addr;
    struct stat st;
    if (!app_id || !*app_id || argc < 0) return -1;
    if (bz.instance_sock_fd >= 0) return 1;
    if (!bz_instance_dir(dir, sizeof dir)) return -1;

    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    size_t h = bezel__hash(app_id);
    snprintf(lock_path, sizeof lock_path, "%s/bz-%016zx.lock", dir, h);
    if (snprintf(addr.sun_path, sizeof addr.sun_path, "%s/bz-%016zx.sock", dir,
                 h) >= (int)sizeof addr.sun_path)
        return -1;

    int lock = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0) return -1;
    if (fstat(lock, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid()) {
        close(lock);
        return -1;
    }

    char *payload = NULL;
    for (int tries = 0; flock(lock, LOCK_EX | LOCK_NB); tries++) {
        if (!payload) payload = bz_build_instance_json(argc, argv);
        if (payload && bz_hand_over(&addr, payload, strlen(payload))) {
            free(payload);
            close(lock);
            return 0;
        }
        if (tries >= 250) {
            g_printerr("bezel: another instance holds the lock but does not "
                       "answer\n");
            free(payload);
            close(lock);
            return -1;
        }
        usleep(20000);
    }
    free(payload);

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    unlink(addr.sun_path);
    if (fd < 0 || bind(fd, (struct sockaddr *)&addr, sizeof addr) ||
        chmod(addr.sun_path, 0600) || listen(fd, 16)) {
        if (fd >= 0) close(fd);
        close(lock);
        return -1;
    }
    bz.instance_lock_fd = lock;
    bz.instance_sock_fd = fd;
    snprintf(bz.instance_sock_path, sizeof bz.instance_sock_path, "%s",
             addr.sun_path);
    bz.instance_watch_id =
        g_unix_fd_add(fd, G_IO_IN, bz_instance_accept, NULL);
    return 1;
}

static void bz_relaunch(void)
{
    /* An AppImage is mounted only while it runs: start the file itself. */
    char *appdir = bz_own_appdir();
    const char *image = appdir ? getenv("APPIMAGE") : NULL;
    g_free(appdir);
    char *exe = image && image[0] == '/' && !access(image, X_OK)
                    ? g_strdup(image)
                    : bz_self_exe();
    GPtrArray *cmd = bz_read_cmdline();
    if (!exe) {
        g_printerr("bezel: could not restart\n");
        g_ptr_array_free(cmd, TRUE);
        return;
    }
    char pid_str[24];
    snprintf(pid_str, sizeof pid_str, "%d", (int)getpid());
    size_t argc = cmd->len > 1 ? cmd->len - 1 : 0;
    char **argv = g_new0(char *, argc + 7);
    size_t n = 0;
    argv[n++] = "/bin/sh";
    argv[n++] = "-c";
    argv[n++] =
        "i=0; while kill -0 \"$1\" 2>/dev/null && [ $i -lt 600 ]; do "
        "sleep 0.1; i=$((i+1)); done; shift; exec \"$0\" \"$@\"";
    argv[n++] = exe;
    argv[n++] = pid_str;
    for (guint i = 1; i < cmd->len; i++)
        argv[n++] = g_ptr_array_index(cmd, i);
    argv[n] = NULL;

    pid_t child = fork();
    if (child == 0) {
        /* Close all open descriptors except stdin/stdout/stderr. */
        long max_fd = sysconf(_SC_OPEN_MAX);
        if (max_fd < 256 || max_fd > 65536) max_fd = 1024;
        for (int fd = 3; fd < max_fd; fd++) close(fd);
        execv("/bin/sh", argv);
        _exit(127);
    } else if (child < 0) {
        g_printerr("bezel: could not restart\n");
    }
    g_free(argv);
    g_free(exe);
    g_ptr_array_free(cmd, TRUE);
}

static void bz_restart_main(void *arg)
{
    int *rc = arg;
    if (!bz.running || bz.stopping) return;
    if (bezel__g.headless) {
        if (getenv(BZ_RESTARTED)) return;
        setenv(BZ_RESTARTED, "1", 1);
    }
    bz.restart = TRUE;
    *rc = 0;
    bz_stop(BEZEL_EXIT_OK);
}

int bezel_restart(void)
{
    int rc = -1;
    bz_on_main_sync(bz_restart_main, &rc);
    return rc;
}

/* ---- stop & lifecycle -------------------------------------------------- */

static void bz_stop(int code)
{
    if (!bz.running || bz.stopping) return;
    bz.stopping = TRUE;
    bz.exit_code = code;
    bz_stop_instance_listener();
    /* An open dialog runs its own loop, which gtk_main_quit does not end. */
    GList *tops = gtk_window_list_toplevels();
    g_list_foreach(tops, (GFunc)(void (*)(void))g_object_ref, NULL);
    for (GList *it = tops; it; it = it->next)
        if (GTK_IS_DIALOG(it->data))
            gtk_dialog_response(GTK_DIALOG(it->data), GTK_RESPONSE_CANCEL);
    g_list_free_full(tops, g_object_unref);
    gtk_main_quit();
}

static gboolean bz_idle_quit(gpointer data)
{
    bz_stop(GPOINTER_TO_INT(data));
    return G_SOURCE_REMOVE;
}

void bezel_quit(int exit_code)
{
    g_idle_add(bz_idle_quit, GINT_TO_POINTER(exit_code));
}

static int bz_eval_window(uint32_t serial, const char *js);

int bezel_run(const BezelWindowConfig *cfg, const char *entry_url,
              const char *startup_eval_js, const char *screenshot_path,
              int auto_exit_ms)
{
    BezelWindowConfig defaults = BEZEL_WINDOW_CONFIG_DEFAULT;
    if (!cfg) cfg = &defaults;
    if (bz.running) {
        g_printerr("bezel: bezel_run is already running\n");
        return BEZEL_EXIT_USAGE;
    }
    if ((startup_eval_js && !g_utf8_validate(startup_eval_js, -1, NULL)) ||
        (entry_url && !g_utf8_validate(entry_url, -1, NULL))) {
        g_printerr("bezel: arguments must be valid UTF-8\n");
        return BEZEL_EXIT_USAGE;
    }
    if (!gtk_init_check(NULL, NULL)) {
        g_printerr("bezel: no display; headless mode still needs X11 or "
                   "Wayland (try xvfb-run)\n");
        return BEZEL_EXIT_USAGE;
    }

    bz.main_thread = g_thread_self();
    g_atomic_int_set(&bz.ended, 0);
    bz.starting = TRUE;
    bz.cfg = *cfg;
    bezel__g.headless = cfg->headless != 0;
    bezel__g.diag = cfg->headless || cfg->devtools;
    bezel__g.eval_window = bz_eval_window;
    bezel__g.send_data = bz_send_data;
    bezel__g.take_data = bz_take_data;
    bezel__g.eval_sink = NULL;
    bezel__g.eval_token[0] = 0;

    bz.entry = g_strdup(bezel__set_entry(entry_url));
    bz.eval_js = (startup_eval_js && *startup_eval_js)
                     ? g_strdup(startup_eval_js)
                     : NULL;
    bz.shot_path = (screenshot_path && *screenshot_path)
                       ? g_strdup(screenshot_path)
                       : NULL;
    bz.auto_exit_ms = auto_exit_ms;
    bz.has_tasks = bz.eval_js || bz.shot_path;
    bz.tasks_pending = bz.has_tasks;
    bz.loaded = bz.failed = bz.stopping = bz.restart = FALSE;
    bz.exit_code = BEZEL_EXIT_OK;
    bz.next_serial = 0;

    /* Run start handler before creating the main window. It may set window
     * options, open child windows, or spawn threads. */
    int code = bezel__start_app();
    if (code) {
        bz.starting = FALSE;
        g_atomic_int_set(&bz.ended, 1);
        bz_abort_pending_sync();
        if (bz.panes) {
            while (bz.panes->len) {
                BzPane *p = g_ptr_array_index(bz.panes, 0);
                bz_forget_pane(p);
                if (p->window) gtk_widget_destroy(p->window);
                bz_pane_free(p);
            }
            g_clear_pointer(&bz.panes, g_ptr_array_unref);
        }
        g_clear_pointer(&bz.entry, g_free);
        g_clear_pointer(&bz.eval_js, g_free);
        g_clear_pointer(&bz.shot_path, g_free);
        g_clear_object(&bz.web_context);
        return code;
    }

    char *open_err =
        bz_open_pane("main", bz.main_options_json, TRUE, &bz.cfg, bz.entry);

    if (open_err) {
        g_printerr("bezel: cannot open main window: %s\n", open_err);
        g_free(open_err);
        bz.starting = FALSE;
        g_atomic_int_set(&bz.ended, 1);
        bz_abort_pending_sync();
        return BEZEL_EXIT_FAILED;
    }

    bz.running = TRUE;
    bz.started = TRUE;
    bz.starting = FALSE;

    g_mutex_lock(&bz.tray_mu);
    if (bz.tray.active) bz_apply_tray();
    g_mutex_unlock(&bz.tray_mu);

    if (auto_exit_ms > 0)
        bz.deadline_id = g_timeout_add((guint)auto_exit_ms, bz_on_deadline,
                                       NULL);

    gtk_main();

    code = bz.exit_code;
    bz.running = FALSE;
    bz.started = FALSE;
    g_atomic_int_set(&bz.ended, 1);
    bz_abort_pending_sync();
    bz_stop_instance_listener();
    bezel__g.eval_sink = NULL;
    if (bz.deadline_id) {
        g_source_remove(bz.deadline_id);
        bz.deadline_id = 0;
    }
    if (bz.panes) {
        while (bz.panes->len) {
            BzPane *p = g_ptr_array_index(bz.panes, 0);
            bz_forget_pane(p);
            if (p->window) {
                g_signal_handlers_disconnect_by_data(p->window, p);
                gtk_widget_destroy(p->window);
            }
            bz_pane_free(p);
        }
        g_clear_pointer(&bz.panes, g_ptr_array_unref);
    }
    g_clear_pointer(&bz.blobs, g_hash_table_destroy);
    g_mutex_lock(&bz.tray_mu);
    if (bz.tray.gtk_menu) {
        gtk_widget_destroy(bz.tray.gtk_menu);
        bz.tray.gtk_menu = NULL;
    }
    if (bz.tray.indicator && bz_ai.set_status)
        bz_ai.set_status(bz.tray.indicator, 0);
    g_clear_object(&bz.tray.indicator);
    bz_tray_cleanup_temp_icon();
    g_mutex_unlock(&bz.tray_mu);

    g_clear_object(&bz.web_context);
    g_clear_pointer(&bz.entry, g_free);
    g_clear_pointer(&bz.eval_js, g_free);
    g_clear_pointer(&bz.shot_path, g_free);
    fflush(stdout);

    if (bz.restart) bz_relaunch();
    return code;
}

/* ---- C API ------------------------------------------------------------- */

int bezel_set_page_origin(const char *origin)
{
    if (bz.running) return -1;
    return bezel__set_origin(origin);
}

char *bezel_resource_path(const char *name)
{
    char norm[BEZEL__PATH_MAX];
    size_t n = name ? strlen(name) : 0;
    if (!n || name[n - 1] == '/' ||
        (name[n - 1] == '.' && (n == 1 || name[n - 2] == '/')) ||
        bezel__normalize_path(name, 0, norm, sizeof norm))
        return NULL;

    /* 1. This program's own AppImage. */
    char *appdir = bz_own_appdir();
    if (appdir) {
        char *p = g_strdup_printf("%s/usr/share/resources%s", appdir, norm);
        char *out = access(p, F_OK) == 0 ? bezel__strdup(p) : NULL;
        g_free(p);
        g_free(appdir);
        if (out) return out;
    }
    /* 2. Relative to executable: ../share/resources or alongside executable. */
    char *exe = bz_self_exe();
    if (exe) {
        char *dir = g_path_get_dirname(exe);
        char *share = g_strdup_printf("%s/../share/resources%s", dir, norm);
        char *real = realpath(share, NULL);
        if (real && access(real, F_OK) == 0) {
            char *out = bezel__strdup(real);
            free(real);
            g_free(share);
            g_free(dir);
            g_free(exe);
            return out;
        }
        free(real);
        g_free(share);

        char *beside = g_strdup_printf("%s%s", dir, norm);
        if (access(beside, F_OK) == 0) {
            char *out = bezel__strdup(beside);
            g_free(beside);
            g_free(dir);
            g_free(exe);
            return out;
        }
        g_free(beside);
        g_free(dir);
        g_free(exe);
    }
    return NULL;
}

int bezel_set_window_options(const char *json)
{
    if (!json) {
        g_clear_pointer(&bz.main_options_json, g_free);
        return 0;
    }
    if (!bz_json_is_object(json) || bz_option_problem(json)) return -1;
    g_free(bz.main_options_json);
    bz.main_options_json = g_strdup(json);
    return 0;
}

char *bezel_window_call(const char *label, const char *op,
                        const char *args_json)
{
    if (!op || !*op) return bezel_ipc_error("unknown window operation");
    if (args_json && *args_json && !bezel__json_valid(args_json))
        return bezel_ipc_error("invalid JSON");
    BzWinCallArg a = { label, op, args_json, NULL };
    if (!bz_on_main_sync(bz_window_op_main, &a))
        return bezel_ipc_error("app is not running");
    return a.result;
}

void bezel_set_window_handler(BezelWindowHandler handler, void *ctx)
{
    bz.window_handler = handler;
    bz.window_ctx = ctx;
}

static gboolean bz_menu_add_idle(gpointer data)
{
    BzMenuSpec *sp = data;
    if (!bz.menu_items) bz.menu_items = g_ptr_array_new();
    g_ptr_array_add(bz.menu_items, sp);
    if (bz.started) bz_rebuild_all_menus();
    return G_SOURCE_REMOVE;
}

int bezel_menu_add(const char *menu, const char *id, const char *title,
                   const char *accelerator)
{
    guint kv = 0;
    GdkModifierType mods = 0;
    if (!menu || !*menu || !id || !*id || !title || !*title) return -1;
    if (accelerator && *accelerator && !bz_parse_accel(accelerator, &kv, &mods))
        return -1;
    BzMenuSpec *sp = g_new0(BzMenuSpec, 1);
    sp->menu = g_strdup(menu);
    sp->id = g_strdup(id);
    sp->title = g_strdup(title);
    sp->keyval = kv;
    sp->mods = mods;
    if (bz_is_main_thread()) {
        bz_menu_add_idle(sp);
    } else {
        g_idle_add(bz_menu_add_idle, sp);
    }
    return 0;
}

static gboolean bz_menu_order_elem_cb(const char *val, const char *val_end,
                                      void *ctx)
{
    (void)val_end;
    (void)ctx;
    if (*val != '"') return FALSE;
    char *s = bezel__json_decode_string(val);
    gboolean ok = s && *s;
    free(s);
    return ok;
}

static gboolean bz_menu_opt_kv_cb(const char *key, const char *val,
                                  const char *val_end, void *ctx)
{
    gboolean *win_close = ctx;
    if (!strcmp(key, "windowClose")) {
        if (!strncmp(val, "true", 4) && val_end - val == 4) {
            *win_close = TRUE;
            return TRUE;
        }
        if (!strncmp(val, "false", 5) && val_end - val == 5) {
            *win_close = FALSE;
            return TRUE;
        }
        return FALSE;
    }
    if (!strcmp(key, "order")) {
        if (*val != '[') return FALSE;
        char *arr = g_strndup(val, (gsize)(val_end - val));
        gboolean ok = bz_json_arr_each(arr, bz_menu_order_elem_cb, NULL);
        g_free(arr);
        return ok;
    }
    return FALSE;
}

static gboolean bz_menu_options_idle(gpointer json)
{
    gboolean win_close = TRUE;
    if (json) bz_json_obj_each(json, bz_menu_opt_kv_cb, &win_close);
    g_free(bz.menu_options_json);
    bz.menu_options_json = json;
    bz.menu_window_close = win_close;
    if (bz.started) bz_rebuild_all_menus();
    return G_SOURCE_REMOVE;
}

int bezel_set_menu_options(const char *json)
{
    gboolean win_close = TRUE;
    if (json && (!bz_json_is_object(json) ||
                 !bz_json_obj_each(json, bz_menu_opt_kv_cb, &win_close)))
        return -1;
    if (bz_is_main_thread()) bz_menu_options_idle(g_strdup(json));
    else g_idle_add(bz_menu_options_idle, g_strdup(json));
    return 0;
}

int bezel_set_media_permissions(uint32_t mask)
{
    bz.media_mask = mask;
    return 0;
}

static void bz_app_activate_main(void *unused)
{
    (void)unused;
    if (bezel__g.headless || !bz.panes) return;
    for (guint i = 0; i < bz.panes->len; i++) {
        BzPane *p = g_ptr_array_index(bz.panes, i);
        if (p->visible && p->window && GTK_IS_WINDOW(p->window))
            gtk_window_present(GTK_WINDOW(p->window));
    }
}

int bezel_app_activate(void)
{
    if (!bz.running) return 0;
    return bz_on_main_sync(bz_app_activate_main, NULL) ? 0 : -1;
}

static void bz_app_hide_main(void *unused)
{
    (void)unused;
    if (bezel__g.headless || !bz.panes) return;
    for (guint i = 0; i < bz.panes->len; i++) {
        BzPane *p = g_ptr_array_index(bz.panes, i);
        p->visible = FALSE;
        p->focused = FALSE;
        if (p->window) gtk_widget_hide(p->window);
    }
}

int bezel_app_hide(void)
{
    if (!bz.running) return 0;
    return bz_on_main_sync(bz_app_hide_main, NULL) ? 0 : -1;
}

static void bz_set_dock_main(void *arg)
{
    gboolean hide = *(gboolean *)arg;
    bz.no_dock = hide;
    if (bezel__g.headless || !bz.panes) return;
    for (guint i = 0; i < bz.panes->len; i++) {
        BzPane *p = g_ptr_array_index(bz.panes, i);
        if (p->window && GTK_IS_WINDOW(p->window))
            gtk_window_set_skip_taskbar_hint(GTK_WINDOW(p->window), hide);
    }
}

int bezel_set_dock_icon(int visible)
{
    gboolean hide = !visible;
    if (!bz.running) {
        bz.no_dock = hide;
        return 0;
    }
    return bz_on_main_sync(bz_set_dock_main, &hide) ? 0 : -1;
}

/* ---- eval & events ----------------------------------------------------- */

typedef struct BzEvalJob {
    uint32_t serial;
    char *js;
} BzEvalJob;

static gboolean bz_idle_eval_win(gpointer data)
{
    BzEvalJob *j = data;
    BzPane *p = j->serial ? bz_find_pane_by_serial(j->serial)
                          : bz_find_pane_by_label("main");
    if (p) bz_eval_on_pane(p, j->js);
    g_free(j->js);
    g_free(j);
    return G_SOURCE_REMOVE;
}

static int bz_eval_window(uint32_t serial, const char *js)
{
    if (!js || !g_utf8_validate(js, -1, NULL) || g_atomic_int_get(&bz.ended))
        return -1;
    BzEvalJob *j = g_new0(BzEvalJob, 1);
    j->serial = serial;
    j->js = g_strdup(js);
    g_idle_add(bz_idle_eval_win, j);
    return 0;
}

int bezel_eval_js(const char *js)
{
    return bz_eval_window(0, js);
}

typedef struct BzEmitJob {
    char *label; /* NULL = all windows */
    char *name;
    uint8_t *data;
    size_t len;
    int bytes;
} BzEmitJob;

static gboolean bz_emit_idle(gpointer arg)
{
    BzEmitJob *j = arg;
    if (!bz.stopping && bz.panes) {
        for (guint i = 0; i < bz.panes->len; i++) {
            BzPane *p = g_ptr_array_index(bz.panes, i);
            if (j->label && strcmp(p->label, j->label)) continue;
            if (!j->bytes && j->len < BEZEL__LARGE) {
                char *js = bezel__event_js(j->name, (const char *)j->data);
                if (js) {
                    bz_eval_on_pane(p, js);
                    bezel_free(js);
                }
            } else {
                BezelBuf head = { NULL, 0, 0, 0 };
                bezel__buf_str(&head, "window.__bezel&&window.__bezel._b(");
                bezel__buf_json_str(&head, j->name);
                bezel__buf_str(&head, ",");
                char *h = bezel__buf_take(&head);
                if (h) {
                    BzSendJob *sj = g_new0(BzSendJob, 1);
                    sj->serial = p->serial;
                    sj->head = g_strdup(h);
                    sj->len = j->len;
                    sj->bytes = j->bytes;
                    if (j->len) {
                        sj->data = g_malloc(j->len + 1);
                        memcpy(sj->data, j->data, j->len);
                        sj->data[j->len] = '\0';
                    } else {
                        sj->data = g_malloc0(1);
                    }
                    free(h);
                    bz_send_body_idle(sj);
                }
            }
        }
    }
    g_free(j->label);
    g_free(j->name);
    g_free(j->data);
    g_free(j);
    return G_SOURCE_REMOVE;
}

static int bz_queue_emit(const char *label, const char *name, const void *data,
                         size_t len, int bytes)
{
    if (!bezel__name_valid(name)) return -1;
    if (label && *label && !bezel__label_valid(label)) return -1;
    if (bytes && !data && len) return -1;
    if (!bytes) {
        const char *json = data ? (const char *)data : "null";
        if (!bezel__json_valid(json)) return -1;
        data = json;
        len = strlen(json);
    }
    if (g_atomic_int_get(&bz.ended)) return -1;
    BzEmitJob *j = g_new0(BzEmitJob, 1);
    j->label = (label && *label) ? g_strdup(label) : NULL;
    j->name = g_strdup(name);
    j->len = len;
    j->bytes = bytes;
    if (len) {
        j->data = g_malloc(len + 1);
        memcpy(j->data, data, len);
        j->data[len] = '\0';
    } else {
        j->data = g_malloc0(1);
    }
    g_idle_add(bz_emit_idle, j);
    return 0;
}

int bezel_emit_event(const char *name, const char *json)
{
    return bz_queue_emit(NULL, name, json, 0, 0);
}

int bezel_emit_event_to(const char *label, const char *name, const char *json)
{
    return bz_queue_emit(label, name, json, 0, 0);
}

int bezel_emit_bytes(const char *label, const char *name, const void *bytes,
                     size_t len)
{
    return bz_queue_emit(label, name, bytes, len, 1);
}

int bezel_window_set_title(const char *title)
{
    if (!title) return -1;
    BezelBuf b = { NULL, 0, 0, 0 };
    bezel__buf_str(&b, "{");
    bz_buf_kv_str(&b, "title", title, 1);
    bezel__buf_str(&b, "}");
    char *json = bezel__buf_take(&b);
    if (!json) return -1;
    char *err = bezel_window_call("main", "setTitle", json);
    free(json);
    if (err) {
        bezel_free(err);
        return -1;
    }
    return 0;
}

/* ---- dialogs ----------------------------------------------------------- */

static GtkWindow *bz_dialog_parent(void)
{
    BzPane *main_pane = bz_find_pane_by_label("main");
    return (main_pane && main_pane->window && GTK_IS_WINDOW(main_pane->window))
               ? GTK_WINDOW(main_pane->window)
               : NULL;
}

static void bz_dialog_add_filter(GtkWidget *dialog, const char *extensions_csv)
{
    if (!extensions_csv || !*extensions_csv) return;
    GtkFileFilter *filter = gtk_file_filter_new();
    char **parts = g_strsplit(extensions_csv, ",", -1);
    int added = 0;
    for (int i = 0; parts[i]; i++) {
        const char *ext = g_strstrip(parts[i]);
        while (*ext == '.' || *ext == '*') ext++;
        if (!*ext) continue;
        char *pattern = g_strconcat("*.", ext, NULL);
        gtk_file_filter_add_pattern(filter, pattern);
        g_free(pattern);
        added++;
    }
    g_strfreev(parts);
    gtk_file_filter_set_name(filter, extensions_csv);
    if (added)
        gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
    else
        g_object_unref(g_object_ref_sink(filter));
}

static void bz_dialog_start_at(GtkWidget *dialog, const char *path,
                               gboolean save)
{
    if (!path || path[0] != '/') return;
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), path);
        return;
    }
    char *dir = g_path_get_dirname(path);
    gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), dir);
    g_free(dir);
    if (save) {
        char *base = g_path_get_basename(path);
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), base);
        g_free(base);
    }
}

static gboolean bz_dialog_accepted(GtkWidget *dialog)
{
    return !bz.stopping &&
           gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT;
}

static char *bz_run_chooser_single(GtkWidget *dialog)
{
    char *path = NULL;
    if (bz_dialog_accepted(dialog)) {
        char *name = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (name) path = bezel__strdup(name);
        g_free(name);
    }
    gtk_widget_destroy(dialog);
    return path;
}

static char *bz_dialog_open_file(const char *title, const char *extensions_csv)
{
    if (bezel__g.headless || !gtk_init_check(NULL, NULL)) return NULL;
    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        title && *title ? title : "Open File", bz_dialog_parent(),
        GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL, "_Open",
        GTK_RESPONSE_ACCEPT, NULL);
    bz_dialog_add_filter(dialog, extensions_csv);
    return bz_run_chooser_single(dialog);
}

static char *bz_dialog_save_file(const char *title, const char *default_name)
{
    if (bezel__g.headless || !gtk_init_check(NULL, NULL)) return NULL;
    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        title && *title ? title : "Save File", bz_dialog_parent(),
        GTK_FILE_CHOOSER_ACTION_SAVE, "_Cancel", GTK_RESPONSE_CANCEL, "_Save",
        GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dialog),
                                                   TRUE);
    if (default_name && *default_name) {
        char *base = g_path_get_basename(default_name);
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), base);
        g_free(base);
    }
    return bz_run_chooser_single(dialog);
}

static char *bz_dialog_open(const char *options_json)
{
    if (bezel__g.headless || !gtk_init_check(NULL, NULL)) return NULL;
    if (!bz_json_is_object(options_json)) return NULL;
    char *title = bz_json_str(options_json, "title");
    char *exts = bz_json_str(options_json, "extensions");
    char *def_path = bz_json_str(options_json, "defaultPath");
    gboolean dir = bz_json_bool(options_json, "directory", FALSE);
    gboolean multi = bz_json_bool(options_json, "multiple", FALSE);

    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        title && *title ? title : (dir ? "Select Folder" : "Open File"),
        bz_dialog_parent(),
        dir ? GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER
            : GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Cancel", GTK_RESPONSE_CANCEL, "_Open", GTK_RESPONSE_ACCEPT, NULL);
    if (multi) gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dialog), TRUE);
    if (!dir) bz_dialog_add_filter(dialog, exts);
    bz_dialog_start_at(dialog, def_path, FALSE);

    char *out = NULL;
    if (bz_dialog_accepted(dialog)) {
        if (multi) {
            GSList *list = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(dialog));
            BezelBuf b = { NULL, 0, 0, 0 };
            bezel__buf_str(&b, "[");
            int idx = 0;
            for (GSList *it = list; it; it = it->next, idx++) {
                if (idx) bezel__buf_str(&b, ",");
                bezel__buf_json_str(&b, (const char *)it->data);
                g_free(it->data);
            }
            g_slist_free(list);
            bezel__buf_str(&b, "]");
            out = bezel__buf_take(&b);
        } else {
            char *name = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
            if (name) out = bezel__json_quote(name);
            g_free(name);
        }
    }
    gtk_widget_destroy(dialog);
    g_free(title);
    g_free(exts);
    g_free(def_path);
    return out;
}

static char *bz_dialog_save(const char *options_json)
{
    if (bezel__g.headless || !gtk_init_check(NULL, NULL)) return NULL;
    if (!bz_json_is_object(options_json)) return NULL;
    char *title = bz_json_str(options_json, "title");
    char *def_name = bz_json_str(options_json, "defaultName");
    char *def_path = bz_json_str(options_json, "defaultPath");

    GtkWidget *dialog = gtk_file_chooser_dialog_new(
        title && *title ? title : "Save File", bz_dialog_parent(),
        GTK_FILE_CHOOSER_ACTION_SAVE, "_Cancel", GTK_RESPONSE_CANCEL, "_Save",
        GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dialog),
                                                   TRUE);
    bz_dialog_start_at(dialog, def_path, TRUE);
    if (def_name && *def_name) {
        char *base = g_path_get_basename(def_name);
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), base);
        g_free(base);
    }
    char *raw = bz_run_chooser_single(dialog);
    char *out = raw ? bezel__json_quote(raw) : NULL;
    bezel_free(raw);
    g_free(title);
    g_free(def_name);
    g_free(def_path);
    return out;
}

/* ---- clipboard --------------------------------------------------------- */

static char *bz_clipboard_get(void)
{
    if (!gtk_init_check(NULL, NULL)) return NULL;
    char *text = gtk_clipboard_wait_for_text(
        gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
    char *copy = text ? bezel__strdup(text) : NULL;
    g_free(text);
    return copy;
}

static int bz_clipboard_set(const char *text)
{
    if (!text || !g_utf8_validate(text, -1, NULL)) return -1;
    if (!gtk_init_check(NULL, NULL)) return -1;
    GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    gtk_clipboard_set_text(cb, text, -1);
    gtk_clipboard_store(cb);
    return 0;
}

/* ---- the same from any thread ------------------------------------------ */

/* GTK and X11 belong to the main thread: a call from another one breaks the
 * connection to the display, and the app aborts some time later. */
typedef struct BzCall {
    enum { BZ_OPEN_FILE, BZ_SAVE_FILE, BZ_OPEN, BZ_SAVE, BZ_COPY, BZ_PASTE, BZ_LINK } what;
    const char *a, *b;
    char *text;
    int rc;
} BzCall;

static void bz_call_main(void *arg)
{
    BzCall *c = arg;
    switch (c->what) {
    case BZ_OPEN_FILE: c->text = bz_dialog_open_file(c->a, c->b); break;
    case BZ_SAVE_FILE: c->text = bz_dialog_save_file(c->a, c->b); break;
    case BZ_OPEN: c->text = bz_dialog_open(c->a); break;
    case BZ_SAVE: c->text = bz_dialog_save(c->a); break;
    case BZ_COPY: c->rc = bz_clipboard_set(c->a); break;
    case BZ_PASTE: c->text = bz_clipboard_get(); break;
    case BZ_LINK: c->rc = bz_open_external(c->a) ? 0 : -1; break;
    }
}

char *bezel_dialog_open_file(const char *title, const char *extensions_csv)
{
    BzCall c = { BZ_OPEN_FILE, title, extensions_csv, NULL, -1 };
    bz_on_main_sync(bz_call_main, &c);
    return c.text;
}

char *bezel_dialog_save_file(const char *title, const char *default_name)
{
    BzCall c = { BZ_SAVE_FILE, title, default_name, NULL, -1 };
    bz_on_main_sync(bz_call_main, &c);
    return c.text;
}

char *bezel_dialog_open(const char *options_json)
{
    BzCall c = { BZ_OPEN, options_json, NULL, NULL, -1 };
    bz_on_main_sync(bz_call_main, &c);
    return c.text;
}

char *bezel_dialog_save(const char *options_json)
{
    BzCall c = { BZ_SAVE, options_json, NULL, NULL, -1 };
    bz_on_main_sync(bz_call_main, &c);
    return c.text;
}

char *bezel_clipboard_get(void)
{
    BzCall c = { BZ_PASTE, NULL, NULL, NULL, -1 };
    bz_on_main_sync(bz_call_main, &c);
    return c.text;
}

int bezel_clipboard_set(const char *text)
{
    BzCall c = { BZ_COPY, text, NULL, NULL, -1 };
    bz_on_main_sync(bz_call_main, &c);
    return c.rc;
}

int bezel_open_url(const char *url)
{
    if (!bz_url_external_valid(url)) return -1;
    if (bezel__g.headless) return 0;
    BzCall c = { BZ_LINK, url, NULL, NULL, -1 };
    bz_on_main_sync(bz_call_main, &c);
    return c.rc;
}

/* ---- tray public API --------------------------------------------------- */

int bezel_tray_set(const char *title, const char *tooltip)
{
    if ((title && !g_utf8_validate(title, -1, NULL)) ||
        (tooltip && !g_utf8_validate(tooltip, -1, NULL)))
        return -1;
    if (!title && !tooltip) return bezel_tray_update(NULL);

    BezelBuf b = { NULL, 0, 0, 0 };
    bezel__buf_str(&b, "{");
    int first = 1;
    if (title) {
        bz_buf_kv_str(&b, "title", title, first);
        first = 0;
    }
    if (tooltip) bz_buf_kv_str(&b, "tooltip", tooltip, first);
    bezel__buf_str(&b, "}");
    char *json = bezel__buf_take(&b);
    if (!json) return -1;
    int rc = bezel_tray_update(json);
    free(json);
    return rc;
}

static gboolean bz_tray_opt_kv_cb(const char *k, const char *val,
                                  const char *val_end, void *ctx)
{
    (void)ctx;
    gboolean is_null = !strncmp(val, "null", 4) && val_end - val == 4;
    if (!strcmp(k, "icon")) {
        if (is_null) return TRUE;
        if (*val != '"') return FALSE;
        char *ic = bezel__json_decode_string(val);
        gboolean ok = ic && bz_tray_icon_resolvable(ic);
        free(ic);
        return ok;
    }
    if (!strcmp(k, "title") || !strcmp(k, "tooltip")) {
        return is_null || *val == '"';
    }
    if (!strcmp(k, "template") || !strcmp(k, "menuOnLeftClick")) {
        return is_null ||
               (!strncmp(val, "true", 4) && val_end - val == 4) ||
               (!strncmp(val, "false", 5) && val_end - val == 5);
    }
    if (!strcmp(k, "menu")) {
        if (is_null) return TRUE;
        if (*val != '[') return FALSE;
        char *arr = g_strndup(val, (gsize)(val_end - val));
        gboolean ok = bz_tray_items_valid(arr, 0);
        g_free(arr);
        return ok;
    }
    return FALSE;
}

int bezel_tray_update(const char *json)
{
    if (!json) {
        g_mutex_lock(&bz.tray_mu);
        bz.tray.active = FALSE;
        g_clear_pointer(&bz.tray.icon, g_free);
        g_clear_pointer(&bz.tray.title, g_free);
        g_clear_pointer(&bz.tray.tooltip, g_free);
        g_clear_pointer(&bz.tray.menu_json, g_free);
        bz.tray.has_menu_key = FALSE;
        bz.tray.template_icon = FALSE;
        bz.tray.menu_on_left = TRUE;
        g_mutex_unlock(&bz.tray_mu);
        if (bz.running) g_idle_add(bz_apply_tray_idle, NULL);
        return 0;
    }

    if (!bz_json_is_object(json)) return -1;
    if (!bz_json_obj_each(json, bz_tray_opt_kv_cb, NULL)) return -1;

    g_mutex_lock(&bz.tray_mu);
    if (!bz.tray.active) {
        bz.tray.active = TRUE;
        bz.tray.menu_on_left = TRUE;
    }
    if (bz_json_has(json, "icon")) {
        g_clear_pointer(&bz.tray.icon, g_free);
        if (!bz_json_is_null(json, "icon"))
            bz.tray.icon = bz_json_str(json, "icon");
    }
    if (bz_json_has(json, "title")) {
        g_clear_pointer(&bz.tray.title, g_free);
        if (!bz_json_is_null(json, "title"))
            bz.tray.title = bz_json_str(json, "title");
    }
    if (bz_json_has(json, "tooltip")) {
        g_clear_pointer(&bz.tray.tooltip, g_free);
        if (!bz_json_is_null(json, "tooltip"))
            bz.tray.tooltip = bz_json_str(json, "tooltip");
    }
    if (bz_json_has(json, "template")) {
        bz.tray.template_icon = bz_json_is_null(json, "template")
                                    ? FALSE
                                    : bz_json_bool(json, "template", FALSE);
    }
    if (bz_json_has(json, "menuOnLeftClick")) {
        bz.tray.menu_on_left = bz_json_is_null(json, "menuOnLeftClick")
                                   ? TRUE
                                   : bz_json_bool(json, "menuOnLeftClick", TRUE);
    }
    if (bz_json_has(json, "menu")) {
        bz.tray.has_menu_key = TRUE;
        g_clear_pointer(&bz.tray.menu_json, g_free);
        if (bz_json_is_null(json, "menu")) {
            bz.tray.menu_json = g_strdup("null");
        } else {
            bz.tray.menu_json = bz_json_raw(json, "menu");
        }
    }
    g_mutex_unlock(&bz.tray_mu);
    if (bz.running) g_idle_add(bz_apply_tray_idle, NULL);
    return 0;
}

/* ---- screenshot -------------------------------------------------------- */

int bezel_screenshot_png(const char *out_path)
{
    BzPane *main_pane = bz_find_pane_by_label("main");
    if (!out_path || !*out_path || !main_pane || !main_pane->view) return -1;
    BzShot *shot = bz_snapshot(main_pane->view, out_path, FALSE);
    gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
    while (shot->state == 0 && g_get_monotonic_time() < deadline)
        if (!g_main_context_iteration(NULL, FALSE)) g_usleep(1000);
    int state = shot->state;
    if (state == 0) {
        shot->abandoned = TRUE;
        return -1;
    }
    g_free(shot->path);
    g_free(shot);
    return state == 1 ? 0 : -1;
}
