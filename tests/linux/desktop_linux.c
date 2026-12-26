/* SPDX-License-Identifier: Apache-2.0
 * Comprehensive Linux desktop test suite (headless + windowed under Xvfb).
 * Includes platform/linux/bezel_linux.c directly so tests can inspect
 * internal state (blobs, tray menu, drops, menus) just like tests/desktop_macos.m.
 */
#include "linux/bezel_linux.c"

#include <assert.h>
#include <pthread.h>
#include <sys/wait.h>

static GPtrArray *g_seen;
static GMutex g_seen_mu;
static gboolean g_refuse_stubborn = TRUE;
static gboolean g_seen_closed = FALSE;
static int g_closed_count = 0;

static void record_seen(const char *label, const char *event, const char *json)
{
    g_mutex_lock(&g_seen_mu);
    if (!g_seen) g_seen = g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(g_seen, g_strdup_printf("%s:%s:%s", label, event, json));
    g_mutex_unlock(&g_seen_mu);
}

static int on_window_event(const char *label, const char *event,
                           const char *json, void *ctx)
{
    (void)ctx;
    record_seen(label, event, json);
    if (!strcmp(event, "close-requested") && !strcmp(label, "stubborn") &&
        g_refuse_stubborn)
        return 1;
    if (!strcmp(event, "closed")) {
        g_seen_closed = TRUE;
        g_closed_count++;
    }
    return 0;
}

typedef struct LaterJob {
    uint64_t ticket;
    int ms;
    int ok;
    int is_json_err;
    char *text;
} LaterJob;

static void *later_thread(void *arg)
{
    LaterJob *j = arg;
    usleep((useconds_t)j->ms * 1000u);
    if (j->ok) bezel_ipc_resolve(j->ticket, j->text);
    else if (j->is_json_err) bezel_ipc_reject_json(j->ticket, j->text);
    else bezel_ipc_reject(j->ticket, j->text);
    g_free(j->text);
    g_free(j);
    return NULL;
}

typedef struct BytesJob {
    uint64_t ticket;
    size_t n;
} BytesJob;

static void *bytes_thread(void *arg)
{
    BytesJob *j = arg;
    uint8_t *buf = j->n ? g_malloc(j->n) : NULL;
    for (size_t i = 0; i < j->n; i++) buf[i] = (uint8_t)(i & 255);
    bezel_ipc_resolve_bytes(j->ticket, buf, j->n);
    g_free(buf);
    g_free(j);
    return NULL;
}

/* The display breaks when a thread uses it beside the main one. */
static void *clipboard_thread(void *arg)
{
    LaterJob *j = arg;
    int good = 0;
    for (int i = 0; i < 300; i++) {
        char want[32];
        snprintf(want, sizeof want, "from a thread %d", i);
        int rc = bezel_clipboard_set(want);
        char *got = bezel_clipboard_get();
        good += !rc && got && !strcmp(got, want);
        bezel_free(got);
    }
    char *none = bezel_dialog_open("{}"); /* headless: NULL */
    char out[32];
    snprintf(out, sizeof out, "%d", none ? -1 : good);
    bezel_free(none);
    bezel_ipc_resolve(j->ticket, out);
    g_free(j);
    return NULL;
}

static char *make_big_json(size_t target, size_t *out_count)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    static const char item[] =
        "{\"text\":\"\\\"quoted\\\" caf\\u00e9 \\u2014 line\\n\"}";
    size_t count = 0;
    bezel__buf_str(&b, "[");
    while (b.n < target || count < 2) {
        if (count) bezel__buf_str(&b, ",");
        bezel__buf_str(&b, item);
        count++;
    }
    bezel__buf_str(&b, "]");
    if (out_count) *out_count = count;
    return bezel__buf_take(&b);
}

typedef struct TrayThreadArg {
    int idx;
} TrayThreadArg;

static void *tray_spam_thread(void *arg)
{
    TrayThreadArg *a = arg;
    for (int i = 0; i < 15; i++) {
        char buf[128];
        snprintf(buf, sizeof buf,
                 "{\"title\":\"T%d-%d\",\"menu\":[{\"id\":\"x\",\"title\":\"X%d\"}]}",
                 a->idx, i, i);
        bezel_tray_update(buf);
    }
    return NULL;
}

static void on_eval_in_done(GObject *src, GAsyncResult *res, gpointer data)
{
    uint64_t *tp = data;
    uint64_t ticket = *tp;
    g_free(tp);
    GError *err = NULL;
    JSCValue *val = webkit_web_view_call_async_javascript_function_finish(
        WEBKIT_WEB_VIEW(src), res, &err);
    if (err) {
        bezel_ipc_reject(ticket, err->message ? err->message : "evalIn failed");
        g_clear_error(&err);
        g_clear_object(&val);
        return;
    }
    char *json = (val && !jsc_value_is_undefined(val))
                     ? jsc_value_to_json(val, 0)
                     : NULL;
    bezel_ipc_resolve(ticket, json ? json : "null");
    g_free(json);
    g_clear_object(&val);
}

static int g_frame_calls = 0;

static char *test_ipc(const char *cmd, const char *payload, void *ctx)
{
    (void)ctx;
    if (!strcmp(cmd, "fromFrame")) {
        g_frame_calls++;
        return NULL;
    }
    if (!strcmp(cmd, "frameCalls")) {
        char n[16];
        snprintf(n, sizeof n, "%d", g_frame_calls);
        return bezel__strdup(n);
    }
    if (!strcmp(cmd, "who"))
        return bezel__json_quote(bezel_ipc_window());

    if (!strcmp(cmd, "later")) {
        LaterJob *j = g_new0(LaterJob, 1);
        double ms = 10;
        bz_json_num(payload, "ms", &ms);
        j->ticket = bezel_ipc_defer();
        j->ms = (int)ms;
        j->ok = bz_json_bool(payload, "ok", TRUE);
        j->is_json_err = bz_json_bool(payload, "jsonErr", FALSE);
        if (j->ok) {
            char *v = bz_json_raw(payload, "value");
            j->text = v ? v : g_strdup("null");
        } else {
            char *t = bz_json_str(payload, "text");
            j->text = t ? t : g_strdup("err");
        }
        pthread_t th;
        pthread_create(&th, NULL, later_thread, j);
        pthread_detach(th);
        return NULL;
    }

    if (!strcmp(cmd, "fail")) {
        if (bz_json_bool(payload, "later", FALSE)) {
            LaterJob *j = g_new0(LaterJob, 1);
            j->ticket = bezel_ipc_defer();
            j->ms = 10;
            j->ok = 0;
            j->is_json_err = 1;
            j->text = g_strdup("{\"code\":\"late\",\"n\":[1]}");
            pthread_t th;
            pthread_create(&th, NULL, later_thread, j);
            pthread_detach(th);
            return NULL;
        }
        char *raw = bz_json_str(payload, "json");
        char *res = bezel_ipc_error_json(raw);
        g_free(raw);
        return res;
    }

    if (!strcmp(cmd, "big")) {
        double dn = 1000;
        bz_json_num(payload, "n", &dn);
        size_t n = (size_t)dn;
        gboolean later = bz_json_bool(payload, "later", FALSE);
        char *json = make_big_json(n, NULL);
        if (later) {
            LaterJob *j = g_new0(LaterJob, 1);
            j->ticket = bezel_ipc_defer();
            j->ms = 5;
            j->ok = 1;
            j->text = g_strdup(json);
            free(json);
            pthread_t th;
            pthread_create(&th, NULL, later_thread, j);
            pthread_detach(th);
            return NULL;
        }
        return json;
    }

    if (!strcmp(cmd, "expect")) {
        double dn = 1000;
        bz_json_num(payload, "n", &dn);
        size_t count = 0;
        char *json = make_big_json((size_t)dn, &count);
        free(json);
        char *out = bezel_alloc(32);
        snprintf(out, 32, "%zu", count);
        return out;
    }

    if (!strcmp(cmd, "bytes")) {
        double dn = 0;
        bz_json_num(payload, "n", &dn);
        size_t n = (size_t)dn;
        gboolean threaded = bz_json_bool(payload, "thread", FALSE);
        uint64_t ticket = bezel_ipc_defer();
        if (threaded) {
            BytesJob *j = g_new0(BytesJob, 1);
            j->ticket = ticket;
            j->n = n;
            pthread_t th;
            pthread_create(&th, NULL, bytes_thread, j);
            pthread_detach(th);
        } else {
            uint8_t *buf = n ? g_malloc(n) : NULL;
            for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)(i & 255);
            bezel_ipc_resolve_bytes(ticket, buf, n);
            g_free(buf);
        }
        return NULL;
    }

    if (!strcmp(cmd, "waiting")) {
        guint n = bz.blobs ? g_hash_table_size(bz.blobs) : 0;
        char *out = bezel_alloc(32);
        snprintf(out, 32, "%u", n);
        return out;
    }

    if (!strcmp(cmd, "blobFor")) {
        BzPane *main_p = bz_find_pane_by_label("main");
        BzBlob *b = g_new0(BzBlob, 1);
        b->serial = main_p->serial;
        b->data = (uint8_t *)g_strdup("7");
        b->len = 1;
        b->bytes = 0;
        if (!bz.blobs)
            bz.blobs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                             bz_blob_free);
        g_hash_table_insert(bz.blobs, g_strdup("t"), b);
        return bezel__strdup("0");
    }

    if (!strcmp(cmd, "burst")) {
        char *to = bz_json_str(payload, "to");
        const uint8_t raw[5] = { 1, 2, 3, 4, 5 };
        char *big = make_big_json(70000, NULL);
        if (to) {
            bezel_emit_event_to(to, "seq", "1");
            bezel_emit_bytes(to, "seq", raw, sizeof raw);
            bezel_emit_event_to(to, "seq", big);
            bezel_emit_event_to(to, "seq", "4");
        } else {
            bezel_emit_event("seq", "1");
            bezel_emit_bytes(NULL, "seq", raw, sizeof raw);
            bezel_emit_event("seq", big);
            bezel_emit_event("seq", "4");
        }
        free(big);
        g_free(to);
        return bezel__strdup("0");
    }

    if (!strcmp(cmd, "emit")) {
        char *to = bz_json_str(payload, "to");
        int rc = to ? bezel_emit_event_to(to, "hello", "7")
                    : bezel_emit_event("hello", "8");
        g_free(to);
        char *out = bezel_alloc(16);
        snprintf(out, 16, "%d", rc);
        return out;
    }

    if (!strcmp(cmd, "seen")) {
        BezelBuf b = { NULL, 0, 0, 0 };
        bezel__buf_str(&b, "[");
        g_mutex_lock(&g_seen_mu);
        if (g_seen) {
            for (guint i = 0; i < g_seen->len; i++) {
                if (i) bezel__buf_str(&b, ",");
                bezel__buf_json_str(&b, g_ptr_array_index(g_seen, i));
            }
        }
        g_mutex_unlock(&g_seen_mu);
        bezel__buf_str(&b, "]");
        return bezel__buf_take(&b);
    }

    if (!strcmp(cmd, "evalIn")) {
        char *label = bz_json_str(payload, "label");
        char *js = bz_json_str(payload, "js");
        BzPane *p = bz_find_pane_by_label(label);
        g_free(label);
        if (!p || !p->view) {
            g_free(js);
            return bezel_ipc_error("no such window");
        }
        uint64_t *tp = g_new(uint64_t, 1);
        *tp = bezel_ipc_defer();
        webkit_web_view_call_async_javascript_function(
            p->view, js, -1, NULL, NULL, NULL, NULL, on_eval_in_done, tp);
        g_free(js);
        return NULL;
    }

    if (!strcmp(cmd, "drop")) {
        char *label = bz_json_str(payload, "label");
        BzPane *p = bz_find_pane_by_label(label);
        g_free(label);
        if (!p) return bezel_ipc_error("no window");
        if (!p->file_drops) return bezel__strdup("{\"accepted\":false}");
        const char *paths[] = { "/tmp/a b.txt", "/tmp/c.png", NULL };
        bz_emit_drop_event(p, "drag-enter", 10, 20, (char *const *)paths);
        bz_emit_drop_event(p, "drag-over", 45, 55, NULL);
        bz_emit_drop_event(p, "drag-leave", 45, 55, NULL);
        bz_emit_drop_event(p, "drop", 30, 40, (char *const *)paths);
        return bezel__strdup("{\"accepted\":true}");
    }

    if (!strcmp(cmd, "menuTrigger")) {
        char *id = bz_json_str(payload, "id");
        bz_menu_item_activate(NULL, id);
        g_free(id);
        return bezel__strdup("0");
    }

    if (!strcmp(cmd, "menuChecks")) {
        int rc1 = bezel_menu_add("Tools", "late", "Added Late", "CmdOrCtrl+L");
        int rc2 = bezel_menu_add("Tools", "bad", "Bad", "Hyper+Z");
        int rc3 = bezel_set_menu_options("{\"windowClose\":false,\"order\":[\"Edit\",\"File\"]}");
        int rc4 = bezel_set_menu_options("{\"windowClose\":1}");
        int rc5 = bezel_set_menu_options("{\"unknown\":true}");
        int rc6 = bezel_set_menu_options("{}");
        char *out = bezel_alloc(64);
        snprintf(out, 64, "[%d,%d,%d,%d,%d,%d]", rc1, rc2, rc3, rc4, rc5, rc6);
        return out;
    }

    if (!strcmp(cmd, "trayChecks")) {
        int r1 = bezel_tray_set("T", "Tip");
        int r2 = bezel_tray_update(
            "{\"icon\":\"tray.png\",\"template\":true,\"title\":null,\"tooltip\":\"tip\","
            "\"menu\":[{\"id\":\"open\",\"title\":\"Open\"},"
            "{\"id\":\"off\",\"title\":\"Off\",\"enabled\":false},"
            "{\"separator\":true},"
            "{\"id\":\"c\",\"title\":\"Checked\",\"checked\":true},"
            "{\"title\":\"More\",\"items\":[{\"id\":\"m\",\"title\":\"M\"}]}]}");
        int bad1 = bezel_tray_update("[1]");
        int bad2 = bezel_tray_update("{\"menu\":[{\"title\":\"no id\"}]}");
        int bad3 = bezel_tray_update("{\"icon\":\"missing.png\"}");
        int bad4 = bezel_tray_update("{\"colour\":1}");
        int bad5 = bezel_tray_update("{\"menu\":[{\"id\":\"a\",\"title\":\"a\",\"accelerator\":\"Hyper+A\"}]}");
        bz_tray_item_chosen(NULL, "open");
        /* Multi-threaded tray updates */
        pthread_t th[4];
        TrayThreadArg ta[4];
        for (int i = 0; i < 4; i++) {
            ta[i].idx = i;
            pthread_create(&th[i], NULL, tray_spam_thread, &ta[i]);
        }
        for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
        int r_rm = bezel_tray_update(NULL);
        char *out = bezel_alloc(128);
        snprintf(out, 128, "[%d,%d,%d,%d,%d,%d,%d,%d]",
                 r1, r2, bad1, bad2, bad3, bad4, bad5, r_rm);
        return out;
    }

    if (!strcmp(cmd, "clipboardThread")) {
        LaterJob *j = g_new0(LaterJob, 1);
        j->ticket = bezel_ipc_defer();
        pthread_t th;
        pthread_create(&th, NULL, clipboard_thread, j);
        pthread_detach(th);
        return NULL;
    }

    if (!strcmp(cmd, "clipboardCheck")) {
        int r1 = bezel_clipboard_set("hello bezel linux");
        char *got = bezel_clipboard_get();
        int match = (r1 == 0 && got && !strcmp(got, "hello bezel linux")) ? 1 : 0;
        bezel_free(got);
        char *out = bezel_alloc(16);
        snprintf(out, 16, "%d", match);
        return out;
    }

    if (!strcmp(cmd, "quit")) {
        g_timeout_add(150, bz_idle_quit, GINT_TO_POINTER(0));
        return bezel__strdup("0");
    }

    return bezel_ipc_error("unknown command");
}

static const uint8_t MAIN_HTML[] =
    "<!doctype html><html><head><meta charset=utf-8><title>main</title>"
    "<script>window.first = bezel.window.label;</script>"
    "<style>body{margin:0;background:#111827;color:#f3f4f6;font:18px sans-serif}"
    "div[data-bezel-drag-region]{height:32px;background:#1f2937}</style></head>"
    "<body><div data-bezel-drag-region>Drag bar</div><h1>Desktop Linux Test</h1></body></html>";

static const uint8_t CHILD_HTML[] =
    "<!doctype html><html><head><meta charset=utf-8><title>child page</title>"
    "<script>window.first = bezel.window.label;</script></head><body>child</body></html>";

/* Calls the bridge as a frame can: straight through WebKit's own object. */
static const uint8_t FRAME_HTML[] =
    "<!doctype html><script>for (const k of ['', 'x'.repeat(32)])"
    " webkit.messageHandlers.bezel.postMessage(k + JSON.stringify({ id: 0, cmd: 'fromFrame', payload: null }));"
    " parent.postMessage('sent', '*');</script>";

static const uint8_t STRICT_HTML[] =
    "<!doctype html><html><head><meta charset=utf-8>"
    "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'self' 'unsafe-inline'; connect-src 'none'\">"
    "<title>strict</title></head><body>strict</body></html>";

static const uint8_t TINY_PNG[] = {
    0x89,0x50,0x4e,0x47,0x0d,0x0a,0x1a,0x0a,0x00,0x00,0x00,0x0d,0x49,0x48,0x44,0x52,
    0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x01,0x08,0x02,0x00,0x00,0x00,0x90,0x77,0x53,
    0xde,0x00,0x00,0x00,0x0c,0x49,0x44,0x41,0x54,0x08,0xd7,0x63,0xf8,0xcf,0xc0,0x00,
    0x00,0x03,0x01,0x01,0x00,0x18,0xdd,0x8d,0xb0,0x00,0x00,0x00,0x00,0x49,0x45,0x4e,
    0x44,0xae,0x42,0x60,0x82
};

static const uint8_t RANGE_BIN[1024] = { 42 };

static void register_common_assets(void)
{
    bezel_register_asset("/index.html", MAIN_HTML, sizeof MAIN_HTML - 1, "text/html; charset=utf-8");
    bezel_register_asset("/child.html", CHILD_HTML, sizeof CHILD_HTML - 1, "text/html; charset=utf-8");
    bezel_register_asset("/frame.html", FRAME_HTML, sizeof FRAME_HTML - 1, "text/html; charset=utf-8");
    bezel_register_asset("/strict.html", STRICT_HTML, sizeof STRICT_HTML - 1, "text/html; charset=utf-8");
    bezel_register_asset("/tray.png", TINY_PNG, sizeof TINY_PNG, "image/png");
    bezel_register_asset("/range.bin", RANGE_BIN, sizeof RANGE_BIN, "application/octet-stream");
}

static const char API_JS[] =
    "let passed = 0;\n"
    "const ok = (c, what) => { if (!c) throw new Error('FAIL: ' + what); passed++; };\n"
    "const eq = (a, b, what) => ok(JSON.stringify(a) === JSON.stringify(b), what + ' got ' + JSON.stringify(a));\n"
    "const no = async (p, part) => { try { await p; } catch (e) { ok(String(e.message || e).includes(part), part + ' in ' + e); return; } ok(false, 'expected reject: ' + part); };\n"
    "const sleep = ms => new Promise(r => setTimeout(r, ms));\n"
    "const call = (c, p) => bezel.invoke(c, p);\n"
    "const win = (op, p) => call('bezel.window.' + op, p);\n"
    "const next = (name, ms = 4000) => new Promise((res, rej) => { const off = bezel.on(name, v => { off(); res(v); }); setTimeout(() => rej(new Error('timeout ' + name)), ms); });\n"
    "const inWin = (label, js) => call('evalIn', { label, js });\n"
    "const until = async (fn, what) => { for (let i = 0; i < 100; i++) { if (await fn()) return ok(true, what); await sleep(30); } ok(false, what); };\n"
    "\n"
    "/* 1. Deferred IPC + error values */\n"
    "const order = [];\n"
    "const slow = call('later', { ms: 200, value: { n: 1 } }).then(v => { order.push('slow'); return v; });\n"
    "const fast = call('later', { ms: 10, value: 'f' }).then(v => { order.push('fast'); return v; });\n"
    "eq(await call('who'), 'main', 'who');\n"
    "eq([await slow, await fast], [{ n: 1 }, 'f'], 'deferred values');\n"
    "eq(order, ['fast', 'slow'], 'completion order');\n"
    "await no(call('later', { ms: 5, ok: false, text: 'boom' }), 'boom');\n"
    "try { await call('fail', { json: '{\"code\":\"expired\"}' }); ok(false, 'typed err'); } catch (e) { eq([e instanceof Error, e], [false, { code: 'expired' }], 'error object'); }\n"
    "try { await call('fail', { later: true }); ok(false, 'deferred typed err'); } catch (e) { eq(e, { code: 'late', n: [1] }, 'deferred error object'); }\n"
    "\n"
    "/* 2. Main window options, state, control, monitors, events */\n"
    "let s = await win('state');\n"
    "eq([s.label, s.title, s.x, s.y, s.theme, window.first, bezel.window.label], ['main', 'main', 40, 60, 'dark', 'main', 'main'], 'main options');\n"
    "await win('setTitle', { title: 'Main' }); eq((await win('state')).title, 'Main', 'setTitle');\n"
    "let got = next('bezel:resize'); await win('setSize', { width: 640, height: 480 }); eq(await got, { width: 640, height: 480 }, 'resize event');\n"
    "s = await win('state'); eq([s.width, s.height, s.x, s.y], [640, 480, 40, 60], 'setSize keeps top left');\n"
    "got = next('bezel:move'); await win('setPosition', { x: 100, y: 120 }); eq(await got, { x: 100, y: 120 }, 'move event');\n"
    "await win('center'); s = await win('state');\n"
    "const mons = await win('monitors');\n"
    "ok(mons.length >= 1 && mons.filter(m => m.primary).length === 1 && mons[0].workArea.height > 0 && mons.some(m => m.current), 'monitors');\n"
    "const wa = mons.find(m => m.primary).workArea;\n"
    "ok(Math.abs(s.x + s.outerWidth / 2 - wa.x - wa.width / 2) <= 1 && Math.abs(s.y + s.outerHeight / 2 - wa.y - wa.height / 2) <= 1, 'center');\n"
    "const before = await win('state');\n"
    "await win('maximize'); s = await win('state'); ok(s.maximized && s.width === wa.width, 'maximize');\n"
    "await win('toggleMaximize'); s = await win('state'); eq([s.maximized, s.width, s.x], [false, before.width, before.x], 'unmaximize');\n"
    "for (const [op, key] of [['minimize', 'minimized'], ['setFullscreen', 'fullscreen'], ['setAlwaysOnTop', 'alwaysOnTop']]) { await win(op); ok((await win('state'))[key], op); }\n"
    "await win('unminimize'); await win('setFullscreen', { value: false }); await win('setAlwaysOnTop', { value: false });\n"
    "s = await win('state'); eq([s.minimized, s.fullscreen, s.alwaysOnTop], [false, false, false], 'flags undone');\n"
    "await win('hide'); eq((await win('state')).visible, false, 'hide');\n"
    "await win('show'); await win('focus'); eq((await win('state')).visible, true, 'show');\n"
    "got = next('bezel:theme'); await win('setTheme', { value: 'light' }); eq(await got, { theme: 'light' }, 'theme event');\n"
    "await win('setVibrancy', { value: 'sidebar' }); s = await win('state'); eq([s.vibrancy, s.material], [true, 'sidebar'], 'vibrancy');\n"
    "await win('setVibrancy', { value: false }); eq((await win('state')).vibrancy, false, 'vibrancy off');\n"
    "await no(win('setVibrancy', { value: 'glass' }), 'unknown window material');\n"
    "await no(win('setSize', { width: 0, height: 10 }), 'expected {width, height}');\n"
    "await no(win('nonsense'), 'unknown window operation');\n"
    "document.querySelector('[data-bezel-drag-region]').dispatchEvent(new MouseEvent('mousedown', { bubbles: true, button: 0, detail: 2 }));\n"
    "await until(async () => (await win('state')).maximized, 'drag region double click');\n"
    "await win('unmaximize');\n"
    "\n"
    "/* 3. Multi-window + per-window capabilities + events */\n"
    "await win('open', { label: 'display-1', url: 'child.html?n=1', width: 400, height: 300, x: 10, y: 20, title: 'd1', fileDrops: true, frameless: true, transparent: true });\n"
    "await win('open', { label: 'other-1', url: 'child.html' });\n"
    "eq(await win('list'), ['main', 'display-1', 'other-1'], 'list');\n"
    "await no(win('open', { label: 'display-1' }), 'label is open');\n"
    "await no(win('open', { label: 'bad label' }), 'bad window label');\n"
    "await no(win('open', { label: 'x', url: 'https://example.com/' }), 'own pages');\n"
    "await until(async () => await inWin('display-1', 'return document.title') === 'child page', 'child loaded');\n"
    "await until(async () => await inWin('other-1', 'return document.title') === 'child page', 'other loaded');\n"
    "eq(await inWin('display-1', 'return window.first'), 'display-1', 'child label before first script');\n"
    "eq(await inWin('display-1', 'return await bezel.invoke(\"who\")'), 'display-1', 'caller label');\n"
    "await no(inWin('display-1', 'await bezel.invoke(\"bezel.window.open\",{label:\"z\"})'), 'window:all');\n"
    "await no(inWin('display-1', 'await bezel.invoke(\"bezel.window.state\",{label:\"main\"})'), 'window:all');\n"
    "await no(inWin('other-1', 'await bezel.invoke(\"who\")'), 'capability denied: ipc');\n"
    "await no(inWin('other-1', 'await bezel.invoke(\"bezel.window.state\")'), 'window:control');\n"
    "eq(await inWin('display-1', 'return await bezel.dialog.openFile()'), null, 'dialog:open');\n"
    "await no(inWin('display-1', 'await bezel.dialog.saveFile()'), 'dialog');\n"
    "\n"
    "const hear = \"window.heard=[];bezel.on('hello',v=>heard.push(v));return 0\";\n"
    "await inWin('display-1', hear); await inWin('other-1', hear);\n"
    "const mine = []; bezel.on('hello', v => mine.push(v));\n"
    "eq(await call('emit', { to: 'display-1' }), 0, 'emit_to');\n"
    "eq(await call('emit'), 0, 'emit all');\n"
    "eq(await call('emit', { to: 'bad label' }), -1, 'bad emit label');\n"
    "await until(async () => JSON.stringify(await inWin('display-1', 'return heard')) === '[7,8]', 'child heard both');\n"
    "eq(await inWin('other-1', 'return heard'), [8], 'other heard broadcast');\n"
    "eq(mine, [8], 'main heard broadcast');\n"
    "got = next('from-child');\n"
    "await inWin('display-1', \"await bezel.invoke('bezel.events.emit',{name:'from-child',payload:{a:[1,2]},to:'main'});return 0\");\n"
    "eq(await got, { a: [1, 2] }, 'page to page event');\n"
    "await no(call('bezel.events.emit', { name: 'bezel:close-requested' }), 'event not sent');\n"
    "\n"
    "/* 4. File drops */\n"
    "await inWin('display-1', \"window.drops=[];for(const e of ['drag-enter','drag-over','drag-leave','drop'])bezel.on('bezel:'+e,v=>drops.push([e,v]));return 0\");\n"
    "eq(await call('drop', { label: 'display-1' }), { accepted: true }, 'drop on display-1');\n"
    "await until(async () => (await inWin('display-1', 'return drops.length')) === 4, 'drop events');\n"
    "const drops = await inWin('display-1', 'return drops');\n"
    "eq(drops.map(d => d[0]), ['drag-enter', 'drag-over', 'drag-leave', 'drop'], 'drop order');\n"
    "eq([drops[1][1].x, drops[1][1].y], [45, 55], 'drag-over pos');\n"
    "eq([drops[3][1].paths, drops[3][1].x, drops[3][1].y], [['/tmp/a b.txt', '/tmp/c.png'], 30, 40], 'drop paths & pos');\n"
    "eq(await call('drop', { label: 'other-1' }), { accepted: false }, 'no drops unless enabled');\n"
    "\n"
    "/* 5. Close guards & destroy */\n"
    "await win('open', { label: 'stubborn', url: 'child.html' });\n"
    "await win('close', { label: 'stubborn' });\n"
    "ok((await win('list')).includes('stubborn'), 'native refused close');\n"
    "await win('destroy', { label: 'stubborn' });\n"
    "ok(!(await win('list')).includes('stubborn'), 'destroy');\n"
    "await win('setCloseGuard', { label: 'display-1' });\n"
    "await inWin('display-1', \"window.asked=0;bezel.on('bezel:close-requested',()=>asked++);return 0\");\n"
    "await win('close', { label: 'display-1' });\n"
    "await until(async () => (await inWin('display-1', 'return asked')) === 1, 'close-requested to page');\n"
    "ok((await win('list')).includes('display-1'), 'closeGuard keeps window open');\n"
    "await win('destroy', { label: 'display-1' });\n"
    "await win('close', { label: 'other-1' });\n"
    "eq(await win('list'), ['main'], 'plain close');\n"
    "\n"
    "/* 6. Large JSON replies, raw bytes, event ordering, blob scoping, strict CSP fallback */\n"
    "for (const n of [1000, 70000, 262144, 1048576, 5242880]) for (const later of [false, true]) {\n"
    "  if (later && n < 70000) continue;\n"
    "  const r = await call('big', { n, later });\n"
    "  ok(r.length === await call('expect', { n }) && r[0].text === '\"quoted\" caf\\u00e9 \\u2014 line\\n', 'big ' + n + ' ' + later);\n"
    "}\n"
    "eq(await call('waiting'), 0, 'all blobs consumed');\n"
    "for (const [n, thread] of [[0, false], [256, false], [1048576, true], [5242880, false]]) {\n"
    "  const b = await call('bytes', { n, thread });\n"
    "  ok(b instanceof ArrayBuffer && b.byteLength === n, 'bytes ' + n);\n"
    "  const u = new Uint8Array(b); let g = true; for (let i = 0; i < u.length; i++) if (u[i] !== (i & 255)) { g = false; break; } ok(g, 'bytes data ' + n);\n"
    "}\n"
    "await win('open', { label: 'display-2', url: 'child.html' });\n"
    "await until(async () => await inWin('display-2', 'return document.title') === 'child page', 'd2 loaded');\n"
    "await inWin('display-2', \"window.seq=[];bezel.on('seq',v=>seq.push(v instanceof ArrayBuffer?'b'+v.byteLength:Array.isArray(v)?'big':v));return 0\");\n"
    "const seq = []; const offSeq = bezel.on('seq', v => seq.push(v instanceof ArrayBuffer ? 'b' + v.byteLength : Array.isArray(v) ? 'big' : v));\n"
    "await call('burst', {});\n"
    "await until(() => seq.length === 4, 'burst main');\n"
    "eq(seq, [1, 'b5', 'big', 4], 'burst order main');\n"
    "await until(async () => (await inWin('display-2', 'return seq.length')) === 4, 'burst d2');\n"
    "eq(await inWin('display-2', 'return seq'), [1, 'b5', 'big', 4], 'burst order d2');\n"
    "offSeq();\n"
    "await call('blobFor');\n"
    "eq(await inWin('display-2', \"return (await fetch('bezel://app/__bezel/t')).status\"), 404, 'blob belongs to one window');\n"
    "eq([(await fetch('__bezel/t')).status, (await fetch('__bezel/t')).status], [200, 404], 'blob served once');\n"
    "eq(await call('waiting'), 0, 'no leaked blobs');\n"
    "await win('destroy', { label: 'display-2' });\n"
    "\n"
    "await win('open', { label: 'display-s', url: 'strict.html' });\n"
    "await until(async () => await inWin('display-s', 'return document.title') === 'strict', 'strict loaded');\n"
    "const sb = await inWin('display-s', \"const r = await bezel.invoke('big', { n: 200000, later: true }); return r.length\");\n"
    "eq(sb, await call('expect', { n: 200000 }), 'strict CSP fallback for large JSON');\n"
    "const sbytes = await inWin('display-s', \"return bezel.invoke('bytes', { n: 9 }).then(b => b.byteLength, e => e.message)\");\n"
    "ok(String(sbytes).includes('cannot get raw bytes'), 'strict CSP rejects bytes');\n"
    "await win('destroy', { label: 'display-s' });\n"
    "\n"
    "/* 7. Menus, tray, opener, dialogs, clipboard, Range, secure context, nav block */\n"
    "eq(await call('menuChecks'), [0, -1, 0, -1, -1, 0], 'menu add & options');\n"
    "got = next('bezel:menu'); await call('menuTrigger', { id: 'new' }); eq(await got, { id: 'new' }, 'menu event');\n"
    "got = next('bezel:menu'); eq(await call('trayChecks'), [0, 0, -1, -1, -1, -1, -1, 0], 'tray validation & threads'); eq(await got, { id: 'open', tray: true }, 'tray menu event');\n"
    "eq(await call('clipboardCheck'), 1, 'clipboard roundtrip');\n"
    "eq(await call('clipboardThread'), 300, 'clipboard from a thread');\n"
    "await call('bezel.opener.openUrl', { url: 'https://example.com/x' });\n"
    "await call('bezel.opener.openUrl', { url: 'mailto:a@example.com' });\n"
    "await call('bezel.opener.openUrl', { url: 'tel:+15551234567' });\n"
    "for (const u of ['file:///etc/passwd', 'javascript:alert(1)', 'x-scheme://a', '']) await no(call('bezel.opener.openUrl', { url: u }), 'only http');\n"
    "eq(await call('bezel.dialog.openFile', { directory: true, multiple: true }), null, 'headless dialog');\n"
    "const r206 = await fetch('range.bin', { headers: { Range: 'bytes=10-29' } });\n"
    "eq([r206.status, (await r206.arrayBuffer()).byteLength], [206, 20], 'Range 206');\n"
    "ok(isSecureContext, 'secure context');\n"
    "\n"
    "/* 8. Only the top frame has a bridge; a reload keeps it */\n"
    "for (const sandbox of [null, 'allow-scripts']) {\n"
    "  const f = document.createElement('iframe'); if (sandbox) f.setAttribute('sandbox', sandbox);\n"
    "  const sent = new Promise(r => addEventListener('message', e => r(e.data), { once: true }));\n"
    "  f.src = 'frame.html'; document.body.append(f);\n"
    "  eq(await sent, 'sent', 'frame ran ' + sandbox); await sleep(100); f.remove();\n"
    "  eq(await call('frameCalls'), 0, 'subframe refused ' + sandbox);\n"
    "}\n"
    "await win('open', { label: 'display-3', url: 'child.html' });\n"
    "await until(async () => await inWin('display-3', 'return document.title') === 'child page', 'd3 loaded');\n"
    "await inWin('display-3', 'document.title=\"old\";setTimeout(()=>location.reload(),0);return 0');\n"
    "await until(async () => await inWin('display-3', 'return document.title').catch(() => 0) === 'child page', 'd3 reloaded');\n"
    "eq(await inWin('display-3', 'return [await bezel.invoke(\"who\"), await bezel.invoke(\"later\", { ms: 5, value: 3 })]'), ['display-3', 3], 'bridge after a reload');\n"
    "await win('destroy', { label: 'display-3' });\n"
    "for (const u of ['https://example.com/', 'file:///etc/hosts', 'data:text/html,x', 'bezel://other/']) location.href = u;\n"
    "await sleep(250); eq(location.href, 'bezel://app/index.html', 'navigation blocked');\n"
    "return passed;\n";

/* ---- start handler test (with background thread & refusal) -------------- */

static void *start_worker(void *arg)
{
    (void)arg;
    char *st = bezel_window_call("main", "state", "{}");
    bezel_free(st);
    char *e = bezel_window_call("main", "setTitle", "{\"title\":\"from start\"}");
    bezel_free(e);
    return NULL;
}

static pthread_t g_start_thread;
static int g_refuse_code = 0;

static int on_start_ok(void *ctx)
{
    (void)ctx;
    bezel_set_window_options("{\"width\":500,\"height\":410}");
    char *err = bezel_window_call("early", "open", "{\"url\":\"child.html\",\"width\":300}");
    if (err) {
        bezel_free(err);
        return 9;
    }
    pthread_create(&g_start_thread, NULL, start_worker, NULL);
    return 0;
}

static int on_start_refuse(void *ctx)
{
    (void)ctx;
    return g_refuse_code;
}

static int run_start_test(void)
{
    register_common_assets();
    bezel_set_capabilities(BEZEL_CAP_ALL);
    bezel_set_start_handler(on_start_ok, NULL);
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.headless = 1;
    const char *eval =
        "for (let i = 0; i < 100 && (await bezel.invoke('bezel.window.state')).title !== 'from start'; i++) "
        "await new Promise(r => setTimeout(r, 20));"
        "const s = await bezel.invoke('bezel.window.state');"
        "return [await bezel.invoke('bezel.window.list'), s.width, s.height, s.title];";
    int rc = bezel_run(&cfg, NULL, eval, NULL, 15000);
    pthread_join(g_start_thread, NULL);
    /* Calling bezel_window_call after run ended must fail immediately, not block. */
    char *after = bezel_window_call("main", "state", "{}");
    assert(after && after[0] == 1);
    bezel_free(after);
    fprintf(stderr, "joined\n");
    return rc;
}

static int run_refuse_test(void)
{
    register_common_assets();
    g_refuse_code = 7;
    bezel_set_start_handler(on_start_refuse, NULL);
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.headless = 1;
    int rc = bezel_run(&cfg, NULL, "1", NULL, 5000);
    assert(rc == 7);
    bezel_set_start_handler(NULL, NULL);
    return bezel_run(&cfg, NULL, "'and runs again'", NULL, 15000);
}

/* ---- single instance test ----------------------------------------------- */

static int on_single_event(const char *label, const char *event,
                           const char *json, void *ctx)
{
    (void)label;
    (void)ctx;
    if (!strcmp(event, "second-instance")) {
        char *args = bz_json_raw(json, "args");
        if (args) {
            puts(args);
            fflush(stdout);
            g_free(args);
        }
        bezel_quit(0);
    }
    return 0;
}

/* The second process: argv is what it hands over, "single" first. It is told
 * apart by a flag because Rosetta loses a custom argv[0]. */
static int run_second_instance(int argc, char **argv)
{
    if (argc < 2) return 2;
    return bezel_single_instance(argv[1], argc, (const char *const *)argv) != 0;
}

static int run_single_test(const char *app_id, const char *self_exe)
{
    register_common_assets();
    int first = bezel_single_instance(app_id, 0, NULL);
    if (!first) return 0;
    assert(first == 1);
    bezel_set_window_handler(on_single_event, NULL);
    pid_t child = fork();
    if (child == 0) {
        usleep(200000);
        execl(self_exe, self_exe, "--second-instance", "single", app_id,
              "--open", "a file \"x\".txt", (char *)NULL);
        _exit(127);
    }
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.headless = 1;
    return bezel_run(&cfg, NULL, NULL, NULL, 10000);
}

/* ---- restart test ------------------------------------------------------- */

static int run_restart_test(const char *marker)
{
    register_common_assets();
    bezel_set_capabilities(BEZEL_CAP_RESTART);
    if (access(marker, F_OK) == 0) {
        puts("restarted");
        fflush(stdout);
        return 0;
    }
    FILE *f = fopen(marker, "w");
    if (f) {
        fputs("1", f);
        fclose(f);
    }
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.headless = 1;
    return bezel_run(&cfg, NULL, "await bezel.invoke('bezel.app.restart')",
                     NULL, 10000);
}

static int run_restarts_cap_test(const char *starts_file)
{
    register_common_assets();
    bezel_set_capabilities(BEZEL_CAP_RESTART);
    /* Open an extra fd that must NOT leak across restart. */
    int extra = open("/dev/null", O_RDONLY);
    (void)extra;
    FILE *f = fopen(starts_file, "a");
    if (f) {
        fputs("0", f);
        fclose(f);
    }
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.headless = 1;
    return bezel_run(&cfg, NULL, "await bezel.invoke('bezel.app.restart')",
                     NULL, 10000);
}

/* ---- custom origin tauri://localhost storage persistence test ----------- */

static const uint8_t ORIGIN_HTML[] =
    "<!doctype html><title>origin</title><script>"
    "window.runOrigin = async (mode) => {"
    "  const db = await new Promise((res, rej) => {"
    "    const r = indexedDB.open('uv', 1);"
    "    r.onupgradeneeded = () => r.result.createObjectStore('kv');"
    "    r.onsuccess = () => res(r.result); r.onerror = () => rej(r.error);"
    "  });"
    "  if (mode === 'write') {"
    "    localStorage.setItem('theme', 'midnight');"
    "    await new Promise((res, rej) => {"
    "      const tx = db.transaction('kv', 'readwrite');"
    "      tx.objectStore('kv').put({ v: 42 }, 'cfg');"
    "      tx.oncomplete = res; tx.onerror = () => rej(tx.error);"
    "    });"
    "    return [location.origin, 'written'];"
    "  }"
    "  const v = await new Promise((res, rej) => {"
    "    const tx = db.transaction('kv', 'readonly');"
    "    const g = tx.objectStore('kv').get('cfg');"
    "    g.onsuccess = () => res(g.result || null); g.onerror = () => rej(g.error);"
    "  });"
    "  return [location.origin, localStorage.getItem('theme'), v];"
    "};</script>";

static int run_origin_test(const char *mode)
{
    bezel_set_page_origin("tauri://localhost");
    bezel_register_asset("/index.html", ORIGIN_HTML, sizeof ORIGIN_HTML - 1,
                         "text/html; charset=utf-8");
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.headless = 0; /* non-ephemeral: tests real on-disk persistence under Xvfb! */
    cfg.width = 400;
    cfg.height = 300;
    char js[128];
    snprintf(js, sizeof js,
             "const r = await window.runOrigin('%s'); bezel.invoke('done', r); return r;",
             mode);
    /* In windowed mode, startup_eval_js runs and does not auto-exit; quit once done! */
    bezel_set_ipc_handler(test_ipc, NULL);
    snprintf(js, sizeof js,
             "const r = await window.runOrigin('%s'); bezel.invoke('quit'); return r;",
             mode);
    return bezel_run(&cfg, NULL, js, NULL, 10000);
}

/* ---- windowed tray missing-library warning test ------------------------- */

static int run_tray_windowed_test(void)
{
    register_common_assets();
    bezel_set_ipc_handler(test_ipc, NULL);
    bezel_tray_set("App", "Tooltip");
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.headless = 0;
    cfg.width = 320;
    cfg.height = 240;
    return bezel_run(&cfg, NULL, "bezel.invoke('quit'); return document.title;", NULL, 10000);
}

/* ---- a handler that closes the window it is told about ------------------ */

static const char *g_close_on; /* the event that closes its window */
static int g_after_close;      /* events for a window that is gone */

static int on_closing_event(const char *label, const char *event,
                            const char *json, void *ctx)
{
    (void)json;
    (void)ctx;
    if (strcmp(event, "closed") && !bz_find_pane_by_label(label))
        g_after_close++;
    if (strcmp(event, g_close_on)) return 0;
    bezel_free(bezel_window_call(label, "destroy", NULL));
    /* `label` stays readable for the whole call. */
    if (strcmp(label, "pop") && strcmp(label, "main")) g_after_close++;
    return 0;
}

static BzPane *open_pop(const char *event)
{
    g_close_on = event;
    char *err = bezel_window_call("pop", "open",
                                  "{\"url\":\"child.html\",\"fileDrops\":true}");
    assert(!err);
    BzPane *p = bz_find_pane_by_label("pop");
    assert(p);
    return p;
}

static void popped(const char *what)
{
    if (bz_find_pane_by_label("pop") || g_after_close) {
        fprintf(stderr, "closing on %s: open or used after close\n", what);
        exit(1);
    }
    printf("%s ", what);
}

static const char *g_last_event;

static gboolean closing_steps(gpointer unused)
{
    (void)unused;
    if (!bz.loaded) return G_SOURCE_CONTINUE;
    BzPane *p = open_pop("blur");
    p->focused = TRUE;
    bz_on_focus_out(p->window, NULL, p);
    popped("blur");

    p = open_pop("menu");
    bz_find_pane_by_label("main")->focused = FALSE;
    p->focused = TRUE;
    bz_menu_item_activate(NULL, (gpointer) "close");
    popped("menu");

    p = open_pop("close-requested");
    bz_on_delete(p->window, NULL, p);
    popped("close-requested");

    open_pop("close-requested");
    bezel_free(bezel_window_call("pop", "close", NULL));
    popped("close");

    p = open_pop("drag-leave");
    p->drag_entered = TRUE;
    g_signal_emit_by_name(p->view, "drag-leave", NULL, 0u);
    popped("drag-leave");

    p = open_pop("move");
    GdkEventConfigure ev = { .x = 7, .y = 9, .width = 77, .height = 99 };
    p->last_sent_x = p->last_sent_w = -1;
    bz_on_configure(p->window, &ev, p);
    popped("move");

    p = open_pop("web-process-gone");
    WebKitWebView *view = g_object_ref(p->view);
    bz_on_web_process_terminated(view, WEBKIT_WEB_PROCESS_CRASHED, p);
    g_object_unref(view);
    popped("web-process-gone");

    /* The main window last: it ends the app. */
    g_close_on = g_last_event;
    if (!strcmp(g_last_event, "quit-requested")) {
        bz_request_quit(FALSE);
    } else {
        if (!bz.pending_instances)
            bz.pending_instances = g_ptr_array_new_with_free_func(g_free);
        g_ptr_array_add(bz.pending_instances, g_strdup("{}"));
        g_ptr_array_add(bz.pending_instances, g_strdup("{}"));
        bz_deliver_instances();
    }
    popped(g_last_event);
    return G_SOURCE_REMOVE;
}

static int run_closing_test(const char *last)
{
    g_last_event = last;
    register_common_assets();
    bezel_set_capabilities(BEZEL_CAP_ALL);
    bezel_set_window_handler(on_closing_event, NULL);
    g_close_on = "";
    g_timeout_add(20, closing_steps, NULL);
    return bezel_run(NULL, NULL, NULL, NULL, 20000);
}

/* ---- quitting while a dialog is open ------------------------------------ */

static int count_dialogs(GtkWidget **first)
{
    int n = 0;
    GList *tops = gtk_window_list_toplevels();
    for (GList *it = tops; it; it = it->next)
        if (GTK_IS_DIALOG(it->data) && gtk_widget_get_visible(it->data)) {
            if (first) *first = it->data;
            n++;
        }
    g_list_free(tops);
    return n;
}

/* One dialog, then a second one inside it, then the end of the app. */
static gboolean quit_dialog_steps(gpointer unused)
{
    (void)unused;
    static int open = 0;
    if (!bz.loaded || count_dialogs(NULL) != open) return G_SOURCE_CONTINUE;
    if (open == 2) {
        bezel_quit(0);
        return G_SOURCE_REMOVE;
    }
    open++;
    g_timeout_add(50, quit_dialog_steps, NULL);
    char *got = open == 1 ? bezel_dialog_open_file(NULL, NULL)
                          : bezel_dialog_save("{\"defaultName\":\"a\"}");
    assert(!got && bz.stopping);
    assert(!bezel_dialog_open("{}")); /* and none opens any more */
    printf("closed ");
    return G_SOURCE_REMOVE;
}

static int run_quit_dialog_test(void)
{
    register_common_assets();
    g_timeout_add(50, quit_dialog_steps, NULL);
    return bezel_run(NULL, NULL, NULL, NULL, 0);
}

/* ---- menu order --------------------------------------------------------- */

static void print_menu_bar(void)
{
    BzPane *p = bz_find_pane_by_label("main");
    GList *tops = gtk_container_get_children(GTK_CONTAINER(p->menubar));
    for (GList *it = tops; it; it = it->next)
        printf("%s%s", it == tops ? "" : ",",
               gtk_menu_item_get_label(GTK_MENU_ITEM(it->data)));
    printf(" ");
    g_list_free(tops);
}

static void *menu_order_thread(void *arg)
{
    (void)arg;
    bezel_set_menu_options("{\"order\":[\"Tools\"]}");
    return NULL;
}

static gboolean menu_order_steps(gpointer unused)
{
    (void)unused;
    static int step = 0;
    if (!bz.loaded) return G_SOURCE_CONTINUE;
    print_menu_bar();
    if (step++) {
        bezel_set_menu_options(NULL);
        print_menu_bar();
        bezel_quit(0);
        return G_SOURCE_REMOVE;
    }
    pthread_t th;
    pthread_create(&th, NULL, menu_order_thread, NULL);
    pthread_join(th, NULL);
    return G_SOURCE_CONTINUE;
}

static int run_menu_order_test(void)
{
    register_common_assets();
    bezel_menu_add("File", "f", "F", NULL);
    bezel_menu_add("Edit", "e", "E", NULL);
    bezel_menu_add("Tools", "t", "T", NULL);
    bezel_menu_add("File", "g", "G", NULL);
    bezel_set_menu_options(
        "{\"order\":[\"Tools\",\"None\",\"Edit\",\"Tools\"]}");
    g_timeout_add(50, menu_order_steps, NULL);
    return bezel_run(NULL, NULL, NULL, NULL, 10000);
}

/* ---- camera and microphone ---------------------------------------------- */

/* The user allows the microphone only. */
static gboolean media_answer(gpointer unused)
{
    (void)unused;
    GtkWidget *dialog = NULL;
    if (count_dialogs(&dialog) != 1) return G_SOURCE_CONTINUE;
    char *text = NULL;
    g_object_get(dialog, "text", &text, NULL);
    printf("[%s] ", text);
    gtk_dialog_response(GTK_DIALOG(dialog), strstr(text, "microphone")
                                                ? GTK_RESPONSE_ACCEPT
                                                : GTK_RESPONSE_CANCEL);
    g_free(text);
    return G_SOURCE_CONTINUE;
}

static gboolean media_mock(gpointer unused)
{
    (void)unused;
    BzPane *p = bz_find_pane_by_label("main");
    if (!p) return G_SOURCE_CONTINUE;
    webkit_settings_set_enable_mock_capture_devices(
        webkit_web_view_get_settings(p->view), TRUE);
    return G_SOURCE_REMOVE;
}

/* `mode` is ask, headless or mirror. */
static int run_media_test(const char *mode)
{
    static const char js[] =
        "const ask = q => navigator.mediaDevices.getUserMedia(q).then("
        "s => { s.getTracks().forEach(t => t.stop()); return 'yes'; }, e => e.name);"
        "const both = Promise.all([ask({ audio: true }), ask({ audio: true })]);"
        "return [...await both, await ask({ audio: true }), await ask({ video: true }),"
        " await ask({ video: true }), await ask({ audio: true, video: true })];";
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    register_common_assets();
    cfg.title = "Recorder";
    cfg.headless = !strcmp(mode, "headless");
    if (!strcmp(mode, "mirror")) bezel_set_mirror(NULL);
    bezel_set_window_options("{\"title\":\"Not the app's name\"}");
    bezel_set_media_permissions(BEZEL_MEDIA_CAMERA | BEZEL_MEDIA_MICROPHONE);
    g_idle_add_full(G_PRIORITY_HIGH, media_mock, NULL, NULL);
    g_timeout_add(100, media_answer, NULL);
    return bezel_run(&cfg, NULL, js, NULL, 15000);
}

/* ---- a thread that waits when the run ends ------------------------------ */

static void *late_caller(void *arg)
{
    char *got = bezel_window_call("main", "state", NULL);
    *(int *)arg = got && got[0] == 1;
    bezel_free(got);
    return NULL;
}

static gpointer g_late_call;

static gboolean late_steps(gpointer arg)
{
    static pthread_t th;
    int *refused = arg;
    pthread_create(&th, NULL, late_caller, refused);
    while (!g_late_call) {
        g_mutex_lock(&bz.sync_mu);
        if (bz.pending_sync) g_late_call = bz.pending_sync->data;
        g_mutex_unlock(&bz.sync_mu);
    }
    bz_stop(0);
    pthread_detach(th);
    return G_SOURCE_REMOVE;
}

static int run_late_call_test(void)
{
    static int refused = -1;
    register_common_assets();
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.headless = 1;
    g_timeout_add(100, late_steps, &refused);
    int rc = bezel_run(&cfg, NULL, NULL, NULL, 10000);
    for (int i = 0; i < 200 && refused < 0; i++) usleep(10000);
    int left = g_main_context_find_source_by_user_data(NULL, g_late_call) != NULL;
    printf("refused %d, left behind %d\n", refused, left);
    return rc;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: desktop_linux <api|start|refuse|single|restart|restarts|origin-write|origin-read|tray-win|closing|quit-dialog|menu-order|media|late-call|resource>\n");
        return 2;
    }
    const char *mode = argv[1];
    if (!strcmp(mode, "api")) {
        register_common_assets();
        bezel_set_ipc_handler(test_ipc, NULL);
        bezel_set_window_handler(on_window_event, NULL);
        bezel_set_capabilities(BEZEL_CAP_ALL);
        bezel_set_window_capabilities("display-*",
                                      BEZEL_CAP_WINDOW_CONTROL | BEZEL_CAP_EVENTS |
                                          BEZEL_CAP_IPC | BEZEL_CAP_DIALOG_OPEN);
        bezel_set_window_options(
            "{\"title\":\"main\",\"x\":40,\"y\":60,\"theme\":\"dark\",\"titleBar\":\"overlay\"}");
        bezel_menu_add("File", "new", "New Terminal", "CmdOrCtrl+T");
        BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
        cfg.headless = 1;
        const char *shot = argc > 2 ? argv[2] : NULL;
        return bezel_run(&cfg, NULL, API_JS, shot, 30000);
    }
    if (!strcmp(mode, "start")) return run_start_test();
    if (!strcmp(mode, "refuse")) return run_refuse_test();
    if (!strcmp(mode, "single")) return run_single_test(argv[2], argv[0]);
    if (!strcmp(mode, "--second-instance"))
        return run_second_instance(argc - 2, argv + 2);
    if (!strcmp(mode, "restart")) return run_restart_test(argv[2]);
    if (!strcmp(mode, "restarts")) return run_restarts_cap_test(argv[2]);
    if (!strcmp(mode, "origin-write")) return run_origin_test("write");
    if (!strcmp(mode, "origin-read")) return run_origin_test("read");
    if (!strcmp(mode, "tray-win")) return run_tray_windowed_test();
    if (!strcmp(mode, "closing")) return run_closing_test(argv[2]);
    if (!strcmp(mode, "quit-dialog")) return run_quit_dialog_test();
    if (!strcmp(mode, "menu-order")) return run_menu_order_test();
    if (!strcmp(mode, "media")) return run_media_test(argv[2]);
    if (!strcmp(mode, "late-call")) return run_late_call_test();
    if (!strcmp(mode, "resource")) {
        char *path = bezel_resource_path(argv[2]);
        puts(path ? path : "none");
        bezel_free(path);
        return 0;
    }
    return 2;
}
