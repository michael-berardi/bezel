/* SPDX-License-Identifier: Apache-2.0
 *
 * bezel_linux.c - Bezel platform layer for Linux (GTK 3 + WebKit2GTK).
 *
 * Build:  cc -O2 -Iplatform -c platform/linux/bezel_linux.c \
 *            $(pkg-config --cflags gtk+-3.0 webkit2gtk-4.1)
 * Link:   $(pkg-config --libs gtk+-3.0 webkit2gtk-4.1)
 *
 * Also builds against webkit2gtk-4.0. WebKitGTK 2.36 or later is needed for
 * response headers (the Content-Security-Policy) and 2.40 or later to block a
 * foreign main-frame load before it commits; older versions fall back to
 * rolling the navigation back at commit.
 *
 * Headless mode renders into a GtkOffscreenWindow. GTK still needs a display
 * connection, so run under X11, Wayland or `xvfb-run` on a server.
 *
 * Platform limits: `vibrancy` is ignored; `transparent` needs a compositor;
 * the tray uses GtkStatusIcon, which many modern desktops no longer show;
 * script messages carry no frame information in this WebKitGTK API, so the
 * trust check uses the main-frame URL (keep the default CSP, which blocks
 * foreign frames, unless you trust what you embed).
 *
 * Launch gap: the window waits for the page. Only macOS shows it sooner, in the
 * page's background colour (bezel__page_background). Not supported here: more
 * than one window, extra window options, window operations and events, menus,
 * file drops, single
 * instance, restart, media permissions, resource paths, folder or multiple
 * selection, a dialog's starting folder, a page origin other than bezel://app,
 * raw bytes, a tray menu or icon, activation and running without a Dock entry
 * (see docs/desktop.md).
 *
 * Mirror mode uses the headless path (ephemeral web context, offscreen
 * window) and the shared code in bezel_platform.h. Not yet run on Linux.
 */
#include <gtk/gtk.h>
#include <jsc/jsc.h>
#include <webkit2/webkit2.h>

#define BEZEL_PLATFORM_IMPLEMENTATION
#define BEZEL__SINGLE_WINDOW
#include "bezel_platform.h"

static struct {
    GtkWidget *window; /* GtkWindow, or GtkOffscreenWindow when headless */
    WebKitWebView *view;
    char *entry;
    char *eval_js;
    char *shot_path;
    int auto_exit_ms;
    guint deadline_id;
    gboolean running;
    gboolean has_tasks;     /* an eval and/or screenshot was requested */
    gboolean tasks_pending; /* ...and has not finished yet */
    gboolean loaded;        /* first main-frame load has settled */
    gboolean failed;
    gboolean stopping;
    gboolean quarantine; /* an untrusted page is committed; drop its IPC */
    int exit_code;
    GtkStatusIcon *tray;
    gboolean tray_pending;
    char *tray_title, *tray_tip;
} bz;

typedef struct BzShot {
    char *path;
    int state;          /* 0 pending, 1 written, -1 failed */
    gboolean task;      /* part of the startup tasks */
    gboolean abandoned; /* the waiter gave up; the callback frees */
} BzShot;

static void bz_run_screenshot(void);
static void bz_apply_tray(const char *title, const char *tip);

static void bz_stop(int code)
{
    if (!bz.running || bz.stopping) return;
    bz.stopping = TRUE;
    bz.exit_code = code;
    gtk_main_quit();
}

static void bz_eval(const char *js)
{
    if (!bz.view) return;
#if WEBKIT_CHECK_VERSION(2, 40, 0)
    webkit_web_view_evaluate_javascript(bz.view, js, -1, NULL, NULL, NULL,
                                        NULL, NULL);
#else
    webkit_web_view_run_javascript(bz.view, js, NULL, NULL, NULL);
#endif
}

static gboolean bz_uri_allowed(const char *uri)
{
    return uri && (bezel__origin_trusted(uri) || !strcmp(uri, "about:blank"));
}

static void bz_open_external(const char *uri)
{
    if (bezel__g.headless || !uri) return;
    if (g_str_has_prefix(uri, "https://") || g_str_has_prefix(uri, "http://") ||
        g_str_has_prefix(uri, "mailto:") || g_str_has_prefix(uri, "tel:"))
        gtk_show_uri_on_window(GTK_WINDOW(bz.window), uri, GDK_CURRENT_TIME,
                               NULL);
}

int bezel_open_url(const char *url)
{
    if (!url || (!g_str_has_prefix(url, "https://") &&
                 !g_str_has_prefix(url, "http://") &&
                 !g_str_has_prefix(url, "mailto:") &&
                 !g_str_has_prefix(url, "tel:")))
        return -1;
    bz_open_external(url);
    return 0;
}

/* ---- bezel://app assets ------------------------------------------------ */

static void bz_on_scheme(WebKitURISchemeRequest *request, gpointer data)
{
    const char *uri = webkit_uri_scheme_request_get_uri(request);
    const char *method = "GET";
    const BezelAsset *asset = NULL;
    GInputStream *stream;
    int status = 405;

#if WEBKIT_CHECK_VERSION(2, 36, 0)
    method = webkit_uri_scheme_request_get_http_method(request);
#endif
    if (!g_strcmp0(method, "GET") || !g_strcmp0(method, "HEAD"))
        status = bezel__resolve_url(uri, &asset);
    if (status != 200) {
        GError *error = g_error_new(
            G_IO_ERROR,
            status == 404 ? G_IO_ERROR_NOT_FOUND : G_IO_ERROR_INVALID_ARGUMENT,
            "%d %s", status, uri ? uri : "");
        if (bezel__g.diag || !g_strcmp0(uri, bz.entry))
            g_printerr("[bezel:asset] %d %s\n", status, uri ? uri : "");
        webkit_uri_scheme_request_finish_error(request, error);
        g_error_free(error);
        return;
    }
    /* Zero-copy: the asset bytes live for the whole process. */
    stream = g_memory_input_stream_new_from_data(asset->bytes,
                                                 (gssize)asset->len, NULL);
#if WEBKIT_CHECK_VERSION(2, 36, 0)
    {
        WebKitURISchemeResponse *response =
            webkit_uri_scheme_response_new(stream, (gint64)asset->len);
        SoupMessageHeaders *headers =
            soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
        soup_message_headers_append(headers, "Cache-Control", "no-store");
        soup_message_headers_append(headers, "X-Content-Type-Options",
                                    "nosniff");
        if (*bezel__csp())
            soup_message_headers_append(headers, "Content-Security-Policy",
                                        bezel__csp());
        webkit_uri_scheme_response_set_status(response, 200, NULL);
        webkit_uri_scheme_response_set_content_type(response, asset->mime);
        webkit_uri_scheme_response_set_http_headers(response, headers);
        webkit_uri_scheme_request_finish_with_response(request, response);
        g_object_unref(response);
    }
#else
    webkit_uri_scheme_request_finish(request, stream, (gint64)asset->len,
                                     asset->mime);
#endif
    g_object_unref(stream);
}

/* ---- IPC --------------------------------------------------------------- */

static void bz_on_message(WebKitUserContentManager *manager,
                          WebKitJavascriptResult *result, gpointer data)
{
    JSCValue *value = webkit_javascript_result_get_js_value(result);
    const char *page = bz.view ? webkit_web_view_get_uri(bz.view) : NULL;
    char *text, *reply;

    if (bz.quarantine || !page || !bezel__origin_trusted(page)) {
        g_printerr("bezel: dropped IPC message from untrusted page %s\n",
                   page ? page : "");
        return;
    }
    if (!jsc_value_is_string(value)) return;
    text = jsc_value_to_string(value);
    reply = bezel__dispatch(text);
    g_free(text);
    if (reply) {
        bz_eval(reply);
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

static BzShot *bz_snapshot(const char *path, gboolean task)
{
    BzShot *shot = g_new0(BzShot, 1);
    shot->path = g_strdup(path);
    shot->task = task;
    webkit_web_view_get_snapshot(bz.view, WEBKIT_SNAPSHOT_REGION_VISIBLE,
                                 WEBKIT_SNAPSHOT_OPTIONS_NONE, NULL,
                                 bz_snapshot_done, shot);
    return shot;
}

static void bz_run_screenshot(void)
{
    if (bz.shot_path && bz.view) bz_snapshot(bz.shot_path, TRUE);
    else bz_tasks_finished();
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

/* Returns NULL when `source` parses, else a g_malloc'd message. The check
 * runs in a throwaway JavaScriptCore context, never in the page. */
static char *bz_syntax_error(char *source)
{
    JSCContext *context = jsc_context_new();
    JSCException *exception = NULL;
    char *message = NULL;
    JSCCheckSyntaxResult result = jsc_context_check_syntax(
        context, source, -1, JSC_CHECK_SYNTAX_MODE_SCRIPT, "bezel:eval", 0,
        &exception);
    if (result != JSC_CHECK_SYNTAX_RESULT_SUCCESS)
        message = g_strdup(exception ? jsc_exception_get_message(exception)
                                     : "SyntaxError");
    g_clear_object(&exception);
    g_object_unref(context);
    free(source);
    return message;
}

/* The source runs as the body of an async function. When it parses as one
 * expression its value is the result; otherwise it is a statement list and
 * must use `return`. */
static void bz_run_eval(void)
{
    char token[40], *js, *error;
    int expr = 1;

    error = bz_syntax_error(bezel__eval_probe_js(bz.eval_js, 1));
    if (error) {
        g_free(error);
        expr = 0;
        error = bz_syntax_error(bezel__eval_probe_js(bz.eval_js, 0));
        if (error) {
            bz_eval_result(0, error);
            g_free(error);
            return;
        }
    }
    g_snprintf(token, sizeof token, "%08x%08x%08x%08x", g_random_int(),
               g_random_int(), g_random_int(), g_random_int());
    js = bezel__eval_run_js(bz.eval_js, expr, token);
    if (!js) {
        bz_eval_result(0, "out of memory");
        return;
    }
    bezel__g.eval_sink = bz_eval_result;
    bz_eval(js);
    free(js);
}

static void bz_first_load_settled(gboolean failed)
{
    if (bz.loaded) return;
    bz.loaded = TRUE;
    if (failed) bz.failed = TRUE;
    if (!bz.has_tasks) return;
    if (bz.failed) bz_tasks_finished(); /* nothing useful to run or capture */
    else if (bz.eval_js) bz_run_eval();
    else bz_run_screenshot();
}

static gboolean bz_on_deadline(gpointer data)
{
    bz.deadline_id = 0;
    if (bz.tasks_pending)
        g_printerr("bezel: auto-exit after %d ms with the eval or screenshot "
                   "still pending\n", bz.auto_exit_ms);
    bz_stop(bz.tasks_pending ? BEZEL_EXIT_TIMEOUT
            : bz.failed ? BEZEL_EXIT_FAILED : BEZEL_EXIT_OK);
    return G_SOURCE_REMOVE;
}

/* ---- navigation -------------------------------------------------------- */

/* The main frame only ever shows trusted origins, so the bridge is never
 * exposed to remote content. Links the user clicks to anywhere else open in
 * the default browser. */
static gboolean bz_on_decide_policy(WebKitWebView *view,
                                    WebKitPolicyDecision *decision,
                                    WebKitPolicyDecisionType type,
                                    gpointer data)
{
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
        webkit_policy_decision_ignore(decision); /* single window */
        if (trusted) webkit_web_view_load_uri(view, uri);
        else if (clicked) bz_open_external(uri);
        return TRUE;
    }
    if (!trusted && clicked) {
        webkit_policy_decision_ignore(decision);
        bz_open_external(uri);
        return TRUE;
    }
    return FALSE;
}

static void bz_on_load_changed(WebKitWebView *view, WebKitLoadEvent event,
                               gpointer data)
{
    const char *uri = webkit_web_view_get_uri(view);

    if (event == WEBKIT_LOAD_COMMITTED) {
        /* Last line of defence for WebKitGTK < 2.40 and script-driven
         * navigations: never leave a foreign page in the main frame. */
        if (!bz_uri_allowed(uri)) {
            g_printerr("bezel: blocked navigation to %s\n", uri ? uri : "");
            bz.quarantine = TRUE;
            webkit_web_view_stop_loading(view);
            webkit_web_view_load_uri(view, bz.entry);
        } else {
            bz.quarantine = FALSE;
        }
    } else if (event == WEBKIT_LOAD_FINISHED && !bz.quarantine) {
        bz_first_load_settled(FALSE);
    }
}

static gboolean bz_on_load_failed(WebKitWebView *view, WebKitLoadEvent event,
                                  char *failing_uri, GError *error,
                                  gpointer data)
{
    if (g_error_matches(error, WEBKIT_NETWORK_ERROR,
                        WEBKIT_NETWORK_ERROR_CANCELLED) ||
        g_error_matches(error, WEBKIT_POLICY_ERROR,
            WEBKIT_POLICY_ERROR_FRAME_LOAD_INTERRUPTED_BY_POLICY_CHANGE))
        return FALSE; /* our own policy cancelling a navigation */
    g_printerr("bezel: page load failed: %s (%s)\n", error->message,
               failing_uri ? failing_uri : "");
    bz_first_load_settled(TRUE);
    return FALSE;
}

static void bz_on_web_process_terminated(WebKitWebView *view,
                                         WebKitWebProcessTerminationReason why,
                                         gpointer data)
{
    g_printerr("bezel: the web content process exited unexpectedly\n");
    if (bezel__g.headless || bz.tasks_pending) {
        bz.failed = TRUE;
        bz_stop(BEZEL_EXIT_FAILED);
    } else {
        webkit_web_view_reload(view);
    }
}

/* alert/confirm/prompt must never block an agent. */
static gboolean bz_on_script_dialog(WebKitWebView *view,
                                    WebKitScriptDialog *dialog, gpointer data)
{
    if (!bezel__g.headless) return FALSE; /* default GTK dialog */
    g_printerr("[bezel:js:dialog] %s\n",
               webkit_script_dialog_get_message(dialog));
    return TRUE;
}

static gboolean bz_on_key(GtkWidget *widget, GdkEventKey *event, gpointer data)
{
    guint mods = event->state & gtk_accelerator_get_default_mod_mask();
    if (mods == GDK_CONTROL_MASK &&
        (event->keyval == GDK_KEY_q || event->keyval == GDK_KEY_w)) {
        gtk_window_close(GTK_WINDOW(widget));
        return TRUE;
    }
    return FALSE; /* copy/cut/paste/select-all/undo are handled by WebKit */
}

static void bz_on_destroy(GtkWidget *widget, gpointer data)
{
    bz.window = NULL;
    bz.view = NULL;
    bz_stop(BEZEL_EXIT_OK);
}

/* ---- window ------------------------------------------------------------ */

static void bz_build(const BezelWindowConfig *cfg)
{
    int width = cfg->width > 0 ? cfg->width : 1024;
    int height = cfg->height > 0 ? cfg->height : 720;
    WebKitWebContext *context = cfg->headless
        ? webkit_web_context_new_ephemeral() /* leaves nothing on disk */
        : webkit_web_context_new();
    WebKitSecurityManager *security =
        webkit_web_context_get_security_manager(context);
    WebKitUserContentManager *content = webkit_user_content_manager_new();
    WebKitUserScript *script;
    WebKitSettings *settings;

    webkit_web_context_register_uri_scheme(context, "bezel", bz_on_scheme,
                                           NULL, NULL);
    webkit_security_manager_register_uri_scheme_as_secure(security, "bezel");
    webkit_security_manager_register_uri_scheme_as_cors_enabled(security,
                                                                "bezel");

    script = webkit_user_script_new(bezel__runtime_js,
                                    WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
                                    WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
                                    NULL, NULL);
    webkit_user_content_manager_add_script(content, script);
    webkit_user_script_unref(script);
    if (bezel__g.diag) {
        script = webkit_user_script_new(
            bezel__diag_js, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
            WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, NULL, NULL);
        webkit_user_content_manager_add_script(content, script);
        webkit_user_script_unref(script);
    }
    g_signal_connect(content, "script-message-received::bezel",
                     G_CALLBACK(bz_on_message), NULL);
    webkit_user_content_manager_register_script_message_handler(content,
                                                                "bezel");

    bz.view = WEBKIT_WEB_VIEW(g_object_new(WEBKIT_TYPE_WEB_VIEW,
                                           "web-context", context,
                                           "user-content-manager", content,
                                           NULL));
    g_object_unref(context);
    g_object_unref(content);

    settings = webkit_web_view_get_settings(bz.view);
    webkit_settings_set_enable_developer_extras(settings, cfg->devtools != 0);
    webkit_settings_set_javascript_can_access_clipboard(settings, FALSE);
    webkit_settings_set_javascript_can_open_windows_automatically(settings,
                                                                  FALSE);

    g_signal_connect(bz.view, "decide-policy",
                     G_CALLBACK(bz_on_decide_policy), NULL);
    g_signal_connect(bz.view, "load-changed", G_CALLBACK(bz_on_load_changed),
                     NULL);
    g_signal_connect(bz.view, "load-failed", G_CALLBACK(bz_on_load_failed),
                     NULL);
    g_signal_connect(bz.view, "web-process-terminated",
                     G_CALLBACK(bz_on_web_process_terminated), NULL);
    g_signal_connect(bz.view, "script-dialog",
                     G_CALLBACK(bz_on_script_dialog), NULL);

    if (cfg->headless) {
        bz.window = gtk_offscreen_window_new();
        gtk_widget_set_size_request(GTK_WIDGET(bz.view), width, height);
    } else {
        GtkWindow *window;
        bz.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        window = GTK_WINDOW(bz.window);
        gtk_window_set_title(window, cfg->title && *cfg->title
                                         ? cfg->title : g_get_prgname());
        gtk_window_set_default_size(window, width, height);
        gtk_window_set_position(window, GTK_WIN_POS_CENTER);
        gtk_window_set_decorated(window, !cfg->frameless);
        gtk_window_set_resizable(window, cfg->resizable != 0);
        if (!cfg->resizable) /* fixed windows take the size of their child */
            gtk_widget_set_size_request(GTK_WIDGET(bz.view), width, height);
        if (cfg->resizable && (cfg->min_w > 0 || cfg->min_h > 0)) {
            GdkGeometry hints;
            memset(&hints, 0, sizeof hints);
            hints.min_width = cfg->min_w > 0 ? cfg->min_w : 1;
            hints.min_height = cfg->min_h > 0 ? cfg->min_h : 1;
            gtk_window_set_geometry_hints(window, NULL, &hints,
                                          GDK_HINT_MIN_SIZE);
        }
        g_signal_connect(bz.window, "key-press-event", G_CALLBACK(bz_on_key),
                         NULL);
    }
    if (cfg->transparent) {
        GdkScreen *screen = gtk_widget_get_screen(bz.window);
        GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
        GdkRGBA clear = { 0, 0, 0, 0 };
        if (visual && (cfg->headless || gdk_screen_is_composited(screen))) {
            gtk_widget_set_visual(bz.window, visual);
            gtk_widget_set_app_paintable(bz.window, TRUE);
            webkit_web_view_set_background_color(bz.view, &clear);
        }
    }
    g_signal_connect(bz.window, "destroy", G_CALLBACK(bz_on_destroy), NULL);
    gtk_container_add(GTK_CONTAINER(bz.window), GTK_WIDGET(bz.view));
}

/* ---- C API ------------------------------------------------------------- */

int bezel_run(const BezelWindowConfig *cfg, const char *entry_url,
              const char *startup_eval_js, const char *screenshot_path,
              int auto_exit_ms)
{
    BezelWindowConfig defaults = BEZEL_WINDOW_CONFIG_DEFAULT;
    int code;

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

    bezel__g.headless = cfg->headless != 0;
    bezel__g.diag = cfg->headless || cfg->devtools;
    bezel__g.eval_window = bezel__eval_window;
    bezel__g.eval_sink = NULL;
    bezel__g.eval_token[0] = 0;
    code = bezel__start_app();
    if (code) return code;
    bz.entry = g_strdup(bezel__set_entry(entry_url));
    bz.eval_js = startup_eval_js && *startup_eval_js
        ? g_strdup(startup_eval_js) : NULL;
    bz.shot_path = screenshot_path && *screenshot_path
        ? g_strdup(screenshot_path) : NULL;
    bz.auto_exit_ms = auto_exit_ms;
    bz.has_tasks = bz.eval_js || bz.shot_path;
    bz.tasks_pending = bz.has_tasks;
    bz.loaded = bz.failed = bz.stopping = bz.quarantine = FALSE;
    bz.exit_code = BEZEL_EXIT_OK;
    bz.running = TRUE;

    bz_build(cfg);
    if (bz.tray_pending) bz_apply_tray(bz.tray_title, bz.tray_tip);
    if (auto_exit_ms > 0)
        bz.deadline_id = g_timeout_add((guint)auto_exit_ms, bz_on_deadline,
                                       NULL);
    gtk_widget_show_all(bz.window);
    webkit_web_view_load_uri(bz.view, bz.entry);
    gtk_main();

    code = bz.exit_code;
    bz.running = FALSE;
    bezel__g.eval_sink = NULL;
    if (bz.deadline_id) g_source_remove(bz.deadline_id);
    bz.deadline_id = 0;
    if (bz.window) {
        g_signal_handlers_disconnect_by_func(bz.window, bz_on_destroy, NULL);
        gtk_widget_destroy(bz.window);
    }
    bz.window = NULL;
    bz.view = NULL;
    g_clear_object(&bz.tray);
    g_clear_pointer(&bz.entry, g_free);
    g_clear_pointer(&bz.eval_js, g_free);
    g_clear_pointer(&bz.shot_path, g_free);
    fflush(stdout);
    return code;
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

static gboolean bz_idle_eval(gpointer data)
{
    bz_eval(data);
    g_free(data);
    return G_SOURCE_REMOVE;
}

int bezel_eval_js(const char *js)
{
    if (!js || !g_utf8_validate(js, -1, NULL)) return -1;
    g_idle_add(bz_idle_eval, g_strdup(js)); /* safe from any thread */
    return 0;
}

int bezel_emit_event(const char *name, const char *json)
{
    char *js = bezel__event_js(name, json);
    int rc = js ? bezel_eval_js(js) : -1;
    bezel_free(js);
    return rc;
}

int bezel_window_set_title(const char *title)
{
    if (!title || !bz.window || bezel__g.headless) return -1;
    gtk_window_set_title(GTK_WINDOW(bz.window), title);
    return 0;
}

static char *bz_run_chooser(GtkWidget *dialog)
{
    char *path = NULL;
    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        char *name = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog));
        if (name) path = bezel__strdup(name);
        g_free(name);
    }
    gtk_widget_destroy(dialog);
    return path;
}

static GtkWindow *bz_dialog_parent(void)
{
    return bz.window ? GTK_WINDOW(bz.window) : NULL;
}

char *bezel_dialog_open_file(const char *title, const char *extensions_csv)
{
    GtkWidget *dialog;
    if (bezel__g.headless || !gtk_init_check(NULL, NULL)) return NULL;
    dialog = gtk_file_chooser_dialog_new(
        title && *title ? title : "Open File", bz_dialog_parent(),
        GTK_FILE_CHOOSER_ACTION_OPEN, "_Cancel", GTK_RESPONSE_CANCEL, "_Open",
        GTK_RESPONSE_ACCEPT, NULL);
    if (extensions_csv && *extensions_csv) {
        GtkFileFilter *filter = gtk_file_filter_new();
        char **parts = g_strsplit(extensions_csv, ",", -1);
        int i, added = 0;
        for (i = 0; parts[i]; i++) {
            const char *ext = g_strstrip(parts[i]);
            char *pattern;
            while (*ext == '.' || *ext == '*') ext++;
            if (!*ext) continue;
            pattern = g_strconcat("*.", ext, NULL);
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
    return bz_run_chooser(dialog);
}

char *bezel_dialog_save_file(const char *title, const char *default_name)
{
    GtkWidget *dialog;
    if (bezel__g.headless || !gtk_init_check(NULL, NULL)) return NULL;
    dialog = gtk_file_chooser_dialog_new(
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
    return bz_run_chooser(dialog);
}

char *bezel_clipboard_get(void)
{
    char *text, *copy;
    if (!gtk_init_check(NULL, NULL)) return NULL;
    text = gtk_clipboard_wait_for_text(
        gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
    copy = text ? bezel__strdup(text) : NULL;
    g_free(text);
    return copy;
}

int bezel_clipboard_set(const char *text)
{
    GtkClipboard *clipboard;
    if (!text || !g_utf8_validate(text, -1, NULL)) return -1;
    if (!gtk_init_check(NULL, NULL)) return -1;
    clipboard = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    gtk_clipboard_set_text(clipboard, text, -1);
    gtk_clipboard_store(clipboard); /* survive the app exiting */
    return 0;
}

static void bz_on_tray_activate(GtkStatusIcon *icon, gpointer data)
{
    if (bz.window && !bezel__g.headless) gtk_window_present(GTK_WINDOW(bz.window));
}

static void bz_apply_tray(const char *title, const char *tip)
{
    bz.tray_pending = FALSE;
    if (bezel__g.headless) return;
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    if (!title && !tip) {
        g_clear_object(&bz.tray);
        return;
    }
    if (!bz.tray) {
        bz.tray = gtk_status_icon_new_from_icon_name("application-x-executable");
        g_signal_connect(bz.tray, "activate", G_CALLBACK(bz_on_tray_activate),
                         NULL);
    }
    gtk_status_icon_set_title(bz.tray, title ? title : "");
    gtk_status_icon_set_tooltip_text(bz.tray, tip ? tip : title);
    gtk_status_icon_set_visible(bz.tray, TRUE);
    G_GNUC_END_IGNORE_DEPRECATIONS
}

int bezel_tray_set(const char *title, const char *tooltip)
{
    if ((title && !g_utf8_validate(title, -1, NULL)) ||
        (tooltip && !g_utf8_validate(tooltip, -1, NULL)))
        return -1;
    if (!bz.running) { /* remember it until the app is up */
        g_free(bz.tray_title);
        g_free(bz.tray_tip);
        bz.tray_title = g_strdup(title);
        bz.tray_tip = g_strdup(tooltip);
        bz.tray_pending = TRUE;
        return 0;
    }
    bz_apply_tray(title, tooltip);
    return 0;
}

int bezel_screenshot_png(const char *out_path)
{
    BzShot *shot;
    gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
    int state;

    if (!out_path || !*out_path || !bz.view) return -1;
    shot = bz_snapshot(out_path, FALSE);
    /* The snapshot completes on this thread, so keep its loop turning. */
    while (shot->state == 0 && g_get_monotonic_time() < deadline)
        if (!g_main_context_iteration(NULL, FALSE)) g_usleep(1000);
    state = shot->state;
    if (state == 0) {
        shot->abandoned = TRUE; /* the callback frees it */
        return -1;
    }
    g_free(shot->path);
    g_free(shot);
    return state == 1 ? 0 : -1;
}
