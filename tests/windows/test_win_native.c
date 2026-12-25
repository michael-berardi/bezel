/* SPDX-License-Identifier: Apache-2.0
 * Native Win32 test suite for platform/windows/bezel_win.c (runs in Wine and on
 * real Windows without requiring WebView2 to render pixels). */
#include "windows/bezel_win.c"

static int g_passed = 0;
static int g_failed = 0;

#define CHECK(cond, msg) do {                                                  \
    if (cond) {                                                                \
        g_passed++;                                                            \
    } else {                                                                   \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__);              \
        g_failed++;                                                            \
    }                                                                          \
} while (0)

/* Minimal 1x1 RGBA PNG for tray icon tests. */
static const uint8_t TINY_PNG[] = {
    0x89,0x50,0x4E,0x47,0x0D,0x0A,0x1A,0x0A,0x00,0x00,0x00,0x0D,0x49,0x48,0x44,0x52,
    0x00,0x00,0x00,0x10,0x00,0x00,0x00,0x10,0x08,0x06,0x00,0x00,0x00,0x1F,0xF3,0xFF,
    0x61,0x00,0x00,0x00,0x1A,0x49,0x44,0x41,0x54,0x78,0x9C,0x63,0x70,0x58,0xF0,0xFF,
    0x3F,0x25,0x98,0x61,0xD4,0x80,0x51,0x03,0x46,0x0D,0x18,0x2E,0x06,0x00,0x00,0xFD,
    0x4F,0xDE,0x1F,0x73,0x12,0x96,0x64,0x00,0x00,0x00,0x00,0x49,0x45,0x4E,0x44,0xAE,
    0x42,0x60,0x82
};

/* Recorded window events */
static char g_events[64][256];
static int g_event_count = 0;
static int g_refuse_stubborn = 1;

static int on_win_event(const char *label, const char *event, const char *json,
                        void *ctx)
{
    (void)ctx;
    if (g_event_count < 64) {
        snprintf(g_events[g_event_count++], 256, "%s:%s:%s",
                 label ? label : "", event ? event : "", json ? json : "");
    }
    if (!strcmp(label, "stubborn") && !strcmp(event, "close-requested") &&
        g_refuse_stubborn)
        return 1;
    return 0;
}

static int seen_event(const char *prefix)
{
    int i;
    for (i = 0; i < g_event_count; i++)
        if (!strncmp(g_events[i], prefix, strlen(prefix))) return 1;
    return 0;
}

static int seen_event_contains(const char *needle)
{
    int i;
    for (i = 0; i < g_event_count; i++)
        if (strstr(g_events[i], needle)) return 1;
    return 0;
}

/* Minimal IDataObject carrying CF_HDROP to test OLE IDropTarget end-to-end. */
typedef struct TestDataObj {
    IDataObject iface;
    LONG ref;
    const WCHAR *const *paths;
    int count;
} TestDataObj;

static HRESULT STDMETHODCALLTYPE tdo_QI(IDataObject *s, REFIID r, void **o)
{
    if (IsEqualGUID(r, &IID_IUnknown) || IsEqualGUID(r, &IID_IDataObject)) {
        *o = s;
        return S_OK;
    }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE tdo_AddRef(IDataObject *s) { (void)s; return 2; }
static ULONG STDMETHODCALLTYPE tdo_Release(IDataObject *s) { (void)s; return 1; }
static HRESULT STDMETHODCALLTYPE tdo_GetData(IDataObject *s, FORMATETC *f,
                                             STGMEDIUM *m)
{
    TestDataObj *t = (TestDataObj *)s;
    size_t chars = 1;
    int i;
    HGLOBAL hg;
    DROPFILES *df;
    WCHAR *p;
    if (!f || f->cfFormat != CF_HDROP) return DV_E_FORMATETC;
    for (i = 0; i < t->count; i++) chars += wcslen(t->paths[i]) + 1;
    hg = GlobalAlloc(GHND, sizeof(DROPFILES) + chars * sizeof(WCHAR));
    if (!hg) return E_OUTOFMEMORY;
    df = (DROPFILES *)GlobalLock(hg);
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    p = (WCHAR *)(df + 1);
    for (i = 0; i < t->count; i++) {
        size_t n = wcslen(t->paths[i]) + 1;
        memcpy(p, t->paths[i], n * sizeof(WCHAR));
        p += n;
    }
    *p = 0;
    GlobalUnlock(hg);
    m->tymed = TYMED_HGLOBAL;
    m->hGlobal = hg;
    m->pUnkForRelease = NULL;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE tdo_GetDataHere(IDataObject *s, FORMATETC *f, STGMEDIUM *m) { (void)s;(void)f;(void)m; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE tdo_QueryGetData(IDataObject *s, FORMATETC *f) { (void)s; return (f && f->cfFormat == CF_HDROP) ? S_OK : DV_E_FORMATETC; }
static HRESULT STDMETHODCALLTYPE tdo_GetCanonical(IDataObject *s, FORMATETC *a, FORMATETC *b) { (void)s;(void)a;(void)b; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE tdo_SetData(IDataObject *s, FORMATETC *f, STGMEDIUM *m, BOOL r) { (void)s;(void)f;(void)m;(void)r; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE tdo_EnumFormatEtc(IDataObject *s, DWORD d, IEnumFORMATETC **e) { (void)s;(void)d;(void)e; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE tdo_DAdvise(IDataObject *s, FORMATETC *f, DWORD a, IAdviseSink *k, DWORD *c) { (void)s;(void)f;(void)a;(void)k;(void)c; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE tdo_DUnadvise(IDataObject *s, DWORD c) { (void)s;(void)c; return E_NOTIMPL; }
static HRESULT STDMETHODCALLTYPE tdo_EnumDAdvise(IDataObject *s, IEnumSTATDATA **e) { (void)s;(void)e; return E_NOTIMPL; }

static IDataObjectVtbl tdo_vtbl = {
    .QueryInterface = tdo_QI, .AddRef = tdo_AddRef, .Release = tdo_Release,
    .GetData = tdo_GetData, .GetDataHere = tdo_GetDataHere,
    .QueryGetData = tdo_QueryGetData, .GetCanonicalFormatEtc = tdo_GetCanonical,
    .SetData = tdo_SetData, .EnumFormatEtc = tdo_EnumFormatEtc,
    .DAdvise = tdo_DAdvise, .DUnadvise = tdo_DUnadvise, .EnumDAdvise = tdo_EnumDAdvise,
};

static DWORD WINAPI tray_worker_thread(LPVOID arg)
{
    int idx = (int)(intptr_t)arg;
    char j[128];
    snprintf(j, sizeof j, "{\"tooltip\":\"T%d\",\"menu\":[{\"id\":\"m%d\",\"title\":\"Item %d\"}]}",
             idx, idx, idx);
    bezel_tray_update(j);
    return 0;
}

static char *test_ipc_handler(const char *cmd, const char *payload, void *ctx)
{
    (void)ctx;
    (void)payload;
    if (!strcmp(cmd, "who")) return bezel__json_quote(bezel_ipc_window());
    if (!strcmp(cmd, "err_obj")) return bezel_ipc_error_json("{\"code\":\"expired\"}");
    if (!strcmp(cmd, "defer_me")) {
        uint64_t t = bezel_ipc_defer();
        char out[64];
        snprintf(out, sizeof out, "%llu", (unsigned long long)t);
        /* return value ignored when deferred */
        return bezel__strdup(out);
    }
    return bezel_ipc_error("unknown");
}

static int run_native_suite(void)
{
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    WNDCLASSEXW wc, mwc;
    HINSTANCE inst = GetModuleHandleW(NULL);
    const char *prob;
    char *s, *err;
    BezelWin *main_win, *child_win;
    int i;

    CHECK(SUCCEEDED(OleInitialize(NULL)), "OleInitialize");
    bz.main_tid = GetCurrentThreadId();
    InterlockedExchange(&bz.ended, 0);
    bezel__g.headless = 1;
    bezel__g.eval_window = bz_eval_window;
    bezel__g.send_data = bz_send_data;
    bezel__g.take_data = bz_take_data;

    /* 1. Embedded assets & page origin */
    static const char html[] = "<!doctype html><html><body style='background:#102030'>hi</body></html>";
    CHECK(bezel_register_asset("index.html", (const uint8_t *)html, sizeof html - 1, NULL) == 0, "register index.html");
    CHECK(bezel_register_asset("child.html", (const uint8_t *)html, sizeof html - 1, NULL) == 0, "register child.html");
    CHECK(bezel_register_asset("tray.png", TINY_PNG, sizeof TINY_PNG, "image/png") == 0, "register tray.png");
    CHECK(bezel_register_asset("../evil.txt", (const uint8_t *)"x", 1, NULL) == -1, "reject traversal asset");
    CHECK(bezel_set_page_origin("https://example.com") == -1, "reject http origin");
    CHECK(bezel_set_page_origin("tauri://localhost") == 0, "accept custom origin tauri://localhost");
    CHECK(bezel__origin_trusted("tauri://localhost/index.html"), "custom origin trusted");
    CHECK(!bezel__origin_trusted("bezel://app/index.html"), "old origin not trusted when custom set");
    CHECK(bezel_set_page_origin(NULL) == 0, "restore default origin");
    CHECK(bezel__origin_trusted("bezel://app/index.html"), "default origin trusted");
    bz.entry = bezel__strdup(bezel__set_entry(NULL));

    /* Page background detection */
    {
        unsigned char rgb[3] = { 0, 0, 0 };
        CHECK(bezel__page_background(bz.entry, 1, rgb) && rgb[0] == 0x10 && rgb[1] == 0x20 && rgb[2] == 0x30,
              "page background #102030");
    }

    /* Register window classes & message window */
    memset(&mwc, 0, sizeof mwc);
    mwc.cbSize = sizeof mwc;
    mwc.lpfnWndProc = bz_msg_wndproc;
    mwc.hInstance = inst;
    mwc.lpszClassName = BZ_MSG_CLASS;
    RegisterClassExW(&mwc);

    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = bz_wndproc;
    wc.hInstance = inst;
    wc.lpszClassName = BZ_WIN_CLASS;
    RegisterClassExW(&wc);

    bz.msg_hwnd = CreateWindowExW(0, BZ_MSG_CLASS, L"", 0, 0, 0, 0, 0,
                                  HWND_MESSAGE, NULL, inst, NULL);
    CHECK(bz.msg_hwnd != NULL, "message-only window created");
    bz.running = TRUE;
    bz.started = TRUE;
    bezel_set_window_handler(on_win_event, NULL);

    /* 2. Window options validation & main window creation */
    CHECK(bezel_set_window_options("{\"level\":99}") == -1, "reject level 99");
    CHECK(bezel_set_window_options("{\"vibrancy\":\"glass\"}") == -1, "reject unknown material");
    CHECK(bezel_set_window_options("{\"title\":\"MainTest\",\"x\":40,\"y\":60,\"theme\":\"dark\",\"fileDrops\":true}") == 0, "valid main options");
    cfg.headless = 1;
    cfg.width = 640;
    cfg.height = 480;
    prob = bz_create_window("main", &cfg, bz.main_options);
    CHECK(prob == NULL, "create main window");
    main_win = bz_win_by_label("main");
    CHECK(main_win && main_win->hwnd != NULL, "main HWND valid");

    /* 3. Window operations & state */
    s = bezel_window_call("main", "state", NULL);
    CHECK(s && strstr(s, "\"label\":\"main\"") && strstr(s, "\"title\":\"MainTest\"") && strstr(s, "\"theme\":\"dark\""), "initial main state");
    bezel_free(s);

    CHECK(bezel_window_set_title("Renamed") == 0, "setTitle");
    s = bezel_window_call("main", "state", NULL);
    CHECK(s && strstr(s, "\"title\":\"Renamed\""), "state reflects setTitle");
    bezel_free(s);

    err = bezel_window_call("main", "setSize", "{\"width\":700,\"height\":500}");
    CHECK(err == NULL, "setSize 700x500");
    CHECK(seen_event("main:resize:"), "resize event delivered");

    err = bezel_window_call("main", "setPosition", "{\"x\":100,\"y\":120}");
    CHECK(err == NULL, "setPosition 100,120");
    CHECK(seen_event("main:move:"), "move event delivered");

    err = bezel_window_call("main", "center", NULL);
    CHECK(err == NULL, "center");

    s = bezel_window_call("main", "monitors", NULL);
    CHECK(s && strstr(s, "\"primary\":true") && strstr(s, "\"workArea\":") && strstr(s, "\"scaleFactor\":"), "monitors JSON");
    bezel_free(s);

    CHECK(bezel_window_call("main", "maximize", NULL) == NULL, "maximize");
    s = bezel_window_call("main", "state", NULL);
    CHECK(s && strstr(s, "\"maximized\":true"), "maximized true");
    bezel_free(s);

    CHECK(bezel_window_call("main", "toggleMaximize", NULL) == NULL, "toggleMaximize");
    s = bezel_window_call("main", "state", NULL);
    CHECK(s && strstr(s, "\"maximized\":false"), "maximized false");
    bezel_free(s);

    CHECK(bezel_window_call("main", "minimize", NULL) == NULL, "minimize");
    CHECK(bezel_window_call("main", "setFullscreen", "{\"value\":true}") == NULL, "setFullscreen true");
    CHECK(bezel_window_call("main", "setAlwaysOnTop", "{\"value\":true}") == NULL, "setAlwaysOnTop true");
    s = bezel_window_call("main", "state", NULL);
    CHECK(s && strstr(s, "\"minimized\":true") && strstr(s, "\"fullscreen\":true") && strstr(s, "\"alwaysOnTop\":true"), "min/fs/aot true");
    bezel_free(s);

    CHECK(bezel_window_call("main", "unminimize", NULL) == NULL, "unminimize");
    CHECK(bezel_window_call("main", "setFullscreen", "{\"value\":false}") == NULL, "setFullscreen false");
    CHECK(bezel_window_call("main", "setAlwaysOnTop", "{\"value\":false}") == NULL, "setAlwaysOnTop false");
    CHECK(bezel_window_call("main", "hide", NULL) == NULL, "hide");
    s = bezel_window_call("main", "state", NULL);
    CHECK(s && strstr(s, "\"visible\":false"), "visible false");
    bezel_free(s);
    CHECK(bezel_window_call("main", "show", NULL) == NULL, "show");
    CHECK(bezel_window_call("main", "focus", NULL) == NULL, "focus");

    /* Theme switch + event */
    CHECK(bezel_window_call("main", "setTheme", "{\"value\":\"light\"}") == NULL, "setTheme light");
    CHECK(seen_event("main:theme:{\"theme\":\"light\"}"), "theme event light");
    CHECK(bezel_window_call("main", "setTheme", "{\"value\":\"dark\"}") == NULL, "setTheme dark");
    CHECK(seen_event("main:theme:{\"theme\":\"dark\"}"), "theme event dark");

    /* Vibrancy validation */
    CHECK(bezel_window_call("main", "setVibrancy", "{\"value\":\"sidebar\",\"state\":\"active\"}") == NULL, "setVibrancy sidebar");
    s = bezel_window_call("main", "state", NULL);
    CHECK(s && strstr(s, "\"vibrancy\":true") && strstr(s, "\"material\":\"sidebar\""), "state reports vibrancy material");
    bezel_free(s);
    err = bezel_window_call("main", "setVibrancy", "{\"value\":\"glass\"}");
    CHECK(err && err[0] == 1 && strstr(err + 1, "unknown window material"), "reject invalid material");
    bezel_free(err);
    CHECK(bezel_window_call("main", "setVibrancy", "{\"value\":false}") == NULL, "setVibrancy false");

    /* 4. Multi-window: open, list, close refusal, destroy */
    CHECK(bezel_window_call("display-1", "open", "{\"url\":\"child.html\",\"width\":400,\"height\":300,\"x\":10,\"y\":20,\"title\":\"d1\",\"fileDrops\":true,\"frameless\":true,\"transparent\":true}") == NULL, "open display-1");
    CHECK(bezel_window_call("stubborn", "open", "{\"url\":\"child.html\"}") == NULL, "open stubborn");
    err = bezel_window_call("display-1", "open", "{\"url\":\"child.html\"}");
    CHECK(err && err[0] == 1 && strstr(err + 1, "label is open"), "reject duplicate label");
    bezel_free(err);
    err = bezel_window_call("bad label", "open", "{\"url\":\"child.html\"}");
    CHECK(err && err[0] == 1 && strstr(err + 1, "bad window label"), "reject bad label");
    bezel_free(err);
    err = bezel_window_call("x", "open", "{\"url\":\"https://example.com/\"}");
    CHECK(err && err[0] == 1 && strstr(err + 1, "own pages"), "reject remote URL");
    bezel_free(err);

    s = bezel_window_call("main", "list", NULL);
    CHECK(s && !strcmp(s, "[\"main\",\"display-1\",\"stubborn\"]"), "list 3 windows");
    bezel_free(s);

    /* Close refused by native handler, then destroyed */
    CHECK(bezel_window_call("stubborn", "close", NULL) == NULL, "close stubborn");
    CHECK(bz_win_by_label("stubborn") != NULL, "stubborn stayed open (native refused)");
    CHECK(bezel_window_call("stubborn", "destroy", NULL) == NULL, "destroy stubborn");
    CHECK(bz_win_by_label("stubborn") == NULL, "stubborn destroyed");
    CHECK(seen_event("stubborn:closed:"), "stubborn closed event");

    /* 5. File drops via real OLE IDropTarget with paths & logical coords */
    child_win = bz_win_by_label("display-1");
    CHECK(child_win && child_win->drop_target != NULL, "display-1 has IDropTarget");
    if (child_win && child_win->drop_target) {
        static const WCHAR *const drop_paths[] = { L"C:\\temp\\a b.txt", L"C:\\temp\\caf\x00e9.png" };
        TestDataObj tdo = { { &tdo_vtbl }, 1, drop_paths, 2 };
        DWORD eff = DROPEFFECT_NONE;
        POINT cl = { 30, 40 };
        POINTL pt;
        ClientToScreen(child_win->hwnd, &cl);
        pt.x = cl.x; pt.y = cl.y;
        CHECK(SUCCEEDED(bz_drop_DragEnter(&child_win->drop_target->iface, &tdo.iface, 0, pt, &eff)) && eff == DROPEFFECT_COPY, "IDropTarget DragEnter");
        cl.x = 45; cl.y = 55; ClientToScreen(child_win->hwnd, &cl);
        pt.x = cl.x; pt.y = cl.y;
        CHECK(SUCCEEDED(bz_drop_DragOver(&child_win->drop_target->iface, 0, pt, &eff)) && eff == DROPEFFECT_COPY, "IDropTarget DragOver");
        CHECK(SUCCEEDED(bz_drop_DragLeave(&child_win->drop_target->iface)), "IDropTarget DragLeave");
        cl.x = 30; cl.y = 40; ClientToScreen(child_win->hwnd, &cl);
        pt.x = cl.x; pt.y = cl.y;
        CHECK(SUCCEEDED(bz_drop_Drop(&child_win->drop_target->iface, &tdo.iface, 0, pt, &eff)) && eff == DROPEFFECT_COPY, "IDropTarget Drop");
        CHECK(seen_event("display-1:drag-enter:"), "drag-enter event");
        CHECK(seen_event("display-1:drag-over:{\"x\":45.00,\"y\":55.00}"), "drag-over exact coords");
        CHECK(seen_event("display-1:drag-leave:{}"), "drag-leave event");
        CHECK(seen_event_contains("display-1:drop:") && seen_event_contains("a b.txt") && seen_event_contains("caf\xC3\xA9.png"),
              "drop paths (space + UTF-8) and coords");
    }

    /* 6. Menus & accelerators */
    CHECK(bezel_menu_add("File", "new", "New Item", "CmdOrCtrl+T") == 0, "menu add CmdOrCtrl+T");
    CHECK(bezel_menu_add("Window", "next", "Next", "Ctrl+Alt+N") == 0, "menu add Ctrl+Alt+N");
    CHECK(bezel_menu_add("Tools", "bad", "Bad", "Hyper+A") == -1, "reject invalid accelerator Hyper+A");
    CHECK(bezel_set_menu_options("{\"windowClose\":false,\"order\":[\"Window\",\"File\"]}") == 0, "valid menu options");
    CHECK(bezel_set_menu_options("{\"windowClose\":1}") == -1, "reject non-bool windowClose");
    CHECK(bezel_set_menu_options("{\"unknown\":true}") == -1, "reject unknown menu option");
    CHECK(bz.haccel != NULL, "accelerator table created");
    SendMessageW(main_win->hwnd, WM_COMMAND, (WPARAM)BZ_MENU_CMD_BASE, 0);
    CHECK(seen_event("main:menu:{\"id\":\"new\"}"), "WM_COMMAND fires menu event");

    /* 7. System Tray: icon from embedded PNG, nested menu, validation, threads */
    CHECK(bezel_tray_set("Bezel", "Tooltip") == 0, "tray_set");
    CHECK(bezel_tray_update("{\"icon\":\"tray.png\",\"template\":true,\"tooltip\":\"Rec\",\"menuOnLeftClick\":false,\"menu\":[{\"id\":\"open\",\"title\":\"Open\"},{\"separator\":true},{\"id\":\"off\",\"title\":\"Off\",\"enabled\":false},{\"title\":\"More\",\"items\":[{\"id\":\"sub\",\"title\":\"Sub\"}]}]}") == 0,
          "tray_update with embedded PNG icon & nested menu");
    CHECK(bz.tray_icon != NULL && bz.tray_cmd_count == 3, "tray HICON created from PNG & 3 menu cmds");
    CHECK(bezel_tray_update("[1]") == -1, "tray reject array");
    CHECK(bezel_tray_update("{\"menu\":[{\"title\":\"no id\"}]}") == -1, "tray reject missing id");
    CHECK(bezel_tray_update("{\"icon\":\"missing.png\"}") == -1, "tray reject missing icon");
    CHECK(bezel_tray_update("{\"colour\":1}") == -1, "tray reject unknown key");
    CHECK(bezel_tray_update("{\"menu\":[{\"id\":\"a\",\"title\":\"a\",\"accelerator\":\"Hyper+A\"}]}") == -1, "tray reject bad accel");
    {
        HANDLE threads[4];
        MSG m;
        for (i = 0; i < 4; i++)
            threads[i] = CreateThread(NULL, 0, tray_worker_thread, (LPVOID)(intptr_t)i, 0, NULL);
        /* Pump messages while worker threads call synchronous tray updates */
        for (i = 0; i < 4; i++) {
            while (WaitForSingleObject(threads[i], 10) == WAIT_TIMEOUT) {
                while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&m);
                    DispatchMessageW(&m);
                }
            }
            CloseHandle(threads[i]);
        }
        CHECK(bz.tray_active && bz.tray_cmd_count == 1, "concurrent tray updates from 4 threads");
    }
    CHECK(bezel_tray_update(NULL) == 0 && !bz.tray_active, "tray removed");

    /* 8. Clipboard UTF-8 round-trip */
    CHECK(bezel_clipboard_set("hello caf\xC3\xA9 \xE2\x80\x94 Bezel") == 0, "clipboard_set UTF-8");
    s = bezel_clipboard_get();
    CHECK(s && !strcmp(s, "hello caf\xC3\xA9 \xE2\x80\x94 Bezel"), "clipboard_get UTF-8 matches");
    bezel_free(s);

    /* 9. Opener URL validation (headless never spawns browser) */
    CHECK(bezel_open_url("https://example.com/x") == 0, "open https");
    CHECK(bezel_open_url("http://example.com") == 0, "open http");
    CHECK(bezel_open_url("mailto:a@example.com") == 0, "open mailto");
    CHECK(bezel_open_url("tel:+15551234567") == 0, "open tel");
    CHECK(bezel_open_url("file:///C:/Windows/win.ini") == -1, "reject file://");
    CHECK(bezel_open_url("javascript:alert(1)") == -1, "reject javascript:");
    CHECK(bezel_open_url("") == -1, "reject empty url");

    /* 10. Dialogs in headless mode never block */
    CHECK(bezel_dialog_open_file("Open", "txt") == NULL, "headless open_file returns NULL");
    CHECK(bezel_dialog_save_file("Save", "a.txt") == NULL, "headless save_file returns NULL");
    CHECK(bezel_dialog_open("{\"directory\":true,\"multiple\":true}") == NULL, "headless dialog_open returns NULL");
    CHECK(bezel_dialog_save("{\"defaultPath\":\"C:\\\\temp\"}") == NULL, "headless dialog_save returns NULL");

    /* 11. Resource path */
    {
        WCHAR exe_dir[MAX_PATH * 2], res_dir[MAX_PATH * 2], res_file[MAX_PATH * 2];
        FILE *rf;
        GetModuleFileNameW(NULL, exe_dir, ARRAYSIZE(exe_dir));
        PathRemoveFileSpecW(exe_dir);
        _snwprintf(res_dir, ARRAYSIZE(res_dir), L"%ls\\resources", exe_dir);
        CreateDirectoryW(res_dir, NULL);
        _snwprintf(res_file, ARRAYSIZE(res_file), L"%ls\\sample.txt", res_dir);
        rf = _wfopen(res_file, L"wb");
        if (rf) { fputs("ok", rf); fclose(rf); }
        s = bezel_resource_path("sample.txt");
        CHECK(s && strstr(s, "resources\\sample.txt"), "bezel_resource_path resolves resources/sample.txt");
        bezel_free(s);
        CHECK(bezel_resource_path("../secret.txt") == NULL, "bezel_resource_path rejects ..");
        CHECK(bezel_resource_path("C:\\Windows\\win.ini") == NULL, "bezel_resource_path rejects absolute path");
        CHECK(bezel_resource_path("nonexistent_file_xyz") == NULL, "bezel_resource_path returns NULL for missing");
        DeleteFileW(res_file);
        RemoveDirectoryW(res_dir);
    }

    /* 12. IPC dispatch, capabilities, per-window capabilities, deferred + bytes + blobs */
    bezel_set_ipc_handler(test_ipc_handler, NULL);
    bezel_set_capabilities(BEZEL_CAP_ALL);
    CHECK(bezel_set_window_capabilities("display-*", BEZEL_CAP_IPC | BEZEL_CAP_WINDOW_CONTROL) == 0, "per-window caps");
    {
        char *r = bezel__dispatch("{\"id\":1,\"cmd\":\"who\",\"payload\":null}");
        CHECK(r && strstr(r, "\"main\""), "IPC main who");
        bezel_free(r);

        bezel__g.from = "display-1";
        bezel__g.serial = child_win->serial;
        r = bezel__dispatch("{\"id\":2,\"cmd\":\"who\",\"payload\":null}");
        CHECK(r && strstr(r, "\"display-1\""), "IPC child who");
        bezel_free(r);

        r = bezel__dispatch("{\"id\":3,\"cmd\":\"bezel.clipboard.read\",\"payload\":null}");
        CHECK(r && strstr(r, "capability denied"), "child denied clipboard.read");
        bezel_free(r);

        r = bezel__dispatch("{\"id\":4,\"cmd\":\"err_obj\",\"payload\":null}");
        CHECK(r && strstr(r, ",2,{\"code\":\"expired\"}"), "IPC error JSON value");
        bezel_free(r);

        r = bezel__dispatch("{\"id\":5,\"cmd\":\"defer_me\",\"payload\":null}");
        CHECK(r == NULL, "deferred IPC returns NULL immediately");

        /* Blob store & take_data fallback */
        {
            BezelBlob *b = (BezelBlob *)calloc(1, sizeof *b);
            strcpy(b->token, "tok123");
            b->serial = child_win->serial;
            b->data = (uint8_t *)bezel__strdup("{\"k\":7}");
            b->len = 7;
            b->is_bytes = 0;
            b->next = bz.blobs;
            bz.blobs = b;
            /* Wrong window cannot take it */
            r = bz_take_data(main_win->serial, "\"bezel://app/__bezel/tok123\"");
            CHECK(r && r[0] == 1, "wrong window cannot take blob");
            bezel_free(r);
            /* Owning window takes it once */
            r = bz_take_data(child_win->serial, "\"bezel://app/__bezel/tok123\"");
            CHECK(r && !strcmp(r, "{\"k\":7}"), "owning window takes blob");
            bezel_free(r);
            /* Second take fails */
            r = bz_take_data(child_win->serial, "\"bezel://app/__bezel/tok123\"");
            CHECK(r && r[0] == 1, "blob is one-shot");
            bezel_free(r);
        }
        bezel__g.from = NULL;
        bezel__g.serial = 0;
    }

    /* 13. App hide/activate/dock_icon/media_permissions */
    CHECK(bezel_app_hide() == 0, "app_hide");
    CHECK(bezel_app_activate() == 0, "app_activate");
    CHECK(bezel_set_dock_icon(0) == 0 && bz.no_dock, "set_dock_icon(0)");
    CHECK(bezel_set_dock_icon(1) == 0 && !bz.no_dock, "set_dock_icon(1)");
    CHECK(bezel_set_media_permissions(BEZEL_MEDIA_MICROPHONE) == 0 && bz.media_mask == BEZEL_MEDIA_MICROPHONE, "media permissions");

    /* 14. Clean shutdown & verify post-end sync call fails instead of hanging */
    CHECK(bezel_window_call("display-1", "destroy", NULL) == NULL, "destroy display-1");
    InterlockedExchange(&bz.ended, 1);
    bz.running = FALSE;
    bz_destroy_win(main_win);
    DestroyWindow(bz.msg_hwnd);
    bz.msg_hwnd = NULL;
    UnregisterClassW(BZ_WIN_CLASS, inst);
    UnregisterClassW(BZ_MSG_CLASS, inst);
    OleUninitialize();

    printf("PASS native Win32 suite: %d checks passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}

/* Single-instance server mode (--si-server <id> <out_file>) */
static FILE *g_si_out = NULL;
static int on_si_event(const char *label, const char *event, const char *json, void *ctx)
{
    (void)label; (void)ctx;
    if (!strcmp(event, "second-instance") && g_si_out) {
        fprintf(g_si_out, "%s\n", json ? json : "");
        fflush(g_si_out);
        bezel_quit(0);
    }
    return 0;
}

static int run_si_server(const char *id, const char *out_path, const char *ready_path)
{
    WNDCLASSEXW mwc;
    HINSTANCE inst = GetModuleHandleW(NULL);
    MSG msg;
    FILE *rf;
    int first = bezel_single_instance(id, 0, NULL);
    if (first != 1) {
        fprintf(stderr, "si-server: expected 1, got %d\n", first);
        return 1;
    }
    g_si_out = fopen(out_path, "wb");
    memset(&mwc, 0, sizeof mwc);
    mwc.cbSize = sizeof mwc;
    mwc.lpfnWndProc = bz_msg_wndproc;
    mwc.hInstance = inst;
    mwc.lpszClassName = BZ_MSG_CLASS;
    RegisterClassExW(&mwc);
    bz.main_tid = GetCurrentThreadId();
    InterlockedExchange(&bz.ended, 0);
    bz.msg_hwnd = CreateWindowExW(0, BZ_MSG_CLASS, L"", 0, 0, 0, 0, 0,
                                  HWND_MESSAGE, NULL, inst, NULL);
    bezel_set_window_handler(on_si_event, NULL);
    SetTimer(bz.msg_hwnd, BZ_TIMER_DEADLINE, 30000, NULL);
    rf = fopen(ready_path, "wb");
    if (rf) { fputs("ready", rf); fclose(rf); }
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_si_out) fclose(g_si_out);
    DestroyWindow(bz.msg_hwnd);
    bz.msg_hwnd = NULL;
    bz_stop_single_instance();
    return 0;
}

static int run_si_two_proc(void)
{
    const char *id = "com.bezel.si.test";
    WNDCLASSEXW mwc;
    HINSTANCE inst = GetModuleHandleW(NULL);
    WCHAR exe[MAX_PATH * 2], cmd[MAX_PATH * 4];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    MSG msg;
    DWORD child_rc = 99;
    char received[1024] = { 0 };
    FILE *tmp;
    WCHAR out_path[MAX_PATH * 2];

    if (bezel_single_instance(id, 0, NULL) != 1) {
        fprintf(stderr, "si-test: parent expected 1\n");
        return 1;
    }
    GetTempPathW(ARRAYSIZE(out_path), out_path);
    lstrcatW(out_path, L"bezel_si_out.json");
    g_si_out = _wfopen(out_path, L"wb");

    memset(&mwc, 0, sizeof mwc);
    mwc.cbSize = sizeof mwc;
    mwc.lpfnWndProc = bz_msg_wndproc;
    mwc.hInstance = inst;
    mwc.lpszClassName = BZ_MSG_CLASS;
    RegisterClassExW(&mwc);
    bz.main_tid = GetCurrentThreadId();
    InterlockedExchange(&bz.ended, 0);
    bz.msg_hwnd = CreateWindowExW(0, BZ_MSG_CLASS, L"", 0, 0, 0, 0, 0,
                                  HWND_MESSAGE, NULL, inst, NULL);
    bezel_set_window_handler(on_si_event, NULL);
    SetTimer(bz.msg_hwnd, BZ_TIMER_DEADLINE, 15000, NULL);

    GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
    _snwprintf(cmd, ARRAYSIZE(cmd),
               L"\"%ls\" --si-client com.bezel.si.test --open \"hello world.txt\"",
               exe);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    memset(&pi, 0, sizeof pi);
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        fprintf(stderr, "si-test: CreateProcessW failed (%lu)\n", (unsigned long)GetLastError());
        bz_stop_single_instance();
        return 1;
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    WaitForSingleObject(pi.hProcess, 5000);
    GetExitCodeProcess(pi.hProcess, &child_rc);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (g_si_out) { fclose(g_si_out); g_si_out = NULL; }
    DestroyWindow(bz.msg_hwnd);
    bz.msg_hwnd = NULL;
    bz_stop_single_instance();

    tmp = _wfopen(out_path, L"rb");
    if (tmp) {
        size_t n = fread(received, 1, sizeof received - 1, tmp);
        received[n] = 0;
        fclose(tmp);
    }
    DeleteFileW(out_path);
    if (child_rc != 0 || !strstr(received, "hello world.txt") || !strstr(received, "\"cwd\":")) {
        fprintf(stderr, "si-test failed: child_rc=%lu received=%s\n",
                (unsigned long)child_rc, received);
        return 1;
    }
    printf("PASS single-instance Named Pipe handoff: %s", received);
    return 0;
}

static int run_si_client(const char *id, int argc, char **argv)
{
    int first = bezel_single_instance(id, argc, (const char *const *)argv);
    if (first != 0) {
        fprintf(stderr, "si-client: expected 0, got %d\n", first);
        return 1;
    }
    return 0;
}

static int run_wv2_loader_test(void)
{
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.headless = 1;
    bezel_set_page_origin("tauri://localhost");
    bezel_run(&cfg, NULL, NULL, NULL, 3000);
    return 0;
}

static int run_restart_test(const char *marker_path)
{
    FILE *f;
    WCHAR flag[16];
    if (GetEnvironmentVariableW(L"BEZEL_RESTART_CHILD", flag, ARRAYSIZE(flag))) {
        f = fopen(marker_path, "wb");
        if (f) { fputs("restarted-ok\n", f); fclose(f); }
        return 0;
    }
    SetEnvironmentVariableW(L"BEZEL_RESTART_CHILD", L"1");
    bezel__g.headless = 1;
    bz_relaunch();
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "--si-test"))
        return run_si_two_proc();
    if (argc >= 4 && !strcmp(argv[1], "--si-server"))
        return run_si_server(argv[2], argv[3], argc >= 5 ? argv[4] : "si.ready");
    if (argc >= 3 && !strcmp(argv[1], "--si-client"))
        return run_si_client(argv[2], argc - 3, argv + 3);
    if (argc >= 2 && !strcmp(argv[1], "--wv2-loader"))
        return run_wv2_loader_test();
    if (argc >= 3 && !strcmp(argv[1], "--restart-test"))
        return run_restart_test(argv[2]);
    if (argc >= 4 && !strcmp(argv[1], "--hold")) { /* a file in use, as a program that runs */
        HANDLE f = CreateFileA(argv[2], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (f == INVALID_HANDLE_VALUE) return 1;
        Sleep((DWORD)atoi(argv[3]) * 1000);
        CloseHandle(f);
        return 0;
    }
    return run_native_suite();
}
