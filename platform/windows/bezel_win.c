/* SPDX-License-Identifier: Apache-2.0
 *
 * bezel_win.c - Bezel platform layer for Windows 10/11 x86_64 (Win32 + WebView2, C11).
 *
 * Build:  x86_64-w64-mingw32-gcc -std=c11 -O2 -Wall -Wextra -Iplatform
 *            -c platform/windows/bezel_win.c
 * Link:   -luser32 -lgdi32 -lshell32 -lshlwapi -lcomdlg32 -lole32 -loleaut32
 *         -luuid -ldwmapi -ladvapi32 -lbcrypt -lversion
 *
 * Locates the installed Evergreen WebView2 Runtime (110 or later) directly via
 * the Windows registry and loads EmbeddedBrowserWebView.dll at runtime, so no
 * WebView2Loader.dll needs to be shipped (if WebView2Loader.dll is placed next
 * to the executable it is used instead). Custom page origins (bezel://app or
 * e.g. tauri://localhost) are registered via ICoreWebView2EnvironmentOptions4.
 *
 * Platform limits: `vibrancy` requests Win11 Mica/Acrylic where available and
 * tracks state; `trafficLights` / `trafficLightPosition` are macOS-only and
 * ignored; WebView2 callbacks are non-reentrant so IPC messages are re-posted
 * to the plain Win32 message loop.
 */
#define COBJMACROS
#define CINTERFACE
#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define _CRT_SECURE_NO_WARNINGS

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <objbase.h>
#include <ole2.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>

#include "webview2_shim.h"

#define BEZEL_PLATFORM_IMPLEMENTATION
#include "bezel_platform.h"

/* Oldest runtime that supports custom scheme registration. */
#define BZ_MIN_RUNTIME L"110.0.1587.40"
#define BZ_WV2_URL "https://developer.microsoft.com/en-us/microsoft-edge/webview2/"
#define BZ_WV2_URL_W L"https://developer.microsoft.com/en-us/microsoft-edge/webview2/"

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#define BZ_DWMWA_USE_IMMERSIVE_DARK_MODE_OLD 19
#define BZ_DWMWA_SYSTEMBACKDROP_TYPE 38

#define BZ_MAX_WINDOWS 24
#define BZ_MAX_MENU_ITEMS 128
#define BZ_MAX_TRAY_ITEMS 128
#define BZ_MENU_CMD_BASE 40000
#define BZ_TRAY_CMD_BASE 50000
#define BZ_TRAY_CMD_SHOW 49998
#define BZ_TRAY_CMD_QUIT 49999

#define BZ_WM_CALL       (WM_APP + 1)  /* wParam: BezelMainFn, lParam: void* */
#define BZ_WM_SYNC       (WM_APP + 2)  /* lParam: BezelSyncCall* */
#define BZ_WM_QUIT       (WM_APP + 3)  /* wParam: exit code */
#define BZ_WM_TRAY       (WM_APP + 4)  /* tray notify callback */
#define BZ_WM_IPC        (WM_APP + 5)  /* wParam: serial, lParam: char* msg */
#define BZ_WM_INSTANCE   (WM_APP + 6)  /* lParam: char* json */
#define BZ_TIMER_DEADLINE 1

#define BZ_NO_BYTES "this page cannot get raw bytes (check its Content-Security-Policy)"
#define BZ_GONE     "the result could not be fetched"

/* IIDs declared cleanly in C so no external COM UUID library mismatch occurs. */
static const GUID BZ_IID_ICoreWebView2EnvironmentOptions = {
    0x2fde08a8, 0x1e9a, 0x4766,
    { 0x8c, 0x05, 0x95, 0xa9, 0xce, 0xb9, 0xd1, 0xc5 }
};
static const GUID BZ_IID_ICoreWebView2EnvironmentOptions4 = {
    0xac52d13f, 0x0d38, 0x475a,
    { 0x9d, 0xca, 0x87, 0x65, 0x80, 0xd6, 0x79, 0x3e }
};
static const GUID BZ_IID_ICoreWebView2CustomSchemeRegistration = {
    0xd60ac92c, 0x37a6, 0x4b26,
    { 0xa3, 0x9e, 0x95, 0xcf, 0xe5, 0x90, 0x47, 0xbb }
};
static const GUID BZ_IID_ICoreWebView2Controller2 = {
    0xc979903e, 0xd4ca, 0x4228,
    { 0x92, 0xeb, 0x47, 0xee, 0x3f, 0xa9, 0x6e, 0xab }
};
static const GUID BZ_IID_ICoreWebView2Controller4 = {
    0x97d418d5, 0xa426, 0x4e49,
    { 0xa1, 0x51, 0xe1, 0xa1, 0x0f, 0x32, 0x7d, 0x9e }
};
static const GUID BZ_IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler = {
    0x4e8a3389, 0xc9d8, 0x4bd2,
    { 0xb6, 0xb5, 0x12, 0x4f, 0xee, 0x6c, 0xc1, 0x4d }
};
static const GUID BZ_IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler = {
    0x6c4819f3, 0xc9b7, 0x4260,
    { 0x81, 0x27, 0xc9, 0xf5, 0xbd, 0xe7, 0xf6, 0x8c }
};
static const GUID BZ_IID_ICoreWebView2WebMessageReceivedEventHandler = {
    0x57213f19, 0x00e6, 0x49fa,
    { 0x8e, 0x07, 0x89, 0x8e, 0xa0, 0x1e, 0xcb, 0xd2 }
};
static const GUID BZ_IID_ICoreWebView2WebResourceRequestedEventHandler = {
    0xab00b74c, 0x15f1, 0x4646,
    { 0x80, 0xe8, 0xe7, 0x63, 0x41, 0xd2, 0x5d, 0x71 }
};
static const GUID BZ_IID_ICoreWebView2NavigationStartingEventHandler = {
    0x9adbe429, 0xf36d, 0x432b,
    { 0x9d, 0xdc, 0xf8, 0x88, 0x1f, 0xbd, 0x76, 0xe3 }
};
static const GUID BZ_IID_ICoreWebView2NavigationCompletedEventHandler = {
    0xd33a35bf, 0x1c49, 0x4f98,
    { 0x93, 0xab, 0x00, 0x6e, 0x05, 0x33, 0xfe, 0x1c }
};
static const GUID BZ_IID_ICoreWebView2NewWindowRequestedEventHandler = {
    0xd4c185fe, 0xc81c, 0x4989,
    { 0x97, 0xaf, 0x2d, 0x3f, 0xa7, 0xab, 0x56, 0x51 }
};
static const GUID BZ_IID_ICoreWebView2ExecuteScriptCompletedHandler = {
    0x49511172, 0xcc67, 0x4bca,
    { 0x99, 0x23, 0x13, 0x71, 0x12, 0xf4, 0xc4, 0xcc }
};
static const GUID BZ_IID_ICoreWebView2CapturePreviewCompletedHandler = {
    0x697e05e9, 0x3d8f, 0x45fa,
    { 0x96, 0xf4, 0x8f, 0xfe, 0x1e, 0xde, 0xda, 0xf5 }
};
static const GUID BZ_IID_ICoreWebView2ProcessFailedEventHandler = {
    0x79e0aea4, 0x990b, 0x42d9,
    { 0xaa, 0x1d, 0x0f, 0xcc, 0x2e, 0x5b, 0xc7, 0xf1 }
};
static const GUID BZ_IID_ICoreWebView2ScriptDialogOpeningEventHandler = {
    0xef381bf9, 0xafa8, 0x4e37,
    { 0x91, 0xc4, 0x8a, 0xc4, 0x85, 0x24, 0xbd, 0xfb }
};
static const GUID BZ_IID_ICoreWebView2PermissionRequestedEventHandler = {
    0x15e1c6a3, 0xc72a, 0x4df3,
    { 0x91, 0xd7, 0xd0, 0x97, 0xfb, 0xec, 0x6b, 0xfd }
};

static const GUID BZ_IID_ICoreWebView2AcceleratorKeyPressedEventHandler = {
    0xb29c7e28, 0xfa79, 0x41a8,
    { 0x8e, 0x44, 0x65, 0x81, 0x1c, 0x76, 0xdc, 0xb2 }
};
static const GUID BZ_IID_ICoreWebView2Settings3 = {
    0xfdb5ab74, 0xaf33, 0x4854,
    { 0x84, 0xf0, 0x0a, 0x63, 0x1d, 0xeb, 0x5e, 0xba }
};

/* ---- Types ------------------------------------------------------------- */

typedef void (*BezelMainFn)(void *arg);

typedef struct BezelSyncCall {
    BezelMainFn fn;
    void *arg;
    HANDLE done;
} BezelSyncCall;

typedef struct BezelBlob {
    char token[33];
    uint32_t serial;
    uint8_t *data;
    size_t len;
    int is_bytes;
    struct BezelBlob *next;
} BezelBlob;

typedef struct BezelMenuSpec {
    char menu[64];
    char id[128];
    char title[128];
    WORD vk;
    BYTE fvirt;
    WORD cmd_id;
} BezelMenuSpec;

typedef struct BezelTrayMenuEntry {
    char id[128];
    WORD cmd_id;
} BezelTrayMenuEntry;

typedef struct BezelDropTarget {
    IDropTarget iface;
    LONG ref;
    uint32_t serial;
    BOOL has_files;
} BezelDropTarget;

typedef struct BezelWin {
    BOOL active;
    uint32_t serial;
    char label[64];
    HWND hwnd;
    ICoreWebView2Controller *controller;
    ICoreWebView2 *view;
    BOOL controller_creating;
    char *url;
    char *options_json;
    int dpi;
    int min_w;
    int min_h;
    BOOL resizable;
    BOOL frameless;
    BOOL borderless;
    BOOL transparent;
    BOOL overlay;
    BOOL vibrancy;
    char material[48];
    char material_state[24];
    BOOL visible;
    BOOL focused;
    BOOL minimized;
    BOOL maximized;
    BOOL fullscreen;
    BOOL always_on_top;
    int level;
    BOOL close_guard;
    BOOL file_drops;
    BOOL skip_taskbar;
    BOOL no_fetch;
    int theme_override; /* 0 = system, 1 = light, 2 = dark */
    int current_theme;  /* 1 = light, 2 = dark */
    RECT restore_rect;
    DWORD restore_style;
    DWORD restore_ex_style;
    BOOL loaded;
    BOOL revealed;
    BOOL has_backdrop;
    COLORREF backdrop_color;
    HBRUSH backdrop_brush;
    int reload_count;
    ULONGLONG reload_window_start;
    BezelDropTarget *drop_target;
    HWND drop_child_hwnd;
    BOOL closing_now;
} BezelWin;

static struct {
    DWORD main_tid;
    HWND msg_hwnd;
    ICoreWebView2Environment *env;
    HMODULE wv2_mod;
    BezelWindowConfig cfg;
    char *main_options;
    char *browser_args;
    char *entry;
    char *eval_js;
    char *shot_path;
    WCHAR mirror_dir[MAX_PATH * 2];
    int auto_exit_ms;
    BOOL running;
    volatile LONG ended;
    BOOL started;
    BOOL has_tasks;
    BOOL tasks_pending;
    BOOL failed;
    BOOL stopping;
    BOOL restart;
    BOOL no_dock;
    int exit_code;
    int eval_stage;
    uint32_t next_serial;
    BezelWin wins[BZ_MAX_WINDOWS];
    BezelBlob *blobs;
    BezelWindowHandler window_handler;
    void *window_ctx;
    uint32_t media_mask;
    /* Screenshot */
    IStream *capture_stream;
    int capture_state;
    BOOL capture_busy;
    BOOL capture_task;
    /* Application menu */
    BezelMenuSpec menu_items[BZ_MAX_MENU_ITEMS];
    int menu_count;
    char *menu_options;
    HMENU menubar;
    HACCEL haccel;
    /* Tray */
    BOOL tray_active;
    BOOL tray_shown;
    BOOL tray_menu_on_left;
    BOOL tray_has_custom_menu;
    WCHAR tray_tip[128];
    HICON tray_icon;
    BOOL tray_icon_owned;
    char *tray_menu_json;
    HMENU tray_hmenu;
    BezelTrayMenuEntry tray_cmds[BZ_MAX_TRAY_ITEMS];
    int tray_cmd_count;
    /* Single instance */
    HANDLE si_mutex;
    HANDLE si_thread;
    HANDLE si_stop; /* event */
    PSECURITY_DESCRIPTOR si_sd;
    WCHAR si_pipe_name[256];
    char *si_pending_json;
    /* Plugin shutdown & ephemeral profile hooks */
    void (*shutdown_hook)(void *);
    void *shutdown_ctx;
    WCHAR ephemeral_user_data_dir[MAX_PATH * 2];
} bz = { .tray_menu_on_left = TRUE };

static const WCHAR BZ_WIN_CLASS[] = L"BezelWindow";
static const WCHAR BZ_MSG_CLASS[] = L"BezelMessageWindow";

/* Forward declarations */
static void bz_run_screenshot(void);
static void bz_request_stop(int code);
static void bz_shutdown(int code);
static void bz_create_controller(BezelWin *w);
static void bz_rebuild_menus(void);
static void bz_tray_apply(void);
static void bz_tray_remove(void);
static void bz_destroy_win(BezelWin *w);
static void bz_drop_blobs(uint32_t serial);
static int bz_win_event(BezelWin *w, const char *event, const char *json);
static void bz_stop_single_instance(void);
static BOOL bz_is_system_dark(void);
static void bz_apply_theme(BezelWin *w, BOOL notify);
static void bz_hook_drop_target(BezelWin *w);

/* ---- UTF-8 / UTF-16 & Random helpers ----------------------------------- */

static WCHAR *bz_wide(const char *s)
{
    int n;
    WCHAR *w;
    if (!s) return NULL;
    n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    w = (WCHAR *)malloc((size_t)n * sizeof *w);
    if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static char *bz_utf8(const WCHAR *w)
{
    int n;
    char *s;
    if (!w) return NULL;
    n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    s = (char *)malloc((size_t)n);
    if (s) WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}

static LPWSTR bz_co_dup(const WCHAR *s)
{
    size_t bytes = ((size_t)lstrlenW(s) + 1) * sizeof(WCHAR);
    LPWSTR copy = (LPWSTR)CoTaskMemAlloc(bytes);
    if (copy) memcpy(copy, s, bytes);
    return copy;
}

static void bz_random_hex(char out[33])
{
    static const char hex[] = "0123456789abcdef";
    uint8_t raw[16];
    int i;
    if (!BCRYPT_SUCCESS(BCryptGenRandom(NULL, raw, sizeof raw,
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        /* Fallback should never happen on Vista+, mix ticks & pid */
        ULONGLONG t = GetTickCount64();
        DWORD p = GetCurrentProcessId();
        for (i = 0; i < 16; i++)
            raw[i] = (uint8_t)((t >> ((i & 7) * 8)) ^ (p >> ((i & 3) * 8)) ^ (i * 37));
    }
    for (i = 0; i < 16; i++) {
        out[i * 2] = hex[raw[i] >> 4];
        out[i * 2 + 1] = hex[raw[i] & 0xF];
    }
    out[32] = 0;
}

static void bz_rm_rf_w(const WCHAR *dir)
{
    WCHAR pattern[MAX_PATH * 2], child[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    if (!dir || !*dir) return;
    _snwprintf(pattern, ARRAYSIZE(pattern), L"%ls\\*", dir);
    pattern[ARRAYSIZE(pattern) - 1] = 0;
    h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!lstrcmpW(fd.cFileName, L".") || !lstrcmpW(fd.cFileName, L".."))
                continue;
            _snwprintf(child, ARRAYSIZE(child), L"%ls\\%ls", dir, fd.cFileName);
            child[ARRAYSIZE(child) - 1] = 0;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                bz_rm_rf_w(child);
            else
                DeleteFileW(child);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir);
}

/* ---- JSON helpers (on top of bezel_platform.h) ------------------------- */

static BOOL bz_json_has(const char *obj, const char *key)
{
    return obj && bezel__json_field(obj, key, NULL) != NULL;
}

static BOOL bz_json_is_null(const char *obj, const char *key)
{
    const char *v = obj ? bezel__json_field(obj, key, NULL) : NULL;
    return v && !strncmp(v, "null", 4);
}

static BOOL bz_json_bool(const char *obj, const char *key, BOOL fallback)
{
    const char *v = obj ? bezel__json_field(obj, key, NULL) : NULL;
    if (!v) return fallback;
    if (!strncmp(v, "true", 4)) return TRUE;
    if (!strncmp(v, "false", 5)) return FALSE;
    return fallback;
}

static BOOL bz_json_num(const char *obj, const char *key, double *out)
{
    const char *v = obj ? bezel__json_field(obj, key, NULL) : NULL;
    char *end = NULL;
    double d;
    if (!v || (*v != '-' && (*v < '0' || *v > '9'))) return FALSE;
    d = strtod(v, &end);
    if (end == v) return FALSE;
    if (out) *out = d;
    return TRUE;
}

static char *bz_json_raw(const char *obj, const char *key)
{
    const char *end = NULL;
    const char *v = obj ? bezel__json_field(obj, key, &end) : NULL;
    char *copy;
    size_t n;
    if (!v || !end) return NULL;
    n = (size_t)(end - v);
    copy = (char *)malloc(n + 1);
    if (!copy) return NULL;
    memcpy(copy, v, n);
    copy[n] = 0;
    return copy;
}

/* Iterates keys of a JSON object; returns pointer after '}' or NULL on bad JSON.
 * Calls cb(key, val, val_end, ctx); stop early if cb returns nonzero. */
typedef int (*BezelJsonObjCb)(const char *key, const char *val,
                              const char *val_end, void *ctx);

static int bz_json_for_obj(const char *obj, BezelJsonObjCb cb, void *ctx)
{
    const char *p = bezel__json_ws(obj);
    if (!p || *p != '{') return -1;
    p = bezel__json_ws(p + 1);
    if (*p == '}') return 0;
    for (;;) {
        char *key;
        const char *val, *end;
        int rc;
        if (*p != '"') return -1;
        key = bezel__json_decode_string(p);
        p = bezel__json_skip_string(p);
        if (!key || !p) { free(key); return -1; }
        p = bezel__json_ws(p);
        if (*p != ':') { free(key); return -1; }
        val = bezel__json_ws(p + 1);
        end = bezel__json_skip_value(val, 0);
        if (!end) { free(key); return -1; }
        rc = cb(key, val, end, ctx);
        free(key);
        if (rc) return rc;
        p = bezel__json_ws(end);
        if (*p == '}') return 0;
        if (*p != ',') return -1;
        p = bezel__json_ws(p + 1);
    }
}

typedef int (*BezelJsonArrCb)(const char *val, const char *val_end, int idx,
                              void *ctx);

static int bz_json_for_arr(const char *arr, BezelJsonArrCb cb, void *ctx)
{
    const char *p = bezel__json_ws(arr);
    int idx = 0;
    if (!p || *p != '[') return -1;
    p = bezel__json_ws(p + 1);
    if (*p == ']') return 0;
    for (;;) {
        const char *val = p;
        const char *end = bezel__json_skip_value(val, 0);
        int rc;
        if (!end) return -1;
        rc = cb(val, end, idx++, ctx);
        if (rc) return rc;
        p = bezel__json_ws(end);
        if (*p == ']') return 0;
        if (*p != ',') return -1;
        p = bezel__json_ws(p + 1);
    }
}

/* ---- Thread marshalling ------------------------------------------------ */

static BOOL bz_on_main_thread(void)
{
    return bz.main_tid != 0 && GetCurrentThreadId() == bz.main_tid;
}

static BOOL bz_post_main(BezelMainFn fn, void *arg)
{
    if (!bz.msg_hwnd || InterlockedCompareExchange(&bz.ended, 0, 0))
        return FALSE;
    return PostMessageW(bz.msg_hwnd, BZ_WM_CALL, (WPARAM)fn, (LPARAM)arg) != 0;
}

static BOOL bz_call_main_sync(BezelMainFn fn, void *arg)
{
    BezelSyncCall call;
    if (bz_on_main_thread()) {
        fn(arg);
        return TRUE;
    }
    if (!bz.msg_hwnd || InterlockedCompareExchange(&bz.ended, 0, 0))
        return FALSE;
    call.fn = fn;
    call.arg = arg;
    call.done = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!call.done) return FALSE;
    if (!PostMessageW(bz.msg_hwnd, BZ_WM_SYNC, 0, (LPARAM)&call)) {
        CloseHandle(call.done);
        return FALSE;
    }
    /* Wait while checking bz.ended so we never hang after shutdown. */
    while (WaitForSingleObject(call.done, 50) == WAIT_TIMEOUT) {
        if (InterlockedCompareExchange(&bz.ended, 0, 0)) {
            CloseHandle(call.done);
            return FALSE;
        }
    }
    CloseHandle(call.done);
    return TRUE;
}

/* ---- Window lookup ----------------------------------------------------- */

static BezelWin *bz_win_by_serial(uint32_t serial)
{
    int i;
    if (!serial) return NULL;
    for (i = 0; i < BZ_MAX_WINDOWS; i++)
        if (bz.wins[i].active && bz.wins[i].serial == serial)
            return &bz.wins[i];
    return NULL;
}

static BezelWin *bz_win_by_label(const char *label)
{
    int i;
    if (!label || !*label) label = "main";
    for (i = 0; i < BZ_MAX_WINDOWS; i++)
        if (bz.wins[i].active && !strcmp(bz.wins[i].label, label))
            return &bz.wins[i];
    return NULL;
}

static BezelWin *bz_win_alloc(const char *label)
{
    int i;
    for (i = 0; i < BZ_MAX_WINDOWS; i++) {
        if (!bz.wins[i].active) {
            BezelWin *w = &bz.wins[i];
            memset(w, 0, sizeof *w);
            w->active = TRUE;
            w->serial = ++bz.next_serial;
            snprintf(w->label, sizeof w->label, "%s", label);
            w->dpi = 96;
            w->resizable = TRUE;
            return w;
        }
    }
    return NULL;
}

static void bz_exec_win(BezelWin *w, const char *js)
{
    WCHAR *wide;
    if (!w || !w->view || !js) return;
    wide = bz_wide(js);
    if (wide) {
        ICoreWebView2_ExecuteScript(w->view, wide, NULL);
        free(wide);
    }
}

/* ---- DPI, Monitor & DWM Dark Title Bar --------------------------------- */

static int bz_dpi_for_hwnd(HWND hwnd)
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 && hwnd) {
        typedef UINT(WINAPI *GetDpiFn)(HWND);
        GetDpiFn fn = (GetDpiFn)(void (*)(void))GetProcAddress(
            user32, "GetDpiForWindow");
        if (fn) {
            UINT d = fn(hwnd);
            if (d >= 48 && d <= 960) return (int)d;
        }
    }
    {
        HDC dc = GetDC(NULL);
        int dpi = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
        if (dc) ReleaseDC(NULL, dc);
        return dpi > 0 ? dpi : 96;
    }
}

static int bz_dpi_for_monitor(HMONITOR hmon)
{
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    int dpi = 0;
    if (shcore) {
        typedef HRESULT(WINAPI *GetDpiMonFn)(HMONITOR, int, UINT *, UINT *);
        GetDpiMonFn fn = (GetDpiMonFn)(void (*)(void))GetProcAddress(
            shcore, "GetDpiForMonitor");
        if (fn) {
            UINT dx = 96, dy = 96;
            if (SUCCEEDED(fn(hmon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0)
                dpi = (int)dx;
        }
        FreeLibrary(shcore);
    }
    if (dpi <= 0) dpi = bz_dpi_for_hwnd(NULL);
    return dpi;
}

static BOOL bz_adjust_rect_dpi(RECT *r, DWORD style, BOOL has_menu,
                               DWORD ex_style, int dpi)
{
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        typedef BOOL(WINAPI *AdjFn)(LPRECT, DWORD, BOOL, DWORD, UINT);
        AdjFn fn = (AdjFn)(void (*)(void))GetProcAddress(
            user32, "AdjustWindowRectExForDpi");
        if (fn) return fn(r, style, has_menu, ex_style, (UINT)dpi);
    }
    return AdjustWindowRectEx(r, style, has_menu, ex_style);
}

static int bz_px(int logical, int dpi)
{
    return MulDiv(logical, dpi > 0 ? dpi : 96, 96);
}

static double bz_logical(int px, int dpi)
{
    double scale = (dpi > 0 ? dpi : 96) / 96.0;
    return (double)px / scale;
}

static BOOL bz_is_system_dark(void)
{
    HKEY key = NULL;
    DWORD val = 1, sz = sizeof val, type = 0;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, KEY_READ, &key) == ERROR_SUCCESS) {
        if (RegQueryValueExW(key, L"AppsUseLightTheme", NULL, &type,
                             (LPBYTE)&val, &sz) != ERROR_SUCCESS ||
            type != REG_DWORD)
            val = 1;
        RegCloseKey(key);
    }
    return val == 0;
}

static void bz_apply_dwm_dark(HWND hwnd, BOOL dark)
{
    BOOL flag = dark ? TRUE : FALSE;
    if (!hwnd) return;
    if (FAILED(DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE,
                                     &flag, sizeof flag)))
        DwmSetWindowAttribute(hwnd, BZ_DWMWA_USE_IMMERSIVE_DARK_MODE_OLD,
                              &flag, sizeof flag);
}

static void bz_apply_dwm_backdrop(HWND hwnd, BOOL enable, const char *material)
{
    /* Win11 22H2+ DWMWA_SYSTEMBACKDROP_TYPE: 1=None, 2=Mica, 3=Acrylic, 4=Tabbed */
    int val = 1;
    if (!hwnd || bezel__g.headless) return;
    if (enable) {
        if (material && (!strcmp(material, "popover") || !strcmp(material, "menu") ||
                         !strcmp(material, "hudWindow") || !strcmp(material, "tooltip")))
            val = 3; /* Acrylic */
        else
            val = 2; /* Mica */
    }
    DwmSetWindowAttribute(hwnd, BZ_DWMWA_SYSTEMBACKDROP_TYPE, &val, sizeof val);
}

static void bz_apply_theme(BezelWin *w, BOOL notify)
{
    int want;
    if (!w || !w->active) return;
    want = w->theme_override ? w->theme_override : (bz_is_system_dark() ? 2 : 1);
    bz_apply_dwm_dark(w->hwnd, want == 2);
    if (w->current_theme != want) {
        w->current_theme = want;
        if (notify) {
            bz_win_event(w, "theme",
                         want == 2 ? "{\"theme\":\"dark\"}"
                                   : "{\"theme\":\"light\"}");
        }
    }
}

/* ---- WebView2 Runtime Discovery & Loader ------------------------------- */

static BOOL bz_file_exists_w(const WCHAR *path)
{
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static BOOL bz_try_ebwebview_dir(const WCHAR *base, WCHAR *out_dll, size_t cap)
{
    if (!base || !*base) return FALSE;
    _snwprintf(out_dll, cap, L"%ls\\EBWebView\\x64\\EmbeddedBrowserWebView.dll", base);
    out_dll[cap - 1] = 0;
    if (bz_file_exists_w(out_dll)) return TRUE;
    _snwprintf(out_dll, cap, L"%ls\\EmbeddedBrowserWebView.dll", base);
    out_dll[cap - 1] = 0;
    return bz_file_exists_w(out_dll);
}

static BOOL bz_read_reg_str(HKEY root, const WCHAR *subkey, const WCHAR *valname,
                            REGSAM flags, WCHAR *out, DWORD cap)
{
    HKEY key = NULL;
    DWORD type = 0, bytes = (cap - 1) * (DWORD)sizeof(WCHAR);
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | flags, &key) != ERROR_SUCCESS)
        return FALSE;
    if (RegQueryValueExW(key, valname, NULL, &type, (LPBYTE)out, &bytes) !=
            ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(WCHAR)) {
        RegCloseKey(key);
        return FALSE;
    }
    out[bytes / sizeof(WCHAR)] = 0;
    RegCloseKey(key);
    return out[0] != 0;
}

static BOOL bz_find_webview2_dll(WCHAR *out_dll, size_t cap, int *runtime_type)
{
    static const WCHAR *const guids[] = {
        L"{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}", /* Evergreen WebView2 */
        L"{56EB18F8-B008-4CBD-B6D2-8C97FE7E9062}", /* Edge Stable */
        L"{2CD8A007-E189-409D-A2C8-9AF4EF3C72AA}", /* Edge Beta */
        L"{0D50BFEC-CD6A-4F9A-964C-C7416E3ACB10}", /* Edge Dev */
        L"{65C35B14-6C1D-4122-AC46-7148CC9D6497}", /* Edge Canary */
    };
    static const struct { HKEY hive; REGSAM sam; } places[] = {
        { HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY },
        { HKEY_CURRENT_USER,  KEY_WOW64_32KEY },
        { HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY },
        { HKEY_CURRENT_USER,  KEY_WOW64_64KEY },
    };
    WCHAR env_dir[MAX_PATH * 2], key_buf[256], val[MAX_PATH * 2], ver[128], cand[MAX_PATH * 2];
    DWORD n;
    size_t g, p;

    *runtime_type = 0;
    n = GetEnvironmentVariableW(L"WEBVIEW2_BROWSER_EXECUTABLE_FOLDER", env_dir,
                                ARRAYSIZE(env_dir));
    if (n > 0 && n < ARRAYSIZE(env_dir)) {
        *runtime_type = 1; /* Fixed Version / explicit folder */
        if (bz_try_ebwebview_dir(env_dir, out_dll, cap)) return TRUE;
    }

    for (g = 0; g < ARRAYSIZE(guids); g++) {
        for (p = 0; p < ARRAYSIZE(places); p++) {
            _snwprintf(key_buf, ARRAYSIZE(key_buf),
                       L"Software\\Microsoft\\EdgeUpdate\\ClientState\\%ls", guids[g]);
            key_buf[ARRAYSIZE(key_buf) - 1] = 0;
            if (bz_read_reg_str(places[p].hive, key_buf, L"EBWebView",
                                places[p].sam, val, ARRAYSIZE(val))) {
                if (bz_try_ebwebview_dir(val, out_dll, cap)) return TRUE;
            }
            _snwprintf(key_buf, ARRAYSIZE(key_buf),
                       L"Software\\Microsoft\\EdgeUpdate\\Clients\\%ls", guids[g]);
            key_buf[ARRAYSIZE(key_buf) - 1] = 0;
            if (bz_read_reg_str(places[p].hive, key_buf, L"pv",
                                places[p].sam, ver, ARRAYSIZE(ver)) &&
                lstrcmpW(ver, L"0.0.0.0")) {
                if (bz_read_reg_str(places[p].hive, key_buf, L"location",
                                    places[p].sam, val, ARRAYSIZE(val))) {
                    _snwprintf(cand, ARRAYSIZE(cand), L"%ls\\%ls", val, ver);
                    cand[ARRAYSIZE(cand) - 1] = 0;
                    if (bz_try_ebwebview_dir(cand, out_dll, cap)) return TRUE;
                }
                if (g == 0) {
                    const WCHAR *env_name = places[p].hive == HKEY_LOCAL_MACHINE
                                                ? L"ProgramFiles(x86)"
                                                : L"LOCALAPPDATA";
                    n = GetEnvironmentVariableW(env_name, val, ARRAYSIZE(val));
                    if (n > 0 && n < ARRAYSIZE(val)) {
                        _snwprintf(cand, ARRAYSIZE(cand),
                                   L"%ls\\Microsoft\\EdgeWebView\\Application\\%ls",
                                   val, ver);
                        cand[ARRAYSIZE(cand) - 1] = 0;
                        if (bz_try_ebwebview_dir(cand, out_dll, cap)) return TRUE;
                    }
                }
            }
        }
    }
    return FALSE;
}

static void bz_report_missing_webview2(HRESULT hr)
{
    fprintf(stderr,
            "bezel: Microsoft Edge WebView2 Runtime (110 or later) is not "
            "installed (0x%08lx). Download it from %s\n",
            (unsigned long)hr, BZ_WV2_URL);
    if (!bezel__g.headless) {
        WCHAR msg[512];
        _snwprintf(msg, ARRAYSIZE(msg),
                   L"This application requires the Microsoft Edge WebView2 "
                   L"Runtime (110 or later).\n\nDownload and install it from:\n%ls",
                   BZ_WV2_URL_W);
        msg[ARRAYSIZE(msg) - 1] = 0;
        MessageBoxW(NULL, msg, L"WebView2 Runtime Required",
                    MB_OK | MB_ICONERROR);
    }
}

static HRESULT bz_create_webview2_env(
    PCWSTR user_data_dir,
    ICoreWebView2EnvironmentOptions *options,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *handler)
{
    WCHAR exe_dir[MAX_PATH * 2], loader_path[MAX_PATH * 2], dll_path[MAX_PATH * 2];
    int runtime_type = 0;

    /* 1. Optional sibling WebView2Loader.dll beside the executable. */
    if (GetModuleFileNameW(NULL, exe_dir, ARRAYSIZE(exe_dir))) {
        PathRemoveFileSpecW(exe_dir);
        _snwprintf(loader_path, ARRAYSIZE(loader_path), L"%ls\\WebView2Loader.dll",
                   exe_dir);
        loader_path[ARRAYSIZE(loader_path) - 1] = 0;
        if (bz_file_exists_w(loader_path)) {
            HMODULE mod = LoadLibraryExW(loader_path, NULL,
                                         LOAD_WITH_ALTERED_SEARCH_PATH);
            if (mod) {
                typedef HRESULT(STDAPICALLTYPE *CreateEnvFn)(
                    PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions *,
                    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);
                CreateEnvFn fn = (CreateEnvFn)(void (*)(void))GetProcAddress(
                    mod, "CreateCoreWebView2EnvironmentWithOptions");
                if (fn) {
                    bz.wv2_mod = mod;
                    return fn(NULL, user_data_dir, options, handler);
                }
                FreeLibrary(mod);
            }
        }
    }

    /* 2. Directly locate EmbeddedBrowserWebView.dll in the installed runtime. */
    if (!bz_find_webview2_dll(dll_path, ARRAYSIZE(dll_path), &runtime_type))
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

    {
        HMODULE mod = LoadLibraryExW(dll_path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!mod) return HRESULT_FROM_WIN32(GetLastError());
        typedef HRESULT(STDAPICALLTYPE *InternalFn)(
            BOOL, int, PCWSTR, IUnknown *,
            ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);
        InternalFn fn = (InternalFn)(void (*)(void))GetProcAddress(
            mod, "CreateWebViewEnvironmentWithOptionsInternal");
        if (!fn) {
            FreeLibrary(mod);
            return E_NOINTERFACE;
        }
        bz.wv2_mod = mod;
        return fn(TRUE, runtime_type, user_data_dir, (IUnknown *)options, handler);
    }
}

/* ---- Custom scheme & EnvironmentOptions -------------------------------- */

static HRESULT bz_qi(void *self, REFIID riid, const GUID *own, void **out)
{
    if (!out) return E_POINTER;
    if (IsEqualGUID(riid, &IID_IUnknown) || IsEqualGUID(riid, own)) {
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}

static ICoreWebView2EnvironmentOptions bz_options;
static ICoreWebView2EnvironmentOptions4 bz_options4;
static ICoreWebView2CustomSchemeRegistration bz_scheme;

static HRESULT bz_options_qi(REFIID riid, void **out)
{
    if (!out) return E_POINTER;
    *out = NULL;
    if (IsEqualGUID(riid, &IID_IUnknown) ||
        IsEqualGUID(riid, &BZ_IID_ICoreWebView2EnvironmentOptions))
        *out = &bz_options;
    else if (IsEqualGUID(riid, &BZ_IID_ICoreWebView2EnvironmentOptions4))
        *out = &bz_options4;
    return *out ? S_OK : E_NOINTERFACE;
}

static HRESULT STDMETHODCALLTYPE bz_opt_QI(ICoreWebView2EnvironmentOptions *self,
                                           REFIID riid, void **out)
{
    (void)self;
    return bz_options_qi(riid, out);
}
static ULONG STDMETHODCALLTYPE bz_opt_AddRef(ICoreWebView2EnvironmentOptions *self)
{
    (void)self;
    return 2;
}
static ULONG STDMETHODCALLTYPE bz_opt_Release(ICoreWebView2EnvironmentOptions *self)
{
    (void)self;
    return 1;
}
static HRESULT STDMETHODCALLTYPE bz_opt_get_unset(ICoreWebView2EnvironmentOptions *self,
                                                  LPWSTR *value)
{
    (void)self;
    if (!value) return E_POINTER;
    *value = NULL;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE bz_opt_get_additional_args(ICoreWebView2EnvironmentOptions *self,
                                                            LPWSTR *value)
{
    WCHAR *wide;
    (void)self;
    if (!value) return E_POINTER;
    if (!bz.browser_args || !*bz.browser_args) {
        *value = NULL;
        return S_OK;
    }
    wide = bz_wide(bz.browser_args);
    if (!wide) {
        *value = NULL;
        return E_OUTOFMEMORY;
    }
    *value = bz_co_dup(wide);
    free(wide);
    return *value ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE bz_opt_put_string(ICoreWebView2EnvironmentOptions *self,
                                                   LPCWSTR value)
{
    (void)self;
    (void)value;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE bz_opt_get_version(ICoreWebView2EnvironmentOptions *self,
                                                    LPWSTR *value)
{
    (void)self;
    if (!value) return E_POINTER;
    *value = bz_co_dup(BZ_MIN_RUNTIME);
    return *value ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE bz_opt_get_sso(ICoreWebView2EnvironmentOptions *self,
                                                BOOL *allow)
{
    (void)self;
    if (!allow) return E_POINTER;
    *allow = FALSE;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE bz_opt_put_sso(ICoreWebView2EnvironmentOptions *self,
                                                BOOL allow)
{
    (void)self;
    (void)allow;
    return E_NOTIMPL;
}
static ICoreWebView2EnvironmentOptionsVtbl bz_options_vtbl = {
    .QueryInterface = bz_opt_QI,
    .AddRef = bz_opt_AddRef,
    .Release = bz_opt_Release,
    .get_AdditionalBrowserArguments = bz_opt_get_additional_args,
    .put_AdditionalBrowserArguments = bz_opt_put_string,
    .get_Language = bz_opt_get_unset,
    .put_Language = bz_opt_put_string,
    .get_TargetCompatibleBrowserVersion = bz_opt_get_version,
    .put_TargetCompatibleBrowserVersion = bz_opt_put_string,
    .get_AllowSingleSignOnUsingOSPrimaryAccount = bz_opt_get_sso,
    .put_AllowSingleSignOnUsingOSPrimaryAccount = bz_opt_put_sso,
};
static ICoreWebView2EnvironmentOptions bz_options = { &bz_options_vtbl };

static HRESULT STDMETHODCALLTYPE bz_opt4_QI(ICoreWebView2EnvironmentOptions4 *self,
                                            REFIID riid, void **out)
{
    (void)self;
    return bz_options_qi(riid, out);
}
static ULONG STDMETHODCALLTYPE bz_opt4_AddRef(ICoreWebView2EnvironmentOptions4 *self)
{
    (void)self;
    return 2;
}
static ULONG STDMETHODCALLTYPE bz_opt4_Release(ICoreWebView2EnvironmentOptions4 *self)
{
    (void)self;
    return 1;
}
static HRESULT STDMETHODCALLTYPE bz_opt4_get_schemes(
    ICoreWebView2EnvironmentOptions4 *self, UINT32 *count,
    ICoreWebView2CustomSchemeRegistration ***registrations)
{
    (void)self;
    if (!count || !registrations) return E_POINTER;
    *registrations = (ICoreWebView2CustomSchemeRegistration **)CoTaskMemAlloc(
        sizeof **registrations);
    if (!*registrations) return E_OUTOFMEMORY;
    (*registrations)[0] = &bz_scheme;
    *count = 1;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE bz_opt4_set_schemes(
    ICoreWebView2EnvironmentOptions4 *self, UINT32 count,
    ICoreWebView2CustomSchemeRegistration **registrations)
{
    (void)self;
    (void)count;
    (void)registrations;
    return E_NOTIMPL;
}
static ICoreWebView2EnvironmentOptions4Vtbl bz_options4_vtbl = {
    .QueryInterface = bz_opt4_QI,
    .AddRef = bz_opt4_AddRef,
    .Release = bz_opt4_Release,
    .GetCustomSchemeRegistrations = bz_opt4_get_schemes,
    .SetCustomSchemeRegistrations = bz_opt4_set_schemes,
};
static ICoreWebView2EnvironmentOptions4 bz_options4 = { &bz_options4_vtbl };

static HRESULT STDMETHODCALLTYPE bz_sch_QI(ICoreWebView2CustomSchemeRegistration *self,
                                           REFIID riid, void **out)
{
    return bz_qi(self, riid, &BZ_IID_ICoreWebView2CustomSchemeRegistration, out);
}
static ULONG STDMETHODCALLTYPE bz_sch_AddRef(ICoreWebView2CustomSchemeRegistration *self)
{
    (void)self;
    return 2;
}
static ULONG STDMETHODCALLTYPE bz_sch_Release(ICoreWebView2CustomSchemeRegistration *self)
{
    (void)self;
    return 1;
}
static HRESULT STDMETHODCALLTYPE bz_sch_get_name(ICoreWebView2CustomSchemeRegistration *self,
                                                 LPWSTR *name)
{
    const char *origin = bezel__origin();
    const char *colon = strchr(origin, ':');
    char scheme[64];
    size_t len;
    WCHAR *wide;
    (void)self;
    if (!name) return E_POINTER;
    len = colon ? (size_t)(colon - origin) : 5;
    if (len >= sizeof scheme) len = sizeof scheme - 1;
    memcpy(scheme, origin, len);
    scheme[len] = 0;
    wide = bz_wide(scheme);
    if (!wide) return E_OUTOFMEMORY;
    *name = bz_co_dup(wide);
    free(wide);
    return *name ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE bz_sch_get_true(ICoreWebView2CustomSchemeRegistration *self,
                                                 BOOL *value)
{
    (void)self;
    if (!value) return E_POINTER;
    *value = TRUE;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE bz_sch_put_bool(ICoreWebView2CustomSchemeRegistration *self,
                                                 BOOL value)
{
    (void)self;
    (void)value;
    return E_NOTIMPL;
}
static HRESULT STDMETHODCALLTYPE bz_sch_get_origins(
    ICoreWebView2CustomSchemeRegistration *self, UINT32 *count,
    LPWSTR **origins)
{
    WCHAR *wide;
    (void)self;
    if (!count || !origins) return E_POINTER;
    *count = 0;
    *origins = (LPWSTR *)CoTaskMemAlloc(sizeof **origins);
    if (!*origins) return E_OUTOFMEMORY;
    wide = bz_wide(bezel__origin());
    (*origins)[0] = wide ? bz_co_dup(wide) : NULL;
    free(wide);
    if (!(*origins)[0]) {
        CoTaskMemFree(*origins);
        *origins = NULL;
        return E_OUTOFMEMORY;
    }
    *count = 1;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE bz_sch_set_origins(
    ICoreWebView2CustomSchemeRegistration *self, UINT32 count,
    LPCWSTR *origins)
{
    (void)self;
    (void)count;
    (void)origins;
    return E_NOTIMPL;
}
static ICoreWebView2CustomSchemeRegistrationVtbl bz_scheme_vtbl = {
    .QueryInterface = bz_sch_QI,
    .AddRef = bz_sch_AddRef,
    .Release = bz_sch_Release,
    .get_SchemeName = bz_sch_get_name,
    .get_TreatAsSecure = bz_sch_get_true,
    .put_TreatAsSecure = bz_sch_put_bool,
    .GetAllowedOrigins = bz_sch_get_origins,
    .SetAllowedOrigins = bz_sch_set_origins,
    .get_HasAuthorityComponent = bz_sch_get_true,
    .put_HasAuthorityComponent = bz_sch_put_bool,
};
static ICoreWebView2CustomSchemeRegistration bz_scheme = { &bz_scheme_vtbl };

/* ---- Large data / raw bytes blobs -------------------------------------- */

static void bz_blob_remove_token(const char *token)
{
    BezelBlob **pp = &bz.blobs;
    while (*pp) {
        if (!strcmp((*pp)->token, token)) {
            BezelBlob *b = *pp;
            *pp = b->next;
            free(b->data);
            free(b);
            return;
        }
        pp = &(*pp)->next;
    }
}

static BezelBlob *bz_blob_take(uint32_t serial, const char *token)
{
    BezelBlob **pp = &bz.blobs;
    while (*pp) {
        if (!strcmp((*pp)->token, token) && (*pp)->serial == serial) {
            BezelBlob *b = *pp;
            *pp = b->next;
            b->next = NULL;
            return b;
        }
        pp = &(*pp)->next;
    }
    return NULL;
}

static void bz_drop_blobs(uint32_t serial)
{
    BezelBlob **pp = &bz.blobs;
    while (*pp) {
        if ((*pp)->serial == serial) {
            BezelBlob *b = *pp;
            *pp = b->next;
            free(b->data);
            free(b);
        } else {
            pp = &(*pp)->next;
        }
    }
}

typedef struct BezelBlobDoneHandler {
    ICoreWebView2ExecuteScriptCompletedHandler iface;
    LONG ref;
    char token[33];
} BezelBlobDoneHandler;

static HRESULT STDMETHODCALLTYPE bz_blob_done_QI(
    ICoreWebView2ExecuteScriptCompletedHandler *self, REFIID riid, void **out)
{
    HRESULT hr = bz_qi(self, riid,
                       &BZ_IID_ICoreWebView2ExecuteScriptCompletedHandler, out);
    if (SUCCEEDED(hr)) IUnknown_AddRef((IUnknown *)self);
    return hr;
}
static ULONG STDMETHODCALLTYPE bz_blob_done_AddRef(
    ICoreWebView2ExecuteScriptCompletedHandler *self)
{
    BezelBlobDoneHandler *h = (BezelBlobDoneHandler *)self;
    return (ULONG)InterlockedIncrement(&h->ref);
}
static ULONG STDMETHODCALLTYPE bz_blob_done_Release(
    ICoreWebView2ExecuteScriptCompletedHandler *self)
{
    BezelBlobDoneHandler *h = (BezelBlobDoneHandler *)self;
    ULONG r = (ULONG)InterlockedDecrement(&h->ref);
    if (r == 0) free(h);
    return r;
}
static HRESULT STDMETHODCALLTYPE bz_blob_done_Invoke(
    ICoreWebView2ExecuteScriptCompletedHandler *self, HRESULT hr, LPCWSTR result)
{
    BezelBlobDoneHandler *h = (BezelBlobDoneHandler *)self;
    if (h->token[0] && (FAILED(hr) || !result || lstrcmpW(result, L"true")))
        bz_blob_remove_token(h->token);
    return S_OK;
}
static ICoreWebView2ExecuteScriptCompletedHandlerVtbl bz_blob_done_vtbl = {
    .QueryInterface = bz_blob_done_QI,
    .AddRef = bz_blob_done_AddRef,
    .Release = bz_blob_done_Release,
    .Invoke = bz_blob_done_Invoke,
};

typedef struct BezelSendReq {
    uint32_t serial;
    char *head;
    uint8_t *data;
    size_t len;
    int is_bytes;
} BezelSendReq;

static void bz_send_body_main(void *arg)
{
    BezelSendReq *req = (BezelSendReq *)arg;
    BezelWin *w = bz_win_by_serial(req->serial);
    BezelBuf js = { NULL, 0, 0, 0 };
    char token[33];
    WCHAR *wide = NULL;
    BezelBlobDoneHandler *done = NULL;
    BOOL use_fetch = FALSE;

    token[0] = 0;
    if (!w || !w->view) goto cleanup;

    {
        LPWSTR wsrc = NULL;
        char *src = NULL;
        if (SUCCEEDED(ICoreWebView2_get_Source(w->view, &wsrc)) && wsrc)
            src = bz_utf8(wsrc);
        if (!w->no_fetch && src && bezel__has_origin(src, bezel__origin()))
            use_fetch = TRUE;
        free(src);
        CoTaskMemFree(wsrc);
    }

    bezel__buf_str(&js, req->head);
    bezel__buf_str(&js, "function(){return(");
    if (use_fetch) {
        BezelBlob *b = (BezelBlob *)calloc(1, sizeof *b);
        if (b) {
            bz_random_hex(token);
            memcpy(b->token, token, sizeof b->token);
            b->serial = req->serial;
            b->data = req->data;
            b->len = req->len;
            b->is_bytes = req->is_bytes;
            b->next = bz.blobs;
            bz.blobs = b;
            req->data = NULL; /* transferred */

            bezel__buf_str(&js, "window.__bezel._f('");
            bezel__buf_str(&js, bezel__origin());
            bezel__buf_str(&js, "/__bezel/");
            bezel__buf_str(&js, token);
            bezel__buf_str(&js, req->is_bytes ? "',1)" : "',0)");
        } else {
            bezel__buf_str(&js, "Promise.reject(new Error('");
            bezel__buf_str(&js, BZ_GONE);
            bezel__buf_str(&js, "'))");
        }
    } else if (!req->is_bytes && req->data) {
        bezel__buf_put(&js, (const char *)req->data, req->len);
    } else {
        bezel__buf_str(&js, "Promise.reject(new Error('");
        bezel__buf_str(&js, req->is_bytes ? BZ_NO_BYTES : BZ_GONE);
        bezel__buf_str(&js, "'))");
    }
    bezel__buf_str(&js, ")});");

    wide = bz_wide(js.p);
    if (wide) {
        if (token[0]) {
            done = (BezelBlobDoneHandler *)calloc(1, sizeof *done);
            if (done) {
                done->iface.lpVtbl = &bz_blob_done_vtbl;
                done->ref = 1;
                memcpy(done->token, token, sizeof done->token);
            }
        }
        if (FAILED(ICoreWebView2_ExecuteScript(
                w->view, wide,
                done ? &done->iface : NULL)) &&
            token[0])
            bz_blob_remove_token(token);
        if (done) bz_blob_done_Release(&done->iface);
    } else if (token[0]) {
        bz_blob_remove_token(token);
    }
    free(wide);
    free(js.p);

cleanup:
    free(req->head);
    free(req->data);
    free(req);
}

static int bz_send_data(uint32_t serial, const char *head, const void *data,
                        size_t len, int bytes)
{
    BezelSendReq *req = (BezelSendReq *)calloc(1, sizeof *req);
    if (!req) return -1;
    req->serial = serial;
    req->head = bezel__strdup(head);
    if (len > 0) {
        req->data = (uint8_t *)malloc(len + 1);
        if (!req->data) {
            free(req->head);
            free(req);
            return -1;
        }
        memcpy(req->data, data, len);
        req->data[len] = 0;
    }
    req->len = len;
    req->is_bytes = bytes;
    if (!req->head) {
        free(req->data);
        free(req);
        return -1;
    }
    if (bz_on_main_thread()) {
        bz_send_body_main(req);
        return 0;
    }
    if (!bz_post_main(bz_send_body_main, req)) {
        free(req->head);
        free(req->data);
        free(req);
        return -1;
    }
    return 0;
}

static char *bz_take_data(uint32_t serial, const char *payload)
{
    char *url = NULL;
    const char *slash;
    BezelWin *w = bz_win_by_serial(serial);
    BezelBlob *b;
    char *out;

    if (!w || !payload || *payload != '"') return bezel_ipc_error(BZ_GONE);
    url = bezel__json_decode_string(payload);
    if (!url) return bezel_ipc_error(BZ_GONE);
    slash = strrchr(url, '/');
    b = slash ? bz_blob_take(serial, slash + 1) : NULL;
    free(url);
    if (!b) return bezel_ipc_error(BZ_GONE);
    w->no_fetch = TRUE;
    if (b->is_bytes) {
        free(b->data);
        free(b);
        return bezel_ipc_error(BZ_NO_BYTES);
    }
    out = (char *)bezel_alloc(b->len + 1);
    if (out) {
        if (b->len) memcpy(out, b->data, b->len);
        out[b->len] = 0;
    }
    free(b->data);
    free(b);
    return out ? out : bezel_ipc_error(BZ_GONE);
}

/* ---- Startup eval and screenshot --------------------------------------- */

static void bz_tasks_finished(void)
{
    bz.tasks_pending = FALSE;
    if (bezel__g.headless)
        bz_request_stop(bz.failed ? BEZEL_EXIT_FAILED : BEZEL_EXIT_OK);
}

static HRESULT STDMETHODCALLTYPE bz_on_capture_QI(
    ICoreWebView2CapturePreviewCompletedHandler *self, REFIID riid, void **out)
{
    return bz_qi(self, riid, &BZ_IID_ICoreWebView2CapturePreviewCompletedHandler,
                 out);
}
static ULONG STDMETHODCALLTYPE bz_on_capture_AddRef(
    ICoreWebView2CapturePreviewCompletedHandler *self) { (void)self; return 2; }
static ULONG STDMETHODCALLTYPE bz_on_capture_Release(
    ICoreWebView2CapturePreviewCompletedHandler *self) { (void)self; return 1; }
static HRESULT STDMETHODCALLTYPE bz_on_capture_Invoke(
    ICoreWebView2CapturePreviewCompletedHandler *self, HRESULT hr)
{
    (void)self;
    if (bz.capture_stream) {
        if (SUCCEEDED(hr)) hr = IStream_Commit(bz.capture_stream, STGC_DEFAULT);
        IStream_Release(bz.capture_stream);
        bz.capture_stream = NULL;
    }
    if (FAILED(hr))
        fprintf(stderr, "bezel: screenshot failed (0x%08lx)\n",
                (unsigned long)hr);
    bz.capture_state = SUCCEEDED(hr) ? 1 : -1;
    bz.capture_busy = FALSE;
    if (bz.capture_task) {
        bz.capture_task = FALSE;
        if (FAILED(hr)) bz.failed = TRUE;
        bz_tasks_finished();
    }
    return S_OK;
}
static ICoreWebView2CapturePreviewCompletedHandlerVtbl bz_on_capture_vtbl = {
    .QueryInterface = bz_on_capture_QI,
    .AddRef = bz_on_capture_AddRef,
    .Release = bz_on_capture_Release,
    .Invoke = bz_on_capture_Invoke,
};
static ICoreWebView2CapturePreviewCompletedHandler bz_on_capture = {
    &bz_on_capture_vtbl
};

static BOOL bz_capture(const char *path, BOOL task)
{
    BezelWin *main_win = bz_win_by_label("main");
    WCHAR *wide = bz_wide(path);
    IStream *stream = NULL;
    HRESULT hr = E_FAIL;

    if (wide && main_win && main_win->view && !bz.capture_busy)
        hr = SHCreateStreamOnFileEx(wide,
                                    STGM_CREATE | STGM_WRITE |
                                        STGM_SHARE_EXCLUSIVE,
                                    FILE_ATTRIBUTE_NORMAL, TRUE, NULL, &stream);
    free(wide);
    if (FAILED(hr) || !stream) {
        fprintf(stderr, "bezel: screenshot to %s failed (0x%08lx)\n", path,
                (unsigned long)hr);
        return FALSE;
    }
    bz.capture_stream = stream;
    bz.capture_state = 0;
    bz.capture_busy = TRUE;
    bz.capture_task = task;
    hr = ICoreWebView2_CapturePreview(
        main_win->view, COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_PNG, stream,
        &bz_on_capture);
    if (FAILED(hr)) {
        IStream_Release(stream);
        bz.capture_stream = NULL;
        bz.capture_busy = FALSE;
        bz.capture_task = FALSE;
        fprintf(stderr, "bezel: screenshot to %s failed (0x%08lx)\n", path,
                (unsigned long)hr);
        return FALSE;
    }
    return TRUE;
}

static void bz_run_screenshot(void)
{
    if (!bz.shot_path) {
        bz_tasks_finished();
        return;
    }
    if (!bz_capture(bz.shot_path, TRUE)) {
        bz.failed = TRUE;
        bz_tasks_finished();
    }
}

static void bz_eval_result(int ok, const char *text)
{
    bezel__g.eval_sink = NULL;
    bz.eval_stage = 0;
    if (ok) {
        bezel__eval_done(text);
    } else {
        fprintf(stderr, "bezel: eval failed: %s\n", text);
        bz.failed = TRUE;
    }
    bz_run_screenshot();
}

static void bz_probe_eval(int expr);

static HRESULT STDMETHODCALLTYPE bz_on_probe_QI(
    ICoreWebView2ExecuteScriptCompletedHandler *self, REFIID riid, void **out)
{
    return bz_qi(self, riid,
                 &BZ_IID_ICoreWebView2ExecuteScriptCompletedHandler, out);
}
static ULONG STDMETHODCALLTYPE bz_on_probe_AddRef(
    ICoreWebView2ExecuteScriptCompletedHandler *self) { (void)self; return 2; }
static ULONG STDMETHODCALLTYPE bz_on_probe_Release(
    ICoreWebView2ExecuteScriptCompletedHandler *self) { (void)self; return 1; }
static HRESULT STDMETHODCALLTYPE bz_on_probe_Invoke(
    ICoreWebView2ExecuteScriptCompletedHandler *self, HRESULT hr,
    LPCWSTR result)
{
    (void)self;
    if (bz.eval_stage != 1 && bz.eval_stage != 2) return S_OK;
    if (SUCCEEDED(hr) && result && !lstrcmpW(result, L"0")) {
        char token[33], *js;
        BezelWin *main_win = bz_win_by_label("main");
        bz_random_hex(token);
        js = bezel__eval_run_js(bz.eval_js, bz.eval_stage == 1, token);
        bz.eval_stage = 3;
        if (!js) {
            bz_eval_result(0, "out of memory");
            return S_OK;
        }
        bezel__g.eval_sink = bz_eval_result;
        bz_exec_win(main_win, js);
        free(js);
    } else if (bz.eval_stage == 1) {
        bz_probe_eval(0);
    } else {
        bz_eval_result(0, "SyntaxError: the eval source does not parse");
    }
    return S_OK;
}
static ICoreWebView2ExecuteScriptCompletedHandlerVtbl bz_on_probe_vtbl = {
    .QueryInterface = bz_on_probe_QI,
    .AddRef = bz_on_probe_AddRef,
    .Release = bz_on_probe_Release,
    .Invoke = bz_on_probe_Invoke,
};
static ICoreWebView2ExecuteScriptCompletedHandler bz_on_probe = {
    &bz_on_probe_vtbl
};

static void bz_probe_eval(int expr)
{
    BezelWin *main_win = bz_win_by_label("main");
    char *js = bezel__eval_probe_js(bz.eval_js, expr);
    WCHAR *wide = bz_wide(js);
    HRESULT hr = E_OUTOFMEMORY;
    bz.eval_stage = expr ? 1 : 2;
    if (wide && main_win && main_win->view)
        hr = ICoreWebView2_ExecuteScript(main_win->view, wide, &bz_on_probe);
    free(wide);
    free(js);
    if (FAILED(hr)) bz_eval_result(0, "could not run the eval source");
}

static void bz_main_load_settled(BezelWin *w, BOOL failed)
{
    if (w->loaded) return;
    w->loaded = TRUE;
    if (strcmp(w->label, "main")) return;
    if (failed) bz.failed = TRUE;
    if (!bz.has_tasks) return;
    if (bz.failed) bz_tasks_finished();
    else if (bz.eval_js) bz_probe_eval(1);
    else bz_run_screenshot();
}

/* ---- Per-window WebView2 COM handlers ---------------------------------- */

#define BZ_WIN_HANDLER(Tag, Iface, iid)                                        \
    typedef struct Tag {                                                       \
        Iface iface;                                                           \
        LONG ref;                                                              \
        uint32_t serial;                                                       \
    } Tag;                                                                     \
    static HRESULT STDMETHODCALLTYPE Tag##_QI(Iface *self, REFIID riid,        \
                                              void **out)                      \
    {                                                                          \
        HRESULT hr = bz_qi(self, riid, &iid, out);                             \
        if (SUCCEEDED(hr)) IUnknown_AddRef((IUnknown *)self);                  \
        return hr;                                                             \
    }                                                                          \
    static ULONG STDMETHODCALLTYPE Tag##_AddRef(Iface *self)                   \
    {                                                                          \
        return (ULONG)InterlockedIncrement(&((Tag *)self)->ref);               \
    }                                                                          \
    static ULONG STDMETHODCALLTYPE Tag##_Release(Iface *self)                  \
    {                                                                          \
        ULONG r = (ULONG)InterlockedDecrement(&((Tag *)self)->ref);            \
        if (r == 0) free(self);                                                \
        return r;                                                              \
    }                                                                          \
    static Iface##Vtbl Tag##_vtbl = {                                          \
        .QueryInterface = Tag##_QI,                                            \
        .AddRef = Tag##_AddRef,                                                \
        .Release = Tag##_Release,                                              \
        .Invoke = Tag##_Invoke                                                 \
    };                                                                         \
    static Iface *Tag##_new(uint32_t serial)                                   \
    {                                                                          \
        Tag *h = (Tag *)calloc(1, sizeof *h);                                  \
        if (!h) return NULL;                                                   \
        h->iface.lpVtbl = &Tag##_vtbl;                                         \
        h->ref = 1;                                                            \
        h->serial = serial;                                                    \
        return &h->iface;                                                      \
    }

static BOOL bz_uri_allowed(const char *uri)
{
    return uri && (bezel__origin_trusted(uri) || !strcmp(uri, "about:blank"));
}

static void bz_open_external(const WCHAR *uri)
{
    if (bezel__g.headless || !uri) return;
    if (!StrCmpNIW(uri, L"https://", 8) || !StrCmpNIW(uri, L"http://", 7) ||
        !StrCmpNIW(uri, L"mailto:", 7) || !StrCmpNIW(uri, L"tel:", 4))
        ShellExecuteW(NULL, L"open", uri, NULL, NULL, SW_SHOWNORMAL);
}

static HRESULT STDMETHODCALLTYPE BzResH_Invoke(
    ICoreWebView2WebResourceRequestedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2WebResourceRequestedEventArgs *args);
BZ_WIN_HANDLER(BzResH, ICoreWebView2WebResourceRequestedEventHandler,
               BZ_IID_ICoreWebView2WebResourceRequestedEventHandler)

static HRESULT STDMETHODCALLTYPE BzResH_Invoke(
    ICoreWebView2WebResourceRequestedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2WebResourceRequestedEventArgs *args)
{
    uint32_t serial = ((BzResH *)self)->serial;
    BezelWin *w = bz_win_by_serial(serial);
    ICoreWebView2WebResourceRequest *request = NULL;
    ICoreWebView2WebResourceResponse *response = NULL;
    ICoreWebView2HttpRequestHeaders *req_hdrs = NULL;
    LPWSTR wuri = NULL, wmethod = NULL, wrange = NULL;
    WCHAR *wheaders;
    char *uri = NULL, *range_hdr = NULL;
    const BezelAsset *asset = NULL;
    IStream *body = NULL;
    BezelBuf headers = { NULL, 0, 0, 0 };
    const char *reason = "Method Not Allowed";
    const char *origin = bezel__origin();
    size_t olen = strlen(origin);
    int status = 405;

    (void)sender;
    if (!bz.env ||
        FAILED(ICoreWebView2WebResourceRequestedEventArgs_get_Request(
            args, &request)) ||
        !request)
        return S_OK;
    ICoreWebView2WebResourceRequest_get_Uri(request, &wuri);
    ICoreWebView2WebResourceRequest_get_Method(request, &wmethod);
    if (SUCCEEDED(ICoreWebView2WebResourceRequest_get_Headers(request, &req_hdrs)) &&
        req_hdrs) {
        ICoreWebView2HttpRequestHeaders_GetHeader(req_hdrs, L"Range", &wrange);
        ICoreWebView2HttpRequestHeaders_Release(req_hdrs);
    }
    ICoreWebView2WebResourceRequest_Release(request);
    uri = bz_utf8(wuri);
    range_hdr = wrange ? bz_utf8(wrange) : NULL;

    /* One-shot large data / raw bytes blob: <origin>/__bezel/<token> */
    if (uri && !strncmp(uri, origin, olen) &&
        !strncmp(uri + olen, "/__bezel/", 9)) {
        BezelBlob *b = bz_blob_take(serial, uri + olen + 9);
        bezel__buf_str(&headers, "Cache-Control: no-store\r\n"
                                 "X-Content-Type-Options: nosniff\r\n"
                                 "Content-Type: ");
        if (b) {
            status = 200;
            reason = "OK";
            bezel__buf_str(&headers, b->is_bytes ? "application/octet-stream"
                                                 : "application/json; charset=utf-8");
            if (b->len <= 0xFFFFFFFFu)
                body = SHCreateMemStream(b->data, (UINT)b->len);
            free(b->data);
            free(b);
        } else {
            static const char gone[] = "Not Found";
            status = 404;
            reason = "Not Found";
            bezel__buf_str(&headers, "text/plain; charset=utf-8");
            body = SHCreateMemStream((const BYTE *)gone, sizeof gone - 1);
        }
        goto respond;
    }

    if (wmethod && (!lstrcmpiW(wmethod, L"GET") || !lstrcmpiW(wmethod, L"HEAD")))
        status = bezel__resolve_url(uri, &asset);

    bezel__buf_str(&headers, "Cache-Control: no-store\r\n"
                             "X-Content-Type-Options: nosniff\r\n"
                             "Content-Type: ");
    if (status == 200 && asset) {
        size_t first = 0, last = 0;
        int rc_range = 0;
        if (range_hdr && *range_hdr)
            rc_range = bezel__parse_range(range_hdr, asset->len, &first, &last);
        if (rc_range < 0) {
            char cr[64];
            status = 416;
            reason = "Range Not Satisfiable";
            bezel__buf_str(&headers, "text/plain; charset=utf-8\r\n");
            snprintf(cr, sizeof cr, "Content-Range: bytes */%zu", asset->len);
            bezel__buf_str(&headers, cr);
        } else if (rc_range > 0) {
            char cr[128];
            size_t span = last - first + 1;
            status = 206;
            reason = "Partial Content";
            bezel__buf_str(&headers, asset->mime);
            bezel__buf_str(&headers, "\r\nAccept-Ranges: bytes\r\n");
            snprintf(cr, sizeof cr, "Content-Range: bytes %zu-%zu/%zu",
                     first, last, asset->len);
            bezel__buf_str(&headers, cr);
            if (*bezel__csp()) {
                bezel__buf_str(&headers, "\r\nContent-Security-Policy: ");
                bezel__buf_str(&headers, bezel__csp());
            }
            if (span <= 0xFFFFFFFFu)
                body = SHCreateMemStream(asset->bytes + first, (UINT)span);
        } else {
            reason = "OK";
            bezel__buf_str(&headers, asset->mime);
            bezel__buf_str(&headers, "\r\nAccept-Ranges: bytes");
            if (*bezel__csp()) {
                bezel__buf_str(&headers, "\r\nContent-Security-Policy: ");
                bezel__buf_str(&headers, bezel__csp());
            }
            if (asset->len <= 0xFFFFFFFFu)
                body = SHCreateMemStream(asset->bytes, (UINT)asset->len);
        }
    } else {
        static const char text[] = "Not available";
        reason = status == 404 ? "Not Found"
               : status == 400 ? "Bad Request" : reason;
        bezel__buf_str(&headers, "text/plain; charset=utf-8");
        body = SHCreateMemStream((const BYTE *)text, sizeof text - 1);
        if (bezel__g.diag || (uri && bz.entry && !strcmp(uri, bz.entry)))
            fprintf(stderr, "[bezel:asset] %d %s\n", status, uri ? uri : "");
        if (w && !w->loaded && !strcmp(w->label, "main") &&
            uri && bz.entry && !strcmp(uri, bz.entry))
            bz.failed = TRUE;
    }

respond:
    wheaders = bz_wide(headers.p);
    if (wheaders) {
        WCHAR *wreason = bz_wide(reason);
        if (wreason &&
            SUCCEEDED(ICoreWebView2Environment_CreateWebResourceResponse(
                bz.env, body, status, wreason, wheaders, &response)) &&
            response) {
            ICoreWebView2WebResourceRequestedEventArgs_put_Response(args, response);
            ICoreWebView2WebResourceResponse_Release(response);
        }
        free(wreason);
    }
    free(wheaders);
    free(headers.p);
    if (body) IStream_Release(body);
    free(range_hdr);
    free(uri);
    CoTaskMemFree(wrange);
    CoTaskMemFree(wuri);
    CoTaskMemFree(wmethod);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE BzMsgH_Invoke(
    ICoreWebView2WebMessageReceivedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2WebMessageReceivedEventArgs *args);
BZ_WIN_HANDLER(BzMsgH, ICoreWebView2WebMessageReceivedEventHandler,
               BZ_IID_ICoreWebView2WebMessageReceivedEventHandler)

static HRESULT STDMETHODCALLTYPE BzMsgH_Invoke(
    ICoreWebView2WebMessageReceivedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2WebMessageReceivedEventArgs *args)
{
    uint32_t serial = ((BzMsgH *)self)->serial;
    LPWSTR wsource = NULL, wtext = NULL;
    char *source, *text = NULL;

    (void)sender;
    ICoreWebView2WebMessageReceivedEventArgs_get_Source(args, &wsource);
    source = bz_utf8(wsource);
    if (!source || !bezel__origin_trusted(source)) {
        fprintf(stderr, "bezel: dropped IPC message from untrusted page %s\n",
                source ? source : "");
    } else if (SUCCEEDED(
                   ICoreWebView2WebMessageReceivedEventArgs_TryGetWebMessageAsString(
                       args, &wtext)) &&
               wtext) {
        text = bz_utf8(wtext);
        if (text && (!bz.msg_hwnd ||
                     !PostMessageW(bz.msg_hwnd, BZ_WM_IPC, (WPARAM)serial,
                                   (LPARAM)text)))
            free(text);
    }
    free(source);
    CoTaskMemFree(wsource);
    CoTaskMemFree(wtext);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE BzNavStartH_Invoke(
    ICoreWebView2NavigationStartingEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2NavigationStartingEventArgs *args);
BZ_WIN_HANDLER(BzNavStartH, ICoreWebView2NavigationStartingEventHandler,
               BZ_IID_ICoreWebView2NavigationStartingEventHandler)

static HRESULT STDMETHODCALLTYPE BzNavStartH_Invoke(
    ICoreWebView2NavigationStartingEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2NavigationStartingEventArgs *args)
{
    uint32_t serial = ((BzNavStartH *)self)->serial;
    BezelWin *w = bz_win_by_serial(serial);
    LPWSTR wuri = NULL;
    char *uri;
    BOOL by_user = FALSE;

    (void)sender;
    ICoreWebView2NavigationStartingEventArgs_get_Uri(args, &wuri);
    uri = bz_utf8(wuri);
    if (!bz_uri_allowed(uri)) {
        ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
        ICoreWebView2NavigationStartingEventArgs_get_IsUserInitiated(args, &by_user);
        if (by_user) bz_open_external(wuri);
        else fprintf(stderr, "bezel: blocked navigation to %s\n", uri ? uri : "");
    } else if (w) {
        bz_drop_blobs(serial);
        w->no_fetch = FALSE;
        free(w->url);
        w->url = uri ? bezel__strdup(uri) : NULL;
    }
    free(uri);
    CoTaskMemFree(wuri);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE BzNavDoneH_Invoke(
    ICoreWebView2NavigationCompletedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2NavigationCompletedEventArgs *args);
BZ_WIN_HANDLER(BzNavDoneH, ICoreWebView2NavigationCompletedEventHandler,
               BZ_IID_ICoreWebView2NavigationCompletedEventHandler)

static HRESULT STDMETHODCALLTYPE BzNavDoneH_Invoke(
    ICoreWebView2NavigationCompletedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2NavigationCompletedEventArgs *args)
{
    BezelWin *w = bz_win_by_serial(((BzNavDoneH *)self)->serial);
    BOOL ok = FALSE;
    COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;

    (void)sender;
    ICoreWebView2NavigationCompletedEventArgs_get_IsSuccess(args, &ok);
    ICoreWebView2NavigationCompletedEventArgs_get_WebErrorStatus(args, &status);
    if (!ok && status == COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED)
        return S_OK;
    if (!ok)
        fprintf(stderr, "bezel: page load failed (web error %d)\n", (int)status);
    if (w) {
        if (w->file_drops) bz_hook_drop_target(w);
        bz_main_load_settled(w, !ok);
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE BzNewWinH_Invoke(
    ICoreWebView2NewWindowRequestedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2NewWindowRequestedEventArgs *args);
BZ_WIN_HANDLER(BzNewWinH, ICoreWebView2NewWindowRequestedEventHandler,
               BZ_IID_ICoreWebView2NewWindowRequestedEventHandler)

static HRESULT STDMETHODCALLTYPE BzNewWinH_Invoke(
    ICoreWebView2NewWindowRequestedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2NewWindowRequestedEventArgs *args)
{
    LPWSTR wuri = NULL;
    char *uri;
    BOOL by_user = FALSE;

    (void)self;
    ICoreWebView2NewWindowRequestedEventArgs_put_Handled(args, TRUE);
    ICoreWebView2NewWindowRequestedEventArgs_get_Uri(args, &wuri);
    ICoreWebView2NewWindowRequestedEventArgs_get_IsUserInitiated(args, &by_user);
    uri = bz_utf8(wuri);
    if (uri && bezel__origin_trusted(uri))
        ICoreWebView2_Navigate(sender, wuri);
    else if (by_user)
        bz_open_external(wuri);
    free(uri);
    CoTaskMemFree(wuri);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE BzProcFailH_Invoke(
    ICoreWebView2ProcessFailedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2ProcessFailedEventArgs *args);
BZ_WIN_HANDLER(BzProcFailH, ICoreWebView2ProcessFailedEventHandler,
               BZ_IID_ICoreWebView2ProcessFailedEventHandler)

static HRESULT STDMETHODCALLTYPE BzProcFailH_Invoke(
    ICoreWebView2ProcessFailedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2ProcessFailedEventArgs *args)
{
    BezelWin *w = bz_win_by_serial(((BzProcFailH *)self)->serial);
    COREWEBVIEW2_PROCESS_FAILED_KIND kind =
        COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;

    ICoreWebView2ProcessFailedEventArgs_get_ProcessFailedKind(args, &kind);
    if (kind != COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED &&
        kind != COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED)
        return S_OK;
    fprintf(stderr, "bezel: the web content process exited unexpectedly\n");
    if (w) bz_drop_blobs(w->serial);
    if (bezel__g.headless || bz.tasks_pending ||
        kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
        if (w) bz_win_event(w, "web-process-gone", "{\"recovered\":false}");
        bz.failed = TRUE;
        bz_request_stop(BEZEL_EXIT_FAILED);
    } else if (w) {
        ULONGLONG now = GetTickCount64();
        if (!w->reload_window_start || now - w->reload_window_start > 60000) {
            w->reload_window_start = now;
            w->reload_count = 0;
        }
        if (w->reload_count < 3) {
            w->reload_count++;
            bz_win_event(w, "web-process-gone", "{\"recovered\":true}");
            ICoreWebView2_Reload(sender);
        } else {
            bz_win_event(w, "web-process-gone", "{\"recovered\":false}");
        }
    }
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE BzDlgH_Invoke(
    ICoreWebView2ScriptDialogOpeningEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2ScriptDialogOpeningEventArgs *args);
BZ_WIN_HANDLER(BzDlgH, ICoreWebView2ScriptDialogOpeningEventHandler,
               BZ_IID_ICoreWebView2ScriptDialogOpeningEventHandler)

static HRESULT STDMETHODCALLTYPE BzDlgH_Invoke(
    ICoreWebView2ScriptDialogOpeningEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2ScriptDialogOpeningEventArgs *args)
{
    LPWSTR wmessage = NULL;
    char *message;
    (void)self;
    (void)sender;
    ICoreWebView2ScriptDialogOpeningEventArgs_get_Message(args, &wmessage);
    message = bz_utf8(wmessage);
    fprintf(stderr, "[bezel:js:dialog] %s\n", message ? message : "");
    free(message);
    CoTaskMemFree(wmessage);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE BzPermH_Invoke(
    ICoreWebView2PermissionRequestedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2PermissionRequestedEventArgs *args);
BZ_WIN_HANDLER(BzPermH, ICoreWebView2PermissionRequestedEventHandler,
               BZ_IID_ICoreWebView2PermissionRequestedEventHandler)

static HRESULT STDMETHODCALLTYPE BzPermH_Invoke(
    ICoreWebView2PermissionRequestedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2PermissionRequestedEventArgs *args)
{
    COREWEBVIEW2_PERMISSION_KIND kind =
        COREWEBVIEW2_PERMISSION_KIND_UNKNOWN_PERMISSION;
    LPWSTR wuri = NULL;
    char *uri = NULL;
    uint32_t need = 0;
    BOOL allowed = FALSE;

    (void)self;
    (void)sender;
    ICoreWebView2PermissionRequestedEventArgs_get_PermissionKind(args, &kind);
    ICoreWebView2PermissionRequestedEventArgs_get_Uri(args, &wuri);
    uri = bz_utf8(wuri);

    if (kind == COREWEBVIEW2_PERMISSION_KIND_CAMERA) need = BEZEL_MEDIA_CAMERA;
    else if (kind == COREWEBVIEW2_PERMISSION_KIND_MICROPHONE)
        need = BEZEL_MEDIA_MICROPHONE;

    if (need) {
        if (!bezel__g.headless && uri && bezel__origin_trusted(uri) &&
            (bz.media_mask & need))
            allowed = TRUE;
        ICoreWebView2PermissionRequestedEventArgs_put_State(
            args,
            allowed ? COREWEBVIEW2_PERMISSION_STATE_DEFAULT
                    : COREWEBVIEW2_PERMISSION_STATE_DENY);
    }
    free(uri);
    CoTaskMemFree(wuri);
    return S_OK;
}

/* The web view has the keyboard, so TranslateAcceleratorW never sees these. */
static HRESULT STDMETHODCALLTYPE BzKeyH_Invoke(
    ICoreWebView2AcceleratorKeyPressedEventHandler *self,
    ICoreWebView2Controller *sender,
    ICoreWebView2AcceleratorKeyPressedEventArgs *args);
BZ_WIN_HANDLER(BzKeyH, ICoreWebView2AcceleratorKeyPressedEventHandler,
               BZ_IID_ICoreWebView2AcceleratorKeyPressedEventHandler)

static HRESULT STDMETHODCALLTYPE BzKeyH_Invoke(
    ICoreWebView2AcceleratorKeyPressedEventHandler *self,
    ICoreWebView2Controller *sender,
    ICoreWebView2AcceleratorKeyPressedEventArgs *args)
{
    BezelWin *w = bz_win_by_serial(((BzKeyH *)self)->serial);
    COREWEBVIEW2_KEY_EVENT_KIND kind = COREWEBVIEW2_KEY_EVENT_KIND_KEY_UP;
    COREWEBVIEW2_PHYSICAL_KEY_STATUS key;
    UINT vk = 0;
    BYTE fvirt = FVIRTKEY;
    int i;

    (void)sender;
    memset(&key, 0, sizeof key);
    ICoreWebView2AcceleratorKeyPressedEventArgs_get_KeyEventKind(args, &kind);
    ICoreWebView2AcceleratorKeyPressedEventArgs_get_VirtualKey(args, &vk);
    ICoreWebView2AcceleratorKeyPressedEventArgs_get_PhysicalKeyStatus(args, &key);
    if (!w || !vk || (kind != COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN &&
                      kind != COREWEBVIEW2_KEY_EVENT_KIND_SYSTEM_KEY_DOWN))
        return S_OK;
    if (GetKeyState(VK_CONTROL) < 0) fvirt |= FCONTROL;
    if (GetKeyState(VK_SHIFT) < 0) fvirt |= FSHIFT;
    if (GetKeyState(VK_MENU) < 0) fvirt |= FALT;
    for (i = 0; i < bz.menu_count; i++) {
        if (bz.menu_items[i].vk != vk || bz.menu_items[i].fvirt != fvirt)
            continue;
        ICoreWebView2AcceleratorKeyPressedEventArgs_put_Handled(args, TRUE);
        if (!key.WasKeyDown) /* a held shortcut fires once */
            PostMessageW(w->hwnd, WM_COMMAND,
                         MAKEWPARAM(bz.menu_items[i].cmd_id, 1), 0);
        break;
    }
    return S_OK;
}

/* ---- OLE IDropTarget (file drops with paths and logical coordinates) --- */

static char *bz_drop_json(BezelWin *w, IDataObject *data_obj, POINTL pt,
                          BOOL with_paths)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    POINT client = { pt.x, pt.y };
    double lx, ly;
    char coords[96];

    if (w && w->hwnd) ScreenToClient(w->hwnd, &client);
    lx = bz_logical(client.x, w ? w->dpi : 96);
    ly = bz_logical(client.y, w ? w->dpi : 96);

    bezel__buf_str(&b, "{");
    if (with_paths) {
        bezel__buf_str(&b, "\"paths\":[");
        if (data_obj) {
            FORMATETC fmt = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
            STGMEDIUM stg;
            memset(&stg, 0, sizeof stg);
            if (SUCCEEDED(IDataObject_GetData(data_obj, &fmt, &stg))) {
                HDROP hdrop = (HDROP)GlobalLock(stg.hGlobal);
                if (hdrop) {
                    UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, NULL, 0);
                    UINT i;
                    for (i = 0; i < count; i++) {
                        UINT chars = DragQueryFileW(hdrop, i, NULL, 0);
                        WCHAR *wpath = (WCHAR *)malloc(((size_t)chars + 1) * sizeof(WCHAR));
                        if (wpath) {
                            char *u8;
                            DragQueryFileW(hdrop, i, wpath, chars + 1);
                            u8 = bz_utf8(wpath);
                            if (i > 0) bezel__buf_str(&b, ",");
                            bezel__buf_json_str(&b, u8 ? u8 : "");
                            free(u8);
                            free(wpath);
                        }
                    }
                    GlobalUnlock(stg.hGlobal);
                }
                ReleaseStgMedium(&stg);
            }
        }
        bezel__buf_str(&b, "],");
    }
    snprintf(coords, sizeof coords, "\"x\":%.2f,\"y\":%.2f}", lx, ly);
    bezel__buf_str(&b, coords);
    return bezel__buf_take(&b);
}

static BOOL bz_data_has_files(IDataObject *data_obj)
{
    FORMATETC fmt = { CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    return data_obj && IDataObject_QueryGetData(data_obj, &fmt) == S_OK;
}

static HRESULT STDMETHODCALLTYPE bz_drop_QI(IDropTarget *self, REFIID riid,
                                            void **out)
{
    HRESULT hr = bz_qi(self, riid, &IID_IDropTarget, out);
    if (SUCCEEDED(hr)) IUnknown_AddRef((IUnknown *)self);
    return hr;
}
static ULONG STDMETHODCALLTYPE bz_drop_AddRef(IDropTarget *self)
{
    return (ULONG)InterlockedIncrement(&((BezelDropTarget *)self)->ref);
}
static ULONG STDMETHODCALLTYPE bz_drop_Release(IDropTarget *self)
{
    BezelDropTarget *dt = (BezelDropTarget *)self;
    ULONG r = (ULONG)InterlockedDecrement(&dt->ref);
    if (r == 0) free(dt);
    return r;
}
static HRESULT STDMETHODCALLTYPE bz_drop_DragEnter(IDropTarget *self,
                                                   IDataObject *data_obj,
                                                   DWORD key_state, POINTL pt,
                                                   DWORD *effect)
{
    BezelDropTarget *dt = (BezelDropTarget *)self;
    BezelWin *w = bz_win_by_serial(dt->serial);
    (void)key_state;
    dt->has_files = bz_data_has_files(data_obj);
    if (dt->has_files && w) {
        char *json = bz_drop_json(w, data_obj, pt, TRUE);
        if (json) {
            bz_win_event(w, "drag-enter", json);
            free(json);
        }
        if (effect) *effect = DROPEFFECT_COPY;
    } else if (effect) {
        *effect = DROPEFFECT_NONE;
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE bz_drop_DragOver(IDropTarget *self,
                                                  DWORD key_state, POINTL pt,
                                                  DWORD *effect)
{
    BezelDropTarget *dt = (BezelDropTarget *)self;
    BezelWin *w = bz_win_by_serial(dt->serial);
    (void)key_state;
    if (dt->has_files && w) {
        char *json = bz_drop_json(w, NULL, pt, FALSE);
        if (json) {
            bz_win_event(w, "drag-over", json);
            free(json);
        }
        if (effect) *effect = DROPEFFECT_COPY;
    } else if (effect) {
        *effect = DROPEFFECT_NONE;
    }
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE bz_drop_DragLeave(IDropTarget *self)
{
    BezelDropTarget *dt = (BezelDropTarget *)self;
    BezelWin *w = bz_win_by_serial(dt->serial);
    if (dt->has_files && w) bz_win_event(w, "drag-leave", "{}");
    dt->has_files = FALSE;
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE bz_drop_Drop(IDropTarget *self,
                                              IDataObject *data_obj,
                                              DWORD key_state, POINTL pt,
                                              DWORD *effect)
{
    BezelDropTarget *dt = (BezelDropTarget *)self;
    BezelWin *w = bz_win_by_serial(dt->serial);
    (void)key_state;
    if (bz_data_has_files(data_obj) && w) {
        char *json = bz_drop_json(w, data_obj, pt, TRUE);
        if (json) {
            bz_win_event(w, "drop", json);
            free(json);
        }
        if (effect) *effect = DROPEFFECT_COPY;
    } else if (effect) {
        *effect = DROPEFFECT_NONE;
    }
    dt->has_files = FALSE;
    return S_OK;
}
static IDropTargetVtbl bz_drop_vtbl = {
    .QueryInterface = bz_drop_QI,
    .AddRef = bz_drop_AddRef,
    .Release = bz_drop_Release,
    .DragEnter = bz_drop_DragEnter,
    .DragOver = bz_drop_DragOver,
    .DragLeave = bz_drop_DragLeave,
    .Drop = bz_drop_Drop,
};

static BOOL CALLBACK bz_find_wv2_child(HWND child, LPARAM lparam)
{
    WCHAR cls[64];
    HWND *out = (HWND *)lparam;
    if (GetClassNameW(child, cls, ARRAYSIZE(cls)) &&
        (!lstrcmpW(cls, L"Chrome_WidgetWin_0") ||
         !lstrcmpW(cls, L"Chrome_WidgetWin_1"))) {
        *out = child;
        return FALSE;
    }
    return TRUE;
}

static void bz_hook_drop_target(BezelWin *w)
{
    HWND child = NULL;
    if (!w || !w->file_drops || !w->hwnd) return;
    if (!w->drop_target) {
        w->drop_target = (BezelDropTarget *)calloc(1, sizeof *w->drop_target);
        if (!w->drop_target) return;
        w->drop_target->iface.lpVtbl = &bz_drop_vtbl;
        w->drop_target->ref = 1;
        w->drop_target->serial = w->serial;
        RegisterDragDrop(w->hwnd, &w->drop_target->iface);
    }
    EnumChildWindows(w->hwnd, bz_find_wv2_child, (LPARAM)&child);
    if (child && child != w->drop_child_hwnd) {
        if (w->drop_child_hwnd && IsWindow(w->drop_child_hwnd))
            RevokeDragDrop(w->drop_child_hwnd);
        RevokeDragDrop(child);
        if (SUCCEEDED(RegisterDragDrop(child, &w->drop_target->iface)))
            w->drop_child_hwnd = child;
    }
}

/* ---- Window events, controller, creation & operations ------------------ */

/* The app may close the window meanwhile, and open another in its slot: give it
 * a copy of the label, and find the window by its serial afterwards. */
static int bz_tell_app(const char *label, const char *event, const char *json)
{
    char copy[64];
    if (!bz.window_handler) return 0;
    snprintf(copy, sizeof copy, "%s", label);
    return bz.window_handler(copy, event, json, bz.window_ctx);
}

static int bz_win_event(BezelWin *w, const char *event, const char *json)
{
    uint32_t serial = w ? w->serial : 0;
    int refused;
    if (!json) json = "{}";
    refused = bz_tell_app(w ? w->label : "main", event, json);
    w = bz_win_by_serial(serial);
    /* Page gets bezel:<event> when it has window:control (except native-only events). */
    if (w && w->view &&
        strcmp(event, "closed") && strcmp(event, "quit-requested") &&
        strcmp(event, "web-process-gone")) {
        int send_page = 0;
        if (!strcmp(event, "close-requested"))
            send_page = w->close_guard &&
                        (bezel__caps_for(w->label) & BEZEL_CAP_WINDOW_CONTROL);
        else if (!strcmp(event, "second-instance"))
            send_page = (bezel__caps_for(w->label) & BEZEL_CAP_EVENTS) != 0;
        else if (!strcmp(event, "menu") || !strcmp(event, "tray-click"))
            send_page = 1;
        else
            send_page = (bezel__caps_for(w->label) & BEZEL_CAP_WINDOW_CONTROL) != 0;
        if (send_page) {
            char ev_name[80];
            char *js;
            snprintf(ev_name, sizeof ev_name, "bezel:%s", event);
            js = bezel__event_js(ev_name, json);
            if (js) {
                bz_exec_win(w, js);
                bezel_free(js);
            }
        }
    }
    return refused;
}

static void bz_resize_win(BezelWin *w)
{
    RECT bounds;
    if (!w || !w->controller || !w->hwnd || !GetClientRect(w->hwnd, &bounds))
        return;
    ICoreWebView2Controller_put_Bounds(w->controller, bounds);
}

static void bz_show_win_native(BezelWin *w, BOOL focus)
{
    if (!w || !w->hwnd) return;
    w->visible = TRUE;
    if (bezel__g.headless) {
        ShowWindow(w->hwnd, SW_SHOWNOACTIVATE);
        SetWindowPos(w->hwnd, HWND_BOTTOM, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }
    w->revealed = TRUE;
    ShowWindow(w->hwnd, focus ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (focus) SetForegroundWindow(w->hwnd);
}

static void bz_add_script_win(ICoreWebView2 *view, const char *source)
{
    BezelBuf js = { NULL, 0, 0, 0 };
    WCHAR *wide;
    bezel__buf_str(&js, "if(window===window.top){");
    bezel__buf_str(&js, source);
    bezel__buf_str(&js, "\n}");
    wide = bz_wide(js.p);
    if (wide) ICoreWebView2_AddScriptToExecuteOnDocumentCreated(view, wide, NULL);
    free(wide);
    free(js.p);
}

static HRESULT STDMETHODCALLTYPE BzCtrlH_Invoke(
    ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *self,
    HRESULT hr, ICoreWebView2Controller *controller);
BZ_WIN_HANDLER(BzCtrlH, ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
               BZ_IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler)

static HRESULT STDMETHODCALLTYPE BzCtrlH_Invoke(
    ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *self,
    HRESULT hr, ICoreWebView2Controller *controller)
{
    uint32_t serial = ((BzCtrlH *)self)->serial;
    BezelWin *w = bz_win_by_serial(serial);
    ICoreWebView2Settings *settings = NULL;
    EventRegistrationToken token;
    WCHAR *wfilter = NULL, *wurl = NULL;
    char filter_u8[80], label_js[128];
    const char *origin = bezel__origin();
    const char *colon = strchr(origin, ':');
    size_t slen = colon ? (size_t)(colon - origin) : 5;

    if (bz.stopping || !w || !w->active) {
        if (controller) ICoreWebView2Controller_Close(controller);
        return S_OK;
    }
    w->controller_creating = FALSE;
    if (FAILED(hr) || !controller ||
        FAILED(ICoreWebView2Controller_get_CoreWebView2(controller, &w->view)) ||
        !w->view) {
        fprintf(stderr, "bezel: could not create the web view (0x%08lx)\n",
                (unsigned long)hr);
        if (!strcmp(w->label, "main")) {
            bz.failed = TRUE;
            bz_request_stop(BEZEL_EXIT_FAILED);
        }
        return S_OK;
    }
    w->controller = controller;
    ICoreWebView2Controller_AddRef(controller);

    if (SUCCEEDED(ICoreWebView2_get_Settings(w->view, &settings)) && settings) {
        BOOL dev = bz.cfg.devtools != 0;
        ICoreWebView2Settings3 *s3 = NULL;
        ICoreWebView2Settings_put_AreDevToolsEnabled(settings, dev);
        ICoreWebView2Settings_put_AreDefaultContextMenusEnabled(settings, dev);
        ICoreWebView2Settings_put_IsStatusBarEnabled(settings, FALSE);
        ICoreWebView2Settings_put_IsZoomControlEnabled(settings, FALSE);
        ICoreWebView2Settings_put_AreHostObjectsAllowed(settings, FALSE);
        if (bezel__g.headless)
            ICoreWebView2Settings_put_AreDefaultScriptDialogsEnabled(settings, FALSE);
        /* F5, Ctrl+R, Ctrl+P ...; copy, paste, undo and the like stay. */
        if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(
                settings, &BZ_IID_ICoreWebView2Settings3, (void **)&s3)) && s3) {
            ICoreWebView2Settings3_put_AreBrowserAcceleratorKeysEnabled(s3, dev);
            ICoreWebView2Settings3_Release(s3);
        }
        ICoreWebView2Settings_Release(settings);
    }

    if (w->transparent || w->vibrancy) {
        ICoreWebView2Controller2 *c2 = NULL;
        COREWEBVIEW2_COLOR clear = { 0, 0, 0, 0 };
        if (SUCCEEDED(ICoreWebView2Controller_QueryInterface(
                controller, &BZ_IID_ICoreWebView2Controller2, (void **)&c2)) && c2) {
            ICoreWebView2Controller2_put_DefaultBackgroundColor(c2, clear);
            ICoreWebView2Controller2_Release(c2);
        }
    } else if (w->has_backdrop) {
        ICoreWebView2Controller2 *c2 = NULL;
        COREWEBVIEW2_COLOR bg = { 255, GetRValue(w->backdrop_color),
                                  GetGValue(w->backdrop_color),
                                  GetBValue(w->backdrop_color) };
        if (SUCCEEDED(ICoreWebView2Controller_QueryInterface(
                controller, &BZ_IID_ICoreWebView2Controller2, (void **)&c2)) && c2) {
            ICoreWebView2Controller2_put_DefaultBackgroundColor(c2, bg);
            ICoreWebView2Controller2_Release(c2);
        }
    }

    {
        ICoreWebView2Controller4 *c4 = NULL;
        if (SUCCEEDED(ICoreWebView2Controller_QueryInterface(
                controller, &BZ_IID_ICoreWebView2Controller4, (void **)&c4)) && c4) {
            ICoreWebView2Controller4_put_AllowExternalDrop(c4, !w->file_drops);
            ICoreWebView2Controller4_Release(c4);
        }
    }

    if (slen > 60) slen = 60;
    memcpy(filter_u8, origin, slen);
    memcpy(filter_u8 + slen, "://*", 5);
    wfilter = bz_wide(filter_u8);
    if (wfilter) {
        ICoreWebView2_AddWebResourceRequestedFilter(
            w->view, wfilter, COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
        free(wfilter);
    }

    {
        ICoreWebView2WebResourceRequestedEventHandler *h = BzResH_new(serial);
        if (h) { ICoreWebView2_add_WebResourceRequested(w->view, h, &token); IUnknown_Release((IUnknown *)h); }
    }
    {
        ICoreWebView2WebMessageReceivedEventHandler *h = BzMsgH_new(serial);
        if (h) { ICoreWebView2_add_WebMessageReceived(w->view, h, &token); IUnknown_Release((IUnknown *)h); }
    }
    {
        ICoreWebView2NavigationStartingEventHandler *h = BzNavStartH_new(serial);
        if (h) { ICoreWebView2_add_NavigationStarting(w->view, h, &token); IUnknown_Release((IUnknown *)h); }
    }
    {
        ICoreWebView2NavigationCompletedEventHandler *h = BzNavDoneH_new(serial);
        if (h) { ICoreWebView2_add_NavigationCompleted(w->view, h, &token); IUnknown_Release((IUnknown *)h); }
    }
    {
        ICoreWebView2NewWindowRequestedEventHandler *h = BzNewWinH_new(serial);
        if (h) { ICoreWebView2_add_NewWindowRequested(w->view, h, &token); IUnknown_Release((IUnknown *)h); }
    }
    {
        ICoreWebView2ProcessFailedEventHandler *h = BzProcFailH_new(serial);
        if (h) { ICoreWebView2_add_ProcessFailed(w->view, h, &token); IUnknown_Release((IUnknown *)h); }
    }
    {
        ICoreWebView2PermissionRequestedEventHandler *h = BzPermH_new(serial);
        if (h) { ICoreWebView2_add_PermissionRequested(w->view, h, &token); IUnknown_Release((IUnknown *)h); }
    }
    {
        ICoreWebView2AcceleratorKeyPressedEventHandler *h = BzKeyH_new(serial);
        if (h) { ICoreWebView2Controller_add_AcceleratorKeyPressed(controller, h, &token); IUnknown_Release((IUnknown *)h); }
    }
    if (bezel__g.headless) {
        ICoreWebView2ScriptDialogOpeningEventHandler *h = BzDlgH_new(serial);
        if (h) { ICoreWebView2_add_ScriptDialogOpening(w->view, h, &token); IUnknown_Release((IUnknown *)h); }
    }

    snprintf(label_js, sizeof label_js, "window.__bezelWindow='%s';", w->label);
    bz_add_script_win(w->view, label_js);
    bz_add_script_win(w->view, bezel__runtime_js);
    if (bezel__g.diag) bz_add_script_win(w->view, bezel__diag_js);
    if (w->overlay || w->frameless || w->borderless) {
        bz_add_script_win(
            w->view,
            "addEventListener('mousedown',function(e){"
            "if(e.button===0&&e.target&&e.target.hasAttribute&&"
            "e.target.hasAttribute('data-bezel-drag-region'))"
            "bezel.invoke('bezel.window.'+(e.detail===2?"
            "'toggleMaximize':'startDragging')).catch(console.error)});");
    }

    bz_resize_win(w);
    ICoreWebView2Controller_put_IsVisible(controller, TRUE);
    if (w->file_drops) bz_hook_drop_target(w);
    if (w->visible || bezel__g.headless)
        bz_show_win_native(w, !bezel__g.headless && w->visible);

    wurl = bz_wide(w->url ? w->url : bz.entry);
    if (!wurl || FAILED(ICoreWebView2_Navigate(w->view, wurl))) {
        fprintf(stderr, "bezel: invalid entry URL\n");
        if (!strcmp(w->label, "main")) {
            bz.failed = TRUE;
            bz_request_stop(BEZEL_EXIT_USAGE);
        }
    }
    free(wurl);
    return S_OK;
}

static void bz_create_controller(BezelWin *w)
{
    ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *h;
    HRESULT hr;
    if (!bz.env || !w || !w->active || !w->hwnd || w->controller ||
        w->controller_creating)
        return;
    h = BzCtrlH_new(w->serial);
    if (!h) return;
    w->controller_creating = TRUE;
    hr = ICoreWebView2Environment_CreateCoreWebView2Controller(
        bz.env, w->hwnd, h);
    IUnknown_Release((IUnknown *)h);
    if (FAILED(hr)) {
        w->controller_creating = FALSE;
        fprintf(stderr, "bezel: could not start web view (0x%08lx)\n",
                (unsigned long)hr);
        if (!strcmp(w->label, "main")) {
            bz.failed = TRUE;
            bz_request_stop(BEZEL_EXIT_FAILED);
        }
    }
}

static HRESULT STDMETHODCALLTYPE bz_on_env_QI(
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *self,
    REFIID riid, void **out)
{
    return bz_qi(self, riid,
                 &BZ_IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
                 out);
}
static ULONG STDMETHODCALLTYPE bz_on_env_AddRef(
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *self) { (void)self; return 2; }
static ULONG STDMETHODCALLTYPE bz_on_env_Release(
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *self) { (void)self; return 1; }
static HRESULT STDMETHODCALLTYPE bz_on_env_Invoke(
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *self,
    HRESULT hr, ICoreWebView2Environment *environment)
{
    int i;
    (void)self;
    if (bz.stopping) return S_OK;
    if (SUCCEEDED(hr) && environment) {
        bz.env = environment;
        ICoreWebView2Environment_AddRef(environment);
        for (i = 0; i < BZ_MAX_WINDOWS; i++)
            if (bz.wins[i].active) bz_create_controller(&bz.wins[i]);
        return S_OK;
    }
    bz_report_missing_webview2(hr);
    bz.failed = TRUE;
    bz_request_stop(BEZEL_EXIT_FAILED);
    return S_OK;
}
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandlerVtbl bz_on_env_vtbl = {
    .QueryInterface = bz_on_env_QI,
    .AddRef = bz_on_env_AddRef,
    .Release = bz_on_env_Release,
    .Invoke = bz_on_env_Invoke,
};
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler bz_on_environment = {
    &bz_on_env_vtbl
};

/* ---- Window options validation, monitors & state ----------------------- */

static BOOL bz_material_valid(const char *m)
{
    static const char *const list[] = {
        "titlebar", "selection", "menu", "popover", "sidebar", "headerView",
        "sheet", "windowBackground", "hudWindow", "fullScreenUI", "tooltip",
        "contentBackground", "underWindowBackground", "underPageBackground"
    };
    size_t i;
    if (!m) return FALSE;
    for (i = 0; i < ARRAYSIZE(list); i++)
        if (!strcmp(m, list[i])) return TRUE;
    return FALSE;
}

static BOOL bz_material_state_valid(const char *s)
{
    return s && (!strcmp(s, "followsWindow") || !strcmp(s, "active") ||
                 !strcmp(s, "inactive"));
}

static const char *bz_option_problem(const char *o)
{
    double level;
    char *s;
    if (!o || !*o) return NULL;
    if (!bezel__json_valid(o)) return "invalid options JSON";
    if (bz_json_num(o, "level", &level) && !(level >= 0.0 && level <= 25.0))
        return "level is a number from 0 to 25";
    s = bezel__json_get_string(o, "vibrancy");
    if (s) {
        BOOL ok = bz_material_valid(s);
        free(s);
        if (!ok) return "unknown window material";
    }
    s = bezel__json_get_string(o, "vibrancyState");
    if (s) {
        BOOL ok = bz_material_state_valid(s);
        free(s);
        if (!ok) return "vibrancyState is followsWindow, active or inactive";
    }
    return NULL;
}

typedef struct BezelMonInfo {
    HMONITOR hmon;
    RECT rect;
    RECT work;
    int dpi;
    BOOL primary;
    char name[64];
} BezelMonInfo;

typedef struct BezelMonList {
    BezelMonInfo items[16];
    int count;
} BezelMonList;

static BOOL CALLBACK bz_enum_mon_cb(HMONITOR hmon, HDC dc, LPRECT r, LPARAM lp)
{
    BezelMonList *list = (BezelMonList *)lp;
    MONITORINFOEXW mi;
    (void)dc;
    (void)r;
    if (list->count >= 16) return FALSE;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(hmon, (MONITORINFO *)&mi)) {
        BezelMonInfo *m = &list->items[list->count++];
        char *u8 = bz_utf8(mi.szDevice);
        m->hmon = hmon;
        m->rect = mi.rcMonitor;
        m->work = mi.rcWork;
        m->dpi = bz_dpi_for_monitor(hmon);
        m->primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
        snprintf(m->name, sizeof m->name, "%s", u8 ? u8 : "");
        free(u8);
    }
    return TRUE;
}

static void bz_get_monitors(BezelMonList *list)
{
    int i;
    memset(list, 0, sizeof *list);
    EnumDisplayMonitors(NULL, NULL, bz_enum_mon_cb, (LPARAM)list);
    if (list->count == 0) {
        BezelMonInfo *m = &list->items[0];
        m->rect.right = GetSystemMetrics(SM_CXSCREEN);
        m->rect.bottom = GetSystemMetrics(SM_CYSCREEN);
        if (m->rect.right <= 0) m->rect.right = 1920;
        if (m->rect.bottom <= 0) m->rect.bottom = 1080;
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &m->work, 0);
        if (m->work.right <= m->work.left) m->work = m->rect;
        m->dpi = bz_dpi_for_hwnd(NULL);
        m->primary = TRUE;
        snprintf(m->name, sizeof m->name, "DISPLAY1");
        list->count = 1;
    }
    /* Ensure primary monitor is index 0, matching macOS screens.firstObject. */
    for (i = 1; i < list->count; i++) {
        if (list->items[i].primary) {
            BezelMonInfo tmp = list->items[0];
            list->items[0] = list->items[i];
            list->items[i] = tmp;
            break;
        }
    }
}

static void bz_buf_monitor(BezelBuf *b, const BezelMonInfo *m, BOOL include_current,
                           BOOL is_current)
{
    double scale = (m->dpi > 0 ? m->dpi : 96) / 96.0;
    char num[256];
    bezel__buf_str(b, "{\"x\":");
    snprintf(num, sizeof num, "%.2f,\"y\":%.2f,\"width\":%.2f,\"height\":%.2f,\"name\":",
             m->rect.left / scale, m->rect.top / scale,
             (m->rect.right - m->rect.left) / scale,
             (m->rect.bottom - m->rect.top) / scale);
    bezel__buf_str(b, num);
    bezel__buf_json_str(b, m->name);
    snprintf(num, sizeof num,
             ",\"workArea\":{\"x\":%.2f,\"y\":%.2f,\"width\":%.2f,\"height\":%.2f}"
             ",\"scaleFactor\":%.4f,\"primary\":%s",
             m->work.left / scale, m->work.top / scale,
             (m->work.right - m->work.left) / scale,
             (m->work.bottom - m->work.top) / scale,
             scale, m->primary ? "true" : "false");
    bezel__buf_str(b, num);
    if (include_current) {
        bezel__buf_str(b, ",\"current\":");
        bezel__buf_str(b, is_current ? "true" : "false");
    }
    bezel__buf_str(b, "}");
}

static char *bz_monitors_json(BezelWin *w)
{
    BezelMonList list;
    BezelBuf b = { NULL, 0, 0, 0 };
    HMONITOR cur = w && w->hwnd ? MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTONEAREST)
                                : NULL;
    int i;
    bz_get_monitors(&list);
    bezel__buf_str(&b, "[");
    for (i = 0; i < list.count; i++) {
        if (i > 0) bezel__buf_str(&b, ",");
        bz_buf_monitor(&b, &list.items[i], TRUE,
                       cur ? list.items[i].hmon == cur : i == 0);
    }
    bezel__buf_str(&b, "]");
    return bezel__buf_take(&b);
}

static char *bz_state_json(BezelWin *w)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    RECT outer = { 0, 0, 0, 0 }, inner = { 0, 0, 0, 0 };
    WCHAR wtitle[512];
    char *title = NULL;
    double scale = (w->dpi > 0 ? w->dpi : 96) / 96.0;
    BezelMonList mons;
    HMONITOR cur;
    const BezelMonInfo *mon = NULL;
    int i;
    char num[512];
    BOOL is_max, is_min, is_focused;

    if (w->hwnd) {
        GetWindowRect(w->hwnd, &outer);
        GetClientRect(w->hwnd, &inner);
        if (GetWindowTextW(w->hwnd, wtitle, ARRAYSIZE(wtitle)) >= 0)
            title = bz_utf8(wtitle);
    }
    bz_get_monitors(&mons);
    cur = w->hwnd ? MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTONEAREST) : NULL;
    for (i = 0; i < mons.count; i++) {
        if (mons.items[i].hmon == cur) { mon = &mons.items[i]; break; }
    }
    if (!mon) mon = &mons.items[0];

    is_min = bezel__g.headless ? w->minimized : (w->hwnd && IsIconic(w->hwnd));
    is_max = (bezel__g.headless || w->frameless || w->borderless)
                 ? w->maximized
                 : (w->hwnd && IsZoomed(w->hwnd));
    is_focused = bezel__g.headless ? w->focused
                                   : (w->hwnd && GetForegroundWindow() == w->hwnd);

    bezel__buf_str(&b, "{\"label\":");
    bezel__buf_json_str(&b, w->label);
    bezel__buf_str(&b, ",\"title\":");
    bezel__buf_json_str(&b, title ? title : "");
    bezel__buf_str(&b, ",\"url\":");
    bezel__buf_json_str(&b, w->url ? w->url : "");
    snprintf(num, sizeof num,
             ",\"x\":%.2f,\"y\":%.2f,\"width\":%.2f,\"height\":%.2f"
             ",\"outerWidth\":%.2f,\"outerHeight\":%.2f,\"scaleFactor\":%.4f"
             ",\"visible\":%s,\"focused\":%s,\"minimized\":%s,\"maximized\":%s"
             ",\"fullscreen\":%s,\"alwaysOnTop\":%s,\"level\":%d"
             ",\"vibrancy\":%s,\"closeGuard\":%s,\"theme\":\"%s\""
             ",\"titleBarInset\":0,\"monitor\":",
             outer.left / scale, outer.top / scale,
             (inner.right - inner.left) / scale,
             (inner.bottom - inner.top) / scale,
             (outer.right - outer.left) / scale,
             (outer.bottom - outer.top) / scale,
             scale,
             w->visible ? "true" : "false",
             is_focused ? "true" : "false",
             is_min ? "true" : "false",
             is_max ? "true" : "false",
             w->fullscreen ? "true" : "false",
             w->always_on_top ? "true" : "false",
             w->level,
             w->vibrancy ? "true" : "false",
             w->close_guard ? "true" : "false",
             w->current_theme == 2 ? "dark" : "light");
    bezel__buf_str(&b, num);
    bz_buf_monitor(&b, mon, FALSE, FALSE);
    if (w->vibrancy && w->material[0]) {
        bezel__buf_str(&b, ",\"material\":");
        bezel__buf_json_str(&b, w->material);
    }
    bezel__buf_str(&b, "}");
    free(title);
    return bezel__buf_take(&b);
}

/* A new window that is larger than the screen gets as small as the screen, or as its own smallest size. */
static void bz_fit_win(BezelWin *w)
{
    MONITORINFO mi;
    RECT outer;
    int ow, oh, most_w, most_h;
    if (!w->resizable) return;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
    GetWindowRect(w->hwnd, &outer);
    ow = outer.right - outer.left;
    oh = outer.bottom - outer.top;
    most_w = mi.rcWork.right - mi.rcWork.left;
    most_h = mi.rcWork.bottom - mi.rcWork.top;
    if (ow <= most_w && oh <= most_h) return;
    SetWindowPos(w->hwnd, NULL, 0, 0, ow < most_w ? ow : most_w, oh < most_h ? oh : most_h,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void bz_center_win(BezelWin *w)
{
    BezelMonList mons;
    RECT outer, work;
    int ow, oh, x, y;
    if (!w || !w->hwnd) return;
    bz_get_monitors(&mons);
    work = mons.items[0].work;
    GetWindowRect(w->hwnd, &outer);
    ow = outer.right - outer.left;
    oh = outer.bottom - outer.top;
    x = work.left + ((work.right - work.left) - ow) / 2;
    y = work.top + ((work.bottom - work.top) - oh) / 2;
    /* The title bar of a window larger than the screen stays on it. */
    if (x < work.left) x = work.left;
    if (y < work.top) y = work.top;
    SetWindowPos(w->hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static char *bz_resolve_relative_url(const char *rel)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    if (!rel || !*rel) return bezel__strdup(bz.entry ? bz.entry : "bezel://app/index.html");
    if (strstr(rel, "://")) return bezel__strdup(rel);
    bezel__buf_str(&b, bezel__origin());
    if (rel[0] != '/') bezel__buf_str(&b, "/");
    bezel__buf_str(&b, rel);
    return bezel__buf_take(&b);
}

static const char *bz_create_window(const char *label, const BezelWindowConfig *cfg,
                                    const char *options_json)
{
    BezelWin *w;
    DWORD style, ex_style = 0;
    RECT frame;
    double width, height, min_w, min_h, x, y, level;
    BOOL has_pos = FALSE, want_center = FALSE, want_visible = TRUE, want_focus = TRUE;
    BOOL resizable, frameless, borderless, transparent, overlay;
    char *title_s = NULL, *url_s = NULL, *theme_s = NULL, *tb_s = NULL, *vib_s = NULL;
    WCHAR *wtitle;
    int dpi;
    BOOL is_main = !strcmp(label, "main");
    const char *prob = bz_option_problem(options_json);

    if (prob) return prob;
    if (!bezel__label_valid(label)) return "bad window label";
    if (bz_win_by_label(label)) return "a window with this label is open";

    width = cfg && cfg->width > 0 ? cfg->width : (is_main ? 1024 : 800);
    height = cfg && cfg->height > 0 ? cfg->height : (is_main ? 720 : 600);
    min_w = cfg && cfg->min_w > 0 ? cfg->min_w : 0;
    min_h = cfg && cfg->min_h > 0 ? cfg->min_h : 0;
    resizable = cfg ? (cfg->resizable != 0) : TRUE;
    frameless = cfg ? (cfg->frameless != 0) : FALSE;
    borderless = FALSE;
    transparent = cfg ? (cfg->transparent != 0) : FALSE;
    overlay = FALSE;

    if (options_json && *options_json) {
        bz_json_num(options_json, "width", &width);
        bz_json_num(options_json, "height", &height);
        bz_json_num(options_json, "minWidth", &min_w);
        bz_json_num(options_json, "minHeight", &min_h);
        resizable = bz_json_bool(options_json, "resizable", resizable);
        borderless = bz_json_bool(options_json, "borderless", FALSE);
        frameless = bz_json_bool(options_json, "frameless", frameless) && !borderless;
        transparent = bz_json_bool(options_json, "transparent", transparent);
        want_center = bz_json_bool(options_json, "center", FALSE);
        want_visible = bz_json_bool(options_json, "visible", TRUE);
        want_focus = bz_json_bool(options_json, "focus", TRUE);
        if (bz_json_num(options_json, "x", &x) && bz_json_num(options_json, "y", &y))
            has_pos = TRUE;
        tb_s = bezel__json_get_string(options_json, "titleBar");
        if (tb_s && !strcmp(tb_s, "overlay")) overlay = TRUE;
        free(tb_s);
        title_s = bezel__json_get_string(options_json, "title");
        url_s = bezel__json_get_string(options_json, "url");
        theme_s = bezel__json_get_string(options_json, "theme");
        vib_s = bezel__json_get_string(options_json, "vibrancy");
    }

    if (width < 1 || height < 1 || width > 16384 || height > 16384) {
        free(title_s); free(url_s); free(theme_s); free(vib_s);
        return "invalid window size";
    }

    if (!is_main) {
        char *resolved = bz_resolve_relative_url(url_s ? url_s : "index.html");
        free(url_s);
        url_s = resolved;
        if (!url_s || !bezel__origin_trusted(url_s)) {
            free(title_s); free(url_s); free(theme_s); free(vib_s);
            return "a window can only load the app's own pages";
        }
    } else if (!url_s) {
        url_s = bezel__strdup(bz.entry);
    }

    w = bz_win_alloc(label);
    if (!w) {
        free(title_s); free(url_s); free(theme_s); free(vib_s);
        return "too many windows";
    }
    w->url = url_s;
    w->options_json = options_json ? bezel__strdup(options_json) : NULL;
    w->resizable = resizable;
    w->frameless = frameless;
    w->borderless = borderless;
    w->transparent = transparent;
    w->overlay = overlay;
    w->min_w = (int)min_w;
    w->min_h = (int)min_h;
    w->close_guard = bz_json_bool(options_json, "closeGuard", FALSE);
    w->file_drops = bz_json_bool(options_json, "fileDrops", FALSE);
    w->skip_taskbar = bz_json_bool(options_json, "skipTaskbar", bz.no_dock);
    w->always_on_top = bz_json_bool(options_json, "alwaysOnTop", FALSE);
    w->level = w->always_on_top ? 3 : 0;
    if (bz_json_num(options_json, "level", &level)) {
        w->level = (int)level;
        if (w->level >= 3) w->always_on_top = TRUE;
    }
    if (vib_s || bz_json_bool(options_json, "vibrancy", cfg && cfg->vibrancy)) {
        w->vibrancy = TRUE;
        snprintf(w->material, sizeof w->material, "%s",
                 vib_s ? vib_s : "underWindowBackground");
        {
            char *vs = bezel__json_get_string(options_json, "vibrancyState");
            snprintf(w->material_state, sizeof w->material_state, "%s",
                     vs ? vs : "followsWindow");
            free(vs);
        }
    }
    free(vib_s);

    if (theme_s) {
        if (!strcmp(theme_s, "dark")) w->theme_override = 2;
        else if (!strcmp(theme_s, "light")) w->theme_override = 1;
        free(theme_s);
    }

    dpi = bz_dpi_for_hwnd(NULL);
    w->dpi = dpi;

    if (bezel__g.headless) {
        style = WS_POPUP;
        ex_style = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
                   WS_EX_NOACTIVATE;
    } else if (borderless) {
        style = WS_POPUP;
    } else if (frameless) {
        style = WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU;
        if (resizable) style |= WS_THICKFRAME | WS_MAXIMIZEBOX;
    } else {
        style = WS_OVERLAPPEDWINDOW;
        if (!resizable) style &= ~(DWORD)(WS_THICKFRAME | WS_MAXIMIZEBOX);
    }
    if (!bezel__g.headless) {
        if (w->skip_taskbar) ex_style |= WS_EX_TOOLWINDOW;
        if (w->always_on_top) ex_style |= WS_EX_TOPMOST;
    }

    frame.left = 0;
    frame.top = 0;
    frame.right = bz_px((int)width, dpi);
    frame.bottom = bz_px((int)height, dpi);
    bz_adjust_rect_dpi(&frame, style, FALSE, ex_style, dpi);

    wtitle = bz_wide(title_s ? title_s
                             : (cfg && cfg->title && *cfg->title ? cfg->title : "Bezel"));
    free(title_s);

    w->hwnd = CreateWindowExW(
        ex_style, BZ_WIN_CLASS, wtitle ? wtitle : L"Bezel", style,
        has_pos ? bz_px((int)x, dpi) : (bezel__g.headless ? 0 : CW_USEDEFAULT),
        has_pos ? bz_px((int)y, dpi) : (bezel__g.headless ? 0 : CW_USEDEFAULT),
        frame.right - frame.left, frame.bottom - frame.top,
        NULL, NULL, GetModuleHandleW(NULL), w);
    free(wtitle);
    if (!w->hwnd) {
        w->active = FALSE;
        free(w->url);
        free(w->options_json);
        return "could not create window";
    }

    w->dpi = bz_dpi_for_hwnd(w->hwnd);
    if (bezel__g.headless) SetLayeredWindowAttributes(w->hwnd, 0, 0, LWA_ALPHA);
    if (!has_pos && !bezel__g.headless) bz_fit_win(w);
    if (!has_pos && want_center) bz_center_win(w);

    /* Apply theme and dark title bar immediately. */
    bz_apply_theme(w, FALSE);
    if (w->vibrancy) bz_apply_dwm_backdrop(w->hwnd, TRUE, w->material);

    /* Early background colour from page HTML/CSS to prevent white flash. */
    if (is_main && !bezel__g.headless && !w->transparent && !w->vibrancy) {
        unsigned char rgb[3];
        if (bezel__page_background(w->url, w->current_theme == 2, rgb)) {
            w->has_backdrop = TRUE;
            w->backdrop_color = RGB(rgb[0], rgb[1], rgb[2]);
            w->backdrop_brush = CreateSolidBrush(w->backdrop_color);
        }
    }

    if (w->file_drops) bz_hook_drop_target(w);

    if (is_main && bz.menu_count > 0 && !bezel__g.headless && !w->frameless &&
        !w->borderless)
        bz_rebuild_menus();

    w->visible = want_visible;
    if (want_visible && !bezel__g.headless)
        bz_show_win_native(w, want_focus);
    else if (bezel__g.headless)
        bz_show_win_native(w, FALSE);

    if (bz.env) bz_create_controller(w);
    return NULL;
}

static BOOL bz_may_close(BezelWin *w)
{
    uint32_t serial;
    if (!w || !w->active) return TRUE;
    serial = w->serial;
    if (bz_tell_app(w->label, "close-requested", "{}")) return FALSE;
    w = bz_win_by_serial(serial);
    if (!w) return FALSE; /* the app has closed it itself */
    if (w->close_guard) {
        if (w->view && (bezel__caps_for(w->label) & BEZEL_CAP_WINDOW_CONTROL)) {
            char *js = bezel__event_js("bezel:close-requested", "{}");
            if (js) {
                bz_exec_win(w, js);
                bezel_free(js);
            }
        }
        return FALSE;
    }
    return TRUE;
}

static void bz_destroy_win(BezelWin *w)
{
    BOOL is_main;
    if (!w || !w->active || w->closing_now) return;
    w->closing_now = TRUE;
    is_main = !strcmp(w->label, "main");
    bz_drop_blobs(w->serial);
    if (w->drop_child_hwnd && IsWindow(w->drop_child_hwnd))
        RevokeDragDrop(w->drop_child_hwnd);
    if (w->hwnd && w->drop_target) RevokeDragDrop(w->hwnd);
    if (w->drop_target) {
        bz_drop_Release(&w->drop_target->iface);
        w->drop_target = NULL;
    }
    w->drop_child_hwnd = NULL;
    if (w->controller) {
        ICoreWebView2Controller_Close(w->controller);
        ICoreWebView2Controller_Release(w->controller);
        w->controller = NULL;
    }
    if (w->view) {
        ICoreWebView2_Release(w->view);
        w->view = NULL;
    }
    if (w->backdrop_brush) {
        DeleteObject(w->backdrop_brush);
        w->backdrop_brush = NULL;
    }
    if (w->hwnd && IsWindow(w->hwnd)) {
        HWND h = w->hwnd;
        w->hwnd = NULL;
        DestroyWindow(h);
    }
    free(w->url);
    free(w->options_json);
    w->url = NULL;
    w->options_json = NULL;
    w->active = FALSE;
    bz_tell_app(w->label, "closed", "{}");
    if (is_main && !bz.stopping) bz_shutdown(bz.exit_code);
}

static char *bz_window_op_main(const char *label, const char *op,
                               const char *args_json)
{
    BezelWin *w;
    double x = 0, y = 0, width = 0, height = 0;
    BOOL value = bz_json_bool(args_json, "value", TRUE);

    if (!op) return bezel_ipc_error("unknown window operation");
    if (!strcmp(op, "open")) {
        const char *prob = bz_create_window(label ? label : "", NULL, args_json);
        return prob ? bezel_ipc_error(prob) : NULL;
    }
    if (!strcmp(op, "list")) {
        BezelBuf b = { NULL, 0, 0, 0 };
        int i, n = 0;
        bezel__buf_str(&b, "[");
        for (i = 0; i < BZ_MAX_WINDOWS; i++) {
            if (bz.wins[i].active) {
                if (n++) bezel__buf_str(&b, ",");
                bezel__buf_json_str(&b, bz.wins[i].label);
            }
        }
        bezel__buf_str(&b, "]");
        return bezel__buf_take(&b);
    }
    if (!strcmp(op, "monitors"))
        return bz_monitors_json(bz_win_by_label(label));

    w = bz_win_by_label(label);
    if (!w) return bezel_ipc_error("no window with this label");

    if (!strcmp(op, "state")) return bz_state_json(w);
    if (!strcmp(op, "setTitle")) {
        char *t = bezel__json_get_string(args_json, "title");
        WCHAR *wt;
        if (!t) return bezel_ipc_error("expected {title: string}");
        wt = bz_wide(t);
        free(t);
        if (wt && w->hwnd) SetWindowTextW(w->hwnd, wt);
        free(wt);
        return NULL;
    }
    if (!strcmp(op, "show")) {
        bz_show_win_native(w, bz_json_bool(args_json, "focus", FALSE));
        return NULL;
    }
    if (!strcmp(op, "hide")) {
        w->visible = FALSE;
        if (!bezel__g.headless && w->hwnd) ShowWindow(w->hwnd, SW_HIDE);
        return NULL;
    }
    if (!strcmp(op, "focus")) {
        bz_show_win_native(w, TRUE);
        if (bezel__g.headless) w->focused = TRUE;
        return NULL;
    }
    if (!strcmp(op, "close")) {
        if (bz_may_close(w)) bz_destroy_win(w);
        return NULL;
    }
    if (!strcmp(op, "destroy")) {
        bz_destroy_win(w);
        return NULL;
    }
    if (!strcmp(op, "minimize") || !strcmp(op, "unminimize")) {
        w->minimized = !strcmp(op, "minimize");
        if (!bezel__g.headless && w->hwnd)
            ShowWindow(w->hwnd, w->minimized ? SW_MINIMIZE : SW_RESTORE);
        return NULL;
    }
    if (!strcmp(op, "maximize") || !strcmp(op, "unmaximize") ||
        !strcmp(op, "toggleMaximize")) {
        BOOL plain = bezel__g.headless || w->frameless || w->borderless;
        BOOL now = plain ? w->maximized : (w->hwnd && IsZoomed(w->hwnd));
        BOOL want = !strcmp(op, "toggleMaximize") ? !now : !strcmp(op, "maximize");
        if (want == now) return NULL;
        if (!plain && w->hwnd) {
            w->maximized = want;
            ShowWindow(w->hwnd, want ? SW_MAXIMIZE : SW_RESTORE);
        } else if (w->hwnd) {
            if (want) {
                HMONITOR hmon = MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi;
                memset(&mi, 0, sizeof mi);
                mi.cbSize = sizeof mi;
                GetWindowRect(w->hwnd, &w->restore_rect);
                w->maximized = TRUE;
                if (GetMonitorInfoW(hmon, &mi)) {
                    SetWindowPos(w->hwnd, NULL, mi.rcWork.left, mi.rcWork.top,
                                 mi.rcWork.right - mi.rcWork.left,
                                 mi.rcWork.bottom - mi.rcWork.top,
                                 SWP_NOZORDER | SWP_NOACTIVATE);
                }
            } else {
                w->maximized = FALSE;
                SetWindowPos(w->hwnd, NULL, w->restore_rect.left, w->restore_rect.top,
                             w->restore_rect.right - w->restore_rect.left,
                             w->restore_rect.bottom - w->restore_rect.top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
        return NULL;
    }
    if (!strcmp(op, "setFullscreen")) {
        if (value == w->fullscreen) return NULL;
        w->fullscreen = value;
        if (!bezel__g.headless && w->hwnd) {
            if (value) {
                HMONITOR hmon = MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi;
                memset(&mi, 0, sizeof mi);
                mi.cbSize = sizeof mi;
                w->restore_style = (DWORD)GetWindowLongPtrW(w->hwnd, GWL_STYLE);
                w->restore_ex_style = (DWORD)GetWindowLongPtrW(w->hwnd, GWL_EXSTYLE);
                GetWindowRect(w->hwnd, &w->restore_rect);
                SetWindowLongPtrW(w->hwnd, GWL_STYLE,
                                  (LONG_PTR)(w->restore_style & ~(DWORD)(WS_CAPTION | WS_THICKFRAME)));
                if (GetMonitorInfoW(hmon, &mi)) {
                    SetWindowPos(w->hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                                 mi.rcMonitor.right - mi.rcMonitor.left,
                                 mi.rcMonitor.bottom - mi.rcMonitor.top,
                                 SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
                }
            } else {
                SetWindowLongPtrW(w->hwnd, GWL_STYLE, (LONG_PTR)w->restore_style);
                SetWindowLongPtrW(w->hwnd, GWL_EXSTYLE, (LONG_PTR)w->restore_ex_style);
                SetWindowPos(w->hwnd, NULL, w->restore_rect.left, w->restore_rect.top,
                             w->restore_rect.right - w->restore_rect.left,
                             w->restore_rect.bottom - w->restore_rect.top,
                             SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            }
        }
        return NULL;
    }
    if (!strcmp(op, "setSize") || !strcmp(op, "setMinSize")) {
        if (!bz_json_num(args_json, "width", &width) ||
            !bz_json_num(args_json, "height", &height) ||
            width < 1 || height < 1 || width > 16384 || height > 16384)
            return bezel_ipc_error("expected {width, height}");
        if (!strcmp(op, "setMinSize")) {
            w->min_w = (int)width;
            w->min_h = (int)height;
        } else if (w->hwnd) {
            RECT r = { 0, 0, bz_px((int)width, w->dpi), bz_px((int)height, w->dpi) };
            BOOL has_menu = GetMenu(w->hwnd) != NULL;
            bz_adjust_rect_dpi(&r, (DWORD)GetWindowLongPtrW(w->hwnd, GWL_STYLE),
                               has_menu,
                               (DWORD)GetWindowLongPtrW(w->hwnd, GWL_EXSTYLE), w->dpi);
            SetWindowPos(w->hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
                         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return NULL;
    }
    if (!strcmp(op, "setPosition")) {
        if (!bz_json_num(args_json, "x", &x) || !bz_json_num(args_json, "y", &y))
            return bezel_ipc_error("expected {x, y}");
        if (w->hwnd)
            SetWindowPos(w->hwnd, NULL, bz_px((int)x, w->dpi), bz_px((int)y, w->dpi),
                         0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        return NULL;
    }
    if (!strcmp(op, "center")) {
        bz_center_win(w);
        return NULL;
    }
    if (!strcmp(op, "setAlwaysOnTop")) {
        w->always_on_top = value;
        w->level = value ? 3 : 0;
        if (!bezel__g.headless && w->hwnd)
            SetWindowPos(w->hwnd, value ? HWND_TOPMOST : HWND_NOTOPMOST,
                         0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return NULL;
    }
    if (!strcmp(op, "setTheme")) {
        char *t = bezel__json_get_string(args_json, "value");
        if (!t) w->theme_override = 0;
        else if (!strcmp(t, "dark")) w->theme_override = 2;
        else w->theme_override = 1;
        free(t);
        bz_apply_theme(w, TRUE);
        return NULL;
    }
    if (!strcmp(op, "setVibrancy")) {
        char *mat = bezel__json_get_string(args_json, "value");
        char *st = bezel__json_get_string(args_json, "state");
        if (mat && !bz_material_valid(mat)) {
            free(mat); free(st);
            return bezel_ipc_error("unknown window material");
        }
        if (st && !bz_material_state_valid(st)) {
            free(mat); free(st);
            return bezel_ipc_error("state is followsWindow, active or inactive");
        }
        if (mat) snprintf(w->material, sizeof w->material, "%s", mat);
        else if (!w->material[0]) snprintf(w->material, sizeof w->material, "underWindowBackground");
        if (st) snprintf(w->material_state, sizeof w->material_state, "%s", st);
        w->vibrancy = mat ? TRUE : value;
        free(mat); free(st);
        bz_apply_dwm_backdrop(w->hwnd, w->vibrancy, w->material);
        return NULL;
    }
    if (!strcmp(op, "setCloseGuard")) {
        w->close_guard = value;
        return NULL;
    }
    if (!strcmp(op, "startDragging")) {
        if (!bezel__g.headless && w->hwnd && (GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
            ReleaseCapture();
            SendMessageW(w->hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        }
        return NULL;
    }
    return bezel_ipc_error("unknown window operation");
}

/* ---- Window procedures ------------------------------------------------- */

static void bz_run_shutdown_hook(void)
{
    if (bz.shutdown_hook) {
        void (*fn)(void *) = bz.shutdown_hook;
        void *ctx = bz.shutdown_ctx;
        bz.shutdown_hook = NULL;
        bz.shutdown_ctx = NULL;
        fn(ctx);
    }
}

static void bz_shutdown(int code)
{
    int i;
    if (bz.stopping) return;
    bz.stopping = TRUE;
    bz.exit_code = code;
    bz_run_shutdown_hook();
    bz_tray_remove();
    for (i = 0; i < BZ_MAX_WINDOWS; i++)
        if (bz.wins[i].active) bz_destroy_win(&bz.wins[i]);
    PostQuitMessage(0);
}

static LRESULT CALLBACK bz_wndproc(HWND hwnd, UINT message, WPARAM wparam,
                                   LPARAM lparam)
{
    BezelWin *w;
    if (message == WM_NCCREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lparam;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    w = (BezelWin *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (message) {
    case WM_ERASEBKGND:
        if (w && w->has_backdrop && w->backdrop_brush) {
            RECT r;
            GetClientRect(hwnd, &r);
            FillRect((HDC)wparam, &r, w->backdrop_brush);
            return 1;
        }
        break;
    case WM_SIZE:
        if (w && w->active) {
            bz_resize_win(w);
            if (wparam != SIZE_MINIMIZED) {
                char json[96];
                snprintf(json, sizeof json, "{\"width\":%.2f,\"height\":%.2f}",
                         bz_logical(LOWORD(lparam), w->dpi),
                         bz_logical(HIWORD(lparam), w->dpi));
                bz_win_event(w, "resize", json);
            }
        }
        return 0;
    case WM_MOVE:
        if (w && w->active && !IsIconic(hwnd)) {
            RECT r;
            char json[96];
            if (GetWindowRect(hwnd, &r)) {
                snprintf(json, sizeof json, "{\"x\":%.2f,\"y\":%.2f}",
                         bz_logical(r.left, w->dpi), bz_logical(r.top, w->dpi));
                bz_win_event(w, "move", json);
            }
        }
        return 0;
    case WM_ACTIVATE:
        if (w && w->active) {
            BOOL active = LOWORD(wparam) != WA_INACTIVE;
            w->focused = active;
            bz_win_event(w, active ? "focus" : "blur", "{}");
        }
        return 0;
    case WM_SETFOCUS:
        if (w && w->controller)
            ICoreWebView2Controller_MoveFocus(
                w->controller, COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        return 0;
    case WM_GETMINMAXINFO:
        if (w && (w->min_w > 0 || w->min_h > 0)) {
            MINMAXINFO *info = (MINMAXINFO *)lparam;
            RECT frame = { 0, 0, bz_px(w->min_w > 0 ? w->min_w : 1, w->dpi),
                           bz_px(w->min_h > 0 ? w->min_h : 1, w->dpi) };
            bz_adjust_rect_dpi(&frame, (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE),
                               GetMenu(hwnd) != NULL,
                               (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE), w->dpi);
            info->ptMinTrackSize.x = frame.right - frame.left;
            info->ptMinTrackSize.y = frame.bottom - frame.top;
        }
        return 0;
    case WM_DPICHANGED: {
        const RECT *suggested = (const RECT *)lparam;
        if (w) w->dpi = HIWORD(wparam);
        SetWindowPos(hwnd, NULL, suggested->left, suggested->top,
                     suggested->right - suggested->left,
                     suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lparam && !lstrcmpiW((LPCWSTR)lparam, L"ImmersiveColorSet")) {
            int i;
            for (i = 0; i < BZ_MAX_WINDOWS; i++)
                if (bz.wins[i].active) bz_apply_theme(&bz.wins[i], TRUE);
        }
        return 0;
    case WM_COMMAND: {
        WORD id = LOWORD(wparam);
        if (id >= BZ_MENU_CMD_BASE && id < BZ_MENU_CMD_BASE + bz.menu_count) {
            const BezelMenuSpec *ms = &bz.menu_items[id - BZ_MENU_CMD_BASE];
            BezelBuf j = { NULL, 0, 0, 0 };
            bezel__buf_str(&j, "{\"id\":");
            bezel__buf_json_str(&j, ms->id);
            bezel__buf_str(&j, "}");
            if (j.p) {
                bz_win_event(w ? w : bz_win_by_label("main"), "menu", j.p);
                free(j.p);
            }
            return 0;
        }
        break;
    }
    case WM_QUERYENDSESSION: {
        BezelWin *main_win = bz_win_by_label("main");
        if (bz.window_handler &&
            bz.window_handler("main", "quit-requested", "{\"session\":true}",
                              bz.window_ctx)) {
            if (main_win && main_win->hwnd) {
                HMODULE user32 = GetModuleHandleW(L"user32.dll");
                if (user32) {
                    typedef BOOL(WINAPI *BlockFn)(HWND, LPCWSTR);
                    BlockFn fn = (BlockFn)(void (*)(void))GetProcAddress(
                        user32, "ShutdownBlockReasonCreate");
                    if (fn) fn(main_win->hwnd, L"Finishing cleanup");
                }
            }
            return FALSE;
        }
        return TRUE;
    }
    case WM_CLOSE:
        if (w && w->active) {
            if (bz_may_close(w)) {
                int act = 0, j;
                for (j = 0; j < BZ_MAX_WINDOWS; j++) if (bz.wins[j].active) act++;
                if (act <= 1) bz_run_shutdown_hook();
                bz_destroy_win(w);
            }
            return 0;
        }
        break;
    case WM_DESTROY:
        if (w && w->active && !w->closing_now) bz_destroy_win(w);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

/* ---- Menus & Accelerators ---------------------------------------------- */

static BOOL bz_parse_accel(const char *accel, WORD *out_vk, BYTE *out_fvirt)
{
    char copy[128], *p, *tok;
    BOOL has_key = FALSE;
    *out_vk = 0;
    *out_fvirt = FVIRTKEY;
    if (!accel || !*accel) return TRUE;
    if (strlen(accel) >= sizeof copy) return FALSE;
    strcpy(copy, accel);
    for (p = copy; *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);

    for (tok = copy; tok && *tok;) {
        char *plus = strchr(tok, '+');
        if (plus) *plus++ = 0;
        if (has_key) return FALSE;
        if (!strcmp(tok, "cmdorctrl") || !strcmp(tok, "ctrl") ||
            !strcmp(tok, "control") || !strcmp(tok, "cmd") ||
            !strcmp(tok, "command") || !strcmp(tok, "super")) {
            *out_fvirt |= FCONTROL;
        } else if (!strcmp(tok, "shift")) {
            *out_fvirt |= FSHIFT;
        } else if (!strcmp(tok, "alt") || !strcmp(tok, "option")) {
            *out_fvirt |= FALT;
        } else {
            has_key = TRUE;
            if (strlen(tok) == 1) {
                char c = tok[0];
                if (c >= 'a' && c <= 'z') *out_vk = (WORD)(c - 'a' + 'A');
                else if (c >= '0' && c <= '9') *out_vk = (WORD)c;
                else if (c == ',') *out_vk = VK_OEM_COMMA;
                else if (c == '.') *out_vk = VK_OEM_PERIOD;
                else if (c == '-') *out_vk = VK_OEM_MINUS;
                else if (c == '=') *out_vk = VK_OEM_PLUS;
                else if (c == '/') *out_vk = VK_OEM_2;
                else if (c == '[') *out_vk = VK_OEM_4;
                else if (c == ']') *out_vk = VK_OEM_6;
                else *out_vk = (WORD)VkKeyScanA(c);
            } else if (!strcmp(tok, "enter")) *out_vk = VK_RETURN;
            else if (!strcmp(tok, "escape")) *out_vk = VK_ESCAPE;
            else if (!strcmp(tok, "space")) *out_vk = VK_SPACE;
            else if (!strcmp(tok, "tab")) *out_vk = VK_TAB;
            else if (!strcmp(tok, "backspace")) *out_vk = VK_BACK;
            else if (!strcmp(tok, "delete")) *out_vk = VK_DELETE;
            else if (!strcmp(tok, "plus")) *out_vk = VK_OEM_PLUS;
            else if (!strcmp(tok, "up")) *out_vk = VK_UP;
            else if (!strcmp(tok, "down")) *out_vk = VK_DOWN;
            else if (!strcmp(tok, "left")) *out_vk = VK_LEFT;
            else if (!strcmp(tok, "right")) *out_vk = VK_RIGHT;
            else if (tok[0] == 'f' && tok[1] >= '1' && tok[1] <= '9') {
                int f = atoi(tok + 1);
                char check[8];
                snprintf(check, sizeof check, "f%d", f);
                if (f >= 1 && f <= 20 && !strcmp(check, tok))
                    *out_vk = (WORD)(VK_F1 + f - 1);
                else
                    return FALSE;
            } else {
                return FALSE;
            }
        }
        tok = plus;
    }
    return has_key;
}

typedef struct BezelOrderCtx {
    char (*menus)[64];
    int *count;
} BezelOrderCtx;

static int bz_menu_order_cb(const char *val, const char *end, int idx, void *ctx)
{
    BezelOrderCtx *oc = (BezelOrderCtx *)ctx;
    char *name;
    int i, exists = 0;
    (void)end;
    (void)idx;
    if (*val != '"' || *oc->count >= 32) return 0;
    name = bezel__json_decode_string(val);
    if (!name) return 0;
    for (i = 0; i < bz.menu_count; i++)
        if (!strcmp(bz.menu_items[i].menu, name)) { exists = 1; break; }
    if (exists) {
        int dup = 0;
        for (i = 0; i < *oc->count; i++)
            if (!strcmp(oc->menus[i], name)) { dup = 1; break; }
        if (!dup) snprintf(oc->menus[(*oc->count)++], 64, "%s", name);
    }
    free(name);
    return 0;
}

static void bz_rebuild_menus(void)
{
    BezelWin *main_win = bz_win_by_label("main");
    HMENU bar = NULL;
    ACCEL accels[BZ_MAX_MENU_ITEMS];
    int n_accels = 0, i, m;
    char menus[32][64];
    HMENU subs[32];
    int n_menus = 0;

    if (bz.haccel) { DestroyAcceleratorTable(bz.haccel); bz.haccel = NULL; }
    if (bz.menu_count == 0) return;

    if (bz.menu_options) {
        char *ord = bz_json_raw(bz.menu_options, "order");
        if (ord) {
            BezelOrderCtx oc = { menus, &n_menus };
            bz_json_for_arr(ord, bz_menu_order_cb, &oc);
            free(ord);
        }
    }
    for (i = 0; i < bz.menu_count; i++) {
        int found = 0;
        for (m = 0; m < n_menus; m++)
            if (!strcmp(menus[m], bz.menu_items[i].menu)) { found = 1; break; }
        if (!found && n_menus < 32)
            snprintf(menus[n_menus++], 64, "%s", bz.menu_items[i].menu);
    }

    bar = CreateMenu();
    for (m = 0; m < n_menus; m++) {
        WCHAR *wm = bz_wide(menus[m]);
        subs[m] = CreatePopupMenu();
        if (wm) AppendMenuW(bar, MF_POPUP, (UINT_PTR)subs[m], wm);
        free(wm);
    }
    for (i = 0; i < bz.menu_count; i++) {
        const BezelMenuSpec *ms = &bz.menu_items[i];
        int found = -1;
        WCHAR *wtitle;
        for (m = 0; m < n_menus; m++)
            if (!strcmp(menus[m], ms->menu)) { found = m; break; }
        if (found >= 0) {
            wtitle = bz_wide(ms->title);
            if (wtitle) AppendMenuW(subs[found], MF_STRING, ms->cmd_id, wtitle);
            free(wtitle);
        }
        if (ms->vk && n_accels < BZ_MAX_MENU_ITEMS) {
            accels[n_accels].fVirt = ms->fvirt;
            accels[n_accels].key = ms->vk;
            accels[n_accels].cmd = ms->cmd_id;
            n_accels++;
        }
    }
    if (n_accels > 0) bz.haccel = CreateAcceleratorTableW(accels, n_accels);

    if (main_win && main_win->hwnd && !bezel__g.headless &&
        !main_win->frameless && !main_win->borderless) {
        HMENU old = bz.menubar;
        bz.menubar = bar;
        SetMenu(main_win->hwnd, bar);
        DrawMenuBar(main_win->hwnd);
        if (old) DestroyMenu(old);
    } else if (bar) {
        DestroyMenu(bar);
    }
}

static int bz_menu_opt_check(const char *key, const char *val, const char *end,
                             void *ctx)
{
    (void)end;
    (void)ctx;
    if (!strcmp(key, "windowClose")) {
        if (strncmp(val, "true", 4) && strncmp(val, "false", 5)) return -1;
        return 0;
    }
    if (!strcmp(key, "order")) {
        const char *p = bezel__json_ws(val);
        if (*p != '[') return -1;
        p = bezel__json_ws(p + 1);
        if (*p == ']') return 0;
        for (;;) {
            if (*p != '"' || p[1] == '"') return -1;
            p = bezel__json_skip_string(p);
            if (!p) return -1;
            p = bezel__json_ws(p);
            if (*p == ']') return 0;
            if (*p != ',') return -1;
            p = bezel__json_ws(p + 1);
        }
    }
    return -1;
}

/* ---- System Tray & PNG/ICO Icon Loader --------------------------------- */

static uint8_t *bz_read_file_bytes(const char *path, size_t *out_len)
{
    WCHAR *wpath = bz_wide(path);
    HANDLE h;
    LARGE_INTEGER sz;
    uint8_t *buf = NULL;
    DWORD got = 0;

    if (out_len) *out_len = 0;
    if (!wpath) return NULL;
    h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart <= (16 << 20)) {
        buf = (uint8_t *)malloc((size_t)sz.QuadPart);
        if (buf && ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL) &&
            got == (DWORD)sz.QuadPart) {
            if (out_len) *out_len = (size_t)got;
        } else {
            free(buf);
            buf = NULL;
        }
    }
    CloseHandle(h);
    return buf;
}

static HICON bz_icon_from_png(const uint8_t *bytes, size_t len)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    int cx = GetSystemMetrics(SM_CXSMICON);
    int cy = GetSystemMetrics(SM_CYSMICON);
    if (!bytes || len < 24 || memcmp(bytes, sig, 8)) return NULL;
    if (cx <= 0) cx = 16;
    if (cy <= 0) cy = 16;
    return CreateIconFromResourceEx((PBYTE)bytes, (DWORD)len, TRUE, 0x00030000,
                                    cx, cy, LR_DEFAULTCOLOR);
}

static HICON bz_load_tray_icon(const char *name)
{
    HICON icon = NULL;
    char *res_path;
    const char *path = NULL;
    const BezelAsset *asset = NULL;
    uint8_t *bytes = NULL;
    size_t len = 0;

    if (!name || !*name) return NULL;

    /* 1. Bundled resource or adjacent file */
    res_path = bezel_resource_path(name);
    if (res_path) path = res_path;
    else if ((name[0] && name[1] == ':') || name[0] == '\\' || name[0] == '/')
        path = name;

    if (path) {
        size_t plen = strlen(path);
        if (plen > 4 && !_stricmp(path + plen - 4, ".ico")) {
            WCHAR *wp = bz_wide(path);
            if (wp) {
                icon = (HICON)LoadImageW(NULL, wp, IMAGE_ICON,
                                         GetSystemMetrics(SM_CXSMICON),
                                         GetSystemMetrics(SM_CYSMICON),
                                         LR_LOADFROMFILE);
                free(wp);
            }
        }
        if (!icon) {
            bytes = bz_read_file_bytes(path, &len);
            if (bytes) {
                icon = bz_icon_from_png(bytes, len);
                free(bytes);
            }
        }
        bezel_free(res_path);
        if (icon) return icon;
    }

    /* 2. Embedded asset */
    {
        BezelBuf u = { NULL, 0, 0, 0 };
        bezel__buf_str(&u, bezel__origin());
        if (name[0] != '/') bezel__buf_str(&u, "/");
        bezel__buf_str(&u, name);
        if (u.p && bezel__resolve_url(u.p, &asset) == 200 && asset)
            icon = bz_icon_from_png(asset->bytes, asset->len);
        free(u.p);
    }
    return icon;
}

static int bz_tray_validate_items(const char *arr, int depth);

typedef struct BezelTrayValCtx {
    int depth;
} BezelTrayValCtx;

static int bz_tray_val_item_cb(const char *val, const char *end, int idx,
                               void *ctx)
{
    BezelTrayValCtx *vc = (BezelTrayValCtx *)ctx;
    char *obj;
    size_t n = (size_t)(end - val);
    int rc = 0;
    (void)idx;
    if (*val != '{') return -1;
    obj = (char *)malloc(n + 1);
    if (!obj) return -1;
    memcpy(obj, val, n);
    obj[n] = 0;
    if (!bz_json_bool(obj, "separator", FALSE)) {
        char *title = bezel__json_get_string(obj, "title");
        if (!title) { rc = -1; goto done; }
        free(title);
        if (bz_json_has(obj, "items")) {
            char *sub = bz_json_raw(obj, "items");
            if (!sub || bz_tray_validate_items(sub, vc->depth + 1) != 0) rc = -1;
            free(sub);
        } else {
            char *id = bezel__json_get_string(obj, "id");
            if (!id || !*id) rc = -1;
            free(id);
        }
        if (!rc && bz_json_has(obj, "accelerator") &&
            !bz_json_is_null(obj, "accelerator")) {
            char *acc = bezel__json_get_string(obj, "accelerator");
            WORD vk;
            BYTE fv;
            if (!acc || !bz_parse_accel(acc, &vk, &fv)) rc = -1;
            free(acc);
        }
    }
done:
    free(obj);
    return rc;
}

static int bz_tray_validate_items(const char *arr, int depth)
{
    BezelTrayValCtx vc = { depth };
    if (depth > 3) return -1;
    return bz_json_for_arr(arr, bz_tray_val_item_cb, &vc);
}

typedef struct BezelTrayKeyCtx {
    int bad;
} BezelTrayKeyCtx;

static int bz_tray_check_key_cb(const char *key, const char *val,
                                const char *end, void *ctx)
{
    BezelTrayKeyCtx *kc = (BezelTrayKeyCtx *)ctx;
    (void)end;
    if (!strcmp(key, "icon") || !strcmp(key, "title") || !strcmp(key, "tooltip")) {
        if (*val != '"' && strncmp(val, "null", 4)) { kc->bad = 1; return -1; }
        return 0;
    }
    if (!strcmp(key, "template") || !strcmp(key, "menuOnLeftClick")) {
        if (strncmp(val, "true", 4) && strncmp(val, "false", 5) &&
            strncmp(val, "null", 4)) { kc->bad = 1; return -1; }
        return 0;
    }
    if (!strcmp(key, "menu")) {
        if (*val != '[' && strncmp(val, "null", 4)) { kc->bad = 1; return -1; }
        return 0;
    }
    kc->bad = 1;
    return -1;
}

static HMENU bz_tray_build_hmenu(const char *arr);

typedef struct BezelTrayBuildCtx {
    HMENU menu;
} BezelTrayBuildCtx;

static int bz_tray_build_cb(const char *val, const char *end, int idx, void *ctx)
{
    BezelTrayBuildCtx *bc = (BezelTrayBuildCtx *)ctx;
    size_t n = (size_t)(end - val);
    char *obj = (char *)malloc(n + 1);
    (void)idx;
    if (!obj) return -1;
    memcpy(obj, val, n);
    obj[n] = 0;

    if (bz_json_bool(obj, "separator", FALSE)) {
        AppendMenuW(bc->menu, MF_SEPARATOR, 0, NULL);
    } else {
        char *title = bezel__json_get_string(obj, "title");
        char *acc = bezel__json_get_string(obj, "accelerator");
        BOOL enabled = bz_json_bool(obj, "enabled", TRUE);
        BOOL checked = bz_json_bool(obj, "checked", FALSE);
        BezelBuf label = { NULL, 0, 0, 0 };
        WCHAR *wlabel;
        UINT flags = MF_STRING;
        if (!enabled) flags |= MF_GRAYED;
        if (checked) flags |= MF_CHECKED;
        bezel__buf_str(&label, title ? title : "");
        if (acc && *acc) {
            bezel__buf_str(&label, "\t");
            bezel__buf_str(&label, acc);
        }
        wlabel = bz_wide(label.p ? label.p : "");
        if (bz_json_has(obj, "items")) {
            char *sub_raw = bz_json_raw(obj, "items");
            HMENU sub = sub_raw ? bz_tray_build_hmenu(sub_raw) : NULL;
            free(sub_raw);
            if (sub && wlabel)
                AppendMenuW(bc->menu, MF_POPUP | (enabled ? 0 : MF_GRAYED),
                            (UINT_PTR)sub, wlabel);
            else if (sub)
                DestroyMenu(sub);
        } else {
            char *id = bezel__json_get_string(obj, "id");
            if (id && wlabel && bz.tray_cmd_count < BZ_MAX_TRAY_ITEMS) {
                WORD cmd_id = (WORD)(BZ_TRAY_CMD_BASE + bz.tray_cmd_count);
                snprintf(bz.tray_cmds[bz.tray_cmd_count].id,
                         sizeof bz.tray_cmds[bz.tray_cmd_count].id, "%s", id);
                bz.tray_cmds[bz.tray_cmd_count].cmd_id = cmd_id;
                bz.tray_cmd_count++;
                AppendMenuW(bc->menu, flags, cmd_id, wlabel);
            }
            free(id);
        }
        free(wlabel);
        free(label.p);
        free(title);
        free(acc);
    }
    free(obj);
    return 0;
}

static HMENU bz_tray_build_hmenu(const char *arr)
{
    BezelTrayBuildCtx bc;
    bc.menu = CreatePopupMenu();
    if (!bc.menu) return NULL;
    bz_json_for_arr(arr, bz_tray_build_cb, &bc);
    return bc.menu;
}

static void bz_tray_rebuild_menu(void)
{
    if (bz.tray_hmenu) {
        DestroyMenu(bz.tray_hmenu);
        bz.tray_hmenu = NULL;
    }
    bz.tray_cmd_count = 0;
    if (!bz.tray_has_custom_menu) {
        bz.tray_hmenu = CreatePopupMenu();
        if (bz.tray_hmenu) {
            AppendMenuW(bz.tray_hmenu, MF_STRING, BZ_TRAY_CMD_SHOW, L"Show Window");
            AppendMenuW(bz.tray_hmenu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(bz.tray_hmenu, MF_STRING, BZ_TRAY_CMD_QUIT, L"Quit");
        }
    } else if (bz.tray_menu_json) {
        bz.tray_hmenu = bz_tray_build_hmenu(bz.tray_menu_json);
    }
}

static void bz_tray_remove(void)
{
    NOTIFYICONDATAW icon;
    if (!bz.tray_shown) return;
    memset(&icon, 0, sizeof icon);
    icon.cbSize = sizeof icon;
    icon.hWnd = bz.msg_hwnd;
    icon.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &icon);
    bz.tray_shown = FALSE;
}

static void bz_tray_apply(void)
{
    NOTIFYICONDATAW icon;
    HICON hicon;
    if (!bz.tray_active) {
        bz_tray_remove();
        return;
    }
    bz_tray_rebuild_menu();
    if (bezel__g.headless || !bz.msg_hwnd) return;
    hicon = bz.tray_icon;
    if (!hicon) hicon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1));
    if (!hicon) hicon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    memset(&icon, 0, sizeof icon);
    icon.cbSize = sizeof icon;
    icon.hWnd = bz.msg_hwnd;
    icon.uID = 1;
    icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    icon.uCallbackMessage = BZ_WM_TRAY;
    icon.hIcon = hicon;
    lstrcpynW(icon.szTip, bz.tray_tip, ARRAYSIZE(icon.szTip));
    if (Shell_NotifyIconW(bz.tray_shown ? NIM_MODIFY : NIM_ADD, &icon))
        bz.tray_shown = TRUE;
}

static void bz_tray_handle_click(BOOL right)
{
    BezelWin *main_win = bz_win_by_label("main");
    bz_win_event(main_win, "tray-click",
                 right ? "{\"button\":\"right\"}" : "{\"button\":\"left\"}");
    if ((right || bz.tray_menu_on_left) && bz.tray_hmenu && !bezel__g.headless) {
        POINT at;
        UINT chosen;
        GetCursorPos(&at);
        SetForegroundWindow(bz.msg_hwnd);
        chosen = (UINT)TrackPopupMenu(
            bz.tray_hmenu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
            at.x, at.y, 0, bz.msg_hwnd, NULL);
        PostMessageW(bz.msg_hwnd, WM_NULL, 0, 0);
        if (chosen == BZ_TRAY_CMD_SHOW) {
            if (main_win) bz_show_win_native(main_win, TRUE);
        } else if (chosen == BZ_TRAY_CMD_QUIT) {
            if (!bz.window_handler ||
                !bz.window_handler("main", "quit-requested", "{\"session\":false}",
                                   bz.window_ctx))
                bz_request_stop(BEZEL_EXIT_OK);
        } else if (chosen >= BZ_TRAY_CMD_BASE &&
                   chosen < (UINT)(BZ_TRAY_CMD_BASE + bz.tray_cmd_count)) {
            BezelBuf j = { NULL, 0, 0, 0 };
            bezel__buf_str(&j, "{\"id\":");
            bezel__buf_json_str(&j, bz.tray_cmds[chosen - BZ_TRAY_CMD_BASE].id);
            bezel__buf_str(&j, ",\"tray\":true}");
            if (j.p) {
                bz_win_event(main_win, "menu", j.p);
                free(j.p);
            }
        }
    }
}

typedef struct BezelTrayReq {
    const char *json;
    int rc;
} BezelTrayReq;

static void bz_tray_update_main(void *arg)
{
    BezelTrayReq *req = (BezelTrayReq *)arg;
    const char *json = req->json;

    if (!json) {
        bz.tray_active = FALSE;
        bz_tray_remove();
        if (bz.tray_hmenu) { DestroyMenu(bz.tray_hmenu); bz.tray_hmenu = NULL; }
        free(bz.tray_menu_json);
        bz.tray_menu_json = NULL;
        bz.tray_has_custom_menu = FALSE;
        if (bz.tray_icon && bz.tray_icon_owned) DestroyIcon(bz.tray_icon);
        bz.tray_icon = NULL;
        bz.tray_icon_owned = FALSE;
        bz.tray_tip[0] = 0;
        req->rc = 0;
        return;
    }

    {
        BezelTrayKeyCtx kc = { 0 };
        const char *p = bezel__json_ws(json);
        if (!p || *p != '{' || !bezel__json_valid(json) ||
            bz_json_for_obj(json, bz_tray_check_key_cb, &kc) != 0 || kc.bad) {
            req->rc = -1;
            return;
        }
    }

    /* Validate icon & menu before mutating state. */
    HICON new_icon = NULL;
    BOOL set_icon = FALSE, clear_icon = FALSE;
    if (bz_json_has(json, "icon")) {
        if (bz_json_is_null(json, "icon")) {
            clear_icon = TRUE;
        } else {
            char *iname = bezel__json_get_string(json, "icon");
            new_icon = iname ? bz_load_tray_icon(iname) : NULL;
            free(iname);
            if (!new_icon) { req->rc = -1; return; }
            set_icon = TRUE;
        }
    }

    char *new_menu = NULL;
    BOOL set_menu = FALSE, clear_menu = FALSE;
    if (bz_json_has(json, "menu")) {
        if (bz_json_is_null(json, "menu")) {
            clear_menu = TRUE;
        } else {
            new_menu = bz_json_raw(json, "menu");
            if (!new_menu || bz_tray_validate_items(new_menu, 0) != 0) {
                free(new_menu);
                if (new_icon) DestroyIcon(new_icon);
                req->rc = -1;
                return;
            }
            set_menu = TRUE;
        }
    }

    /* Commit validated changes. */
    bz.tray_active = TRUE;
    if (clear_icon || set_icon) {
        if (bz.tray_icon && bz.tray_icon_owned) DestroyIcon(bz.tray_icon);
        bz.tray_icon = new_icon;
        bz.tray_icon_owned = set_icon;
    }
    if (bz_json_has(json, "tooltip")) {
        if (bz_json_is_null(json, "tooltip")) bz.tray_tip[0] = 0;
        else {
            char *tip = bezel__json_get_string(json, "tooltip");
            WCHAR *wt = bz_wide(tip);
            if (wt) lstrcpynW(bz.tray_tip, wt, ARRAYSIZE(bz.tray_tip));
            free(wt);
            free(tip);
        }
    } else if (bz_json_has(json, "title") && !bz.tray_tip[0]) {
        if (!bz_json_is_null(json, "title")) {
            char *t = bezel__json_get_string(json, "title");
            WCHAR *wt = bz_wide(t);
            if (wt) lstrcpynW(bz.tray_tip, wt, ARRAYSIZE(bz.tray_tip));
            free(wt);
            free(t);
        }
    }
    if (bz_json_has(json, "menuOnLeftClick")) {
        bz.tray_menu_on_left = bz_json_is_null(json, "menuOnLeftClick")
                                   ? TRUE
                                   : bz_json_bool(json, "menuOnLeftClick", TRUE);
    }
    if (clear_menu || set_menu) {
        free(bz.tray_menu_json);
        bz.tray_menu_json = new_menu;
        bz.tray_has_custom_menu = TRUE;
    }
    if (bz.running) bz_tray_apply();
    req->rc = 0;
}

/* ---- Native Dialogs (IFileOpenDialog / IFileSaveDialog + fallback) ----- */

static WCHAR *bz_filter_legacy(const char *extensions_csv)
{
    static const WCHAR all[] = L"All Files\0*.*\0";
    WCHAR *csv = bz_wide(extensions_csv), *out, *p, *token, *next = NULL;
    WCHAR patterns[512];
    size_t used = 0, cap;

    patterns[0] = 0;
    for (token = csv; token && *token; token = next) {
        next = wcschr(token, L',');
        if (next) *next++ = 0;
        while (*token == L' ' || *token == L'.' || *token == L'*') token++;
        if (!*token || used + wcslen(token) + 4 >= ARRAYSIZE(patterns)) continue;
        used += (size_t)_snwprintf(patterns + used, ARRAYSIZE(patterns) - used,
                                   L"%ls*.%ls", used ? L";" : L"", token);
    }
    free(csv);
    cap = 2 * used + 64;
    out = p = (WCHAR *)calloc(cap, sizeof *out);
    if (!out) return NULL;
    if (used) {
        p += _snwprintf(p, cap, L"Files (%ls)", patterns) + 1;
        memcpy(p, patterns, (used + 1) * sizeof *p);
        p += used + 1;
    }
    memcpy(p, all, sizeof all - sizeof(WCHAR));
    return out;
}

static void bz_dialog_set_start(IFileDialog *dlg, const char *default_path,
                                const char *default_name, BOOL save)
{
    WCHAR *wpath = bz_wide(default_path);
    WCHAR *wname = bz_wide(default_name);
    if (wpath && *wpath) {
        DWORD attr = GetFileAttributesW(wpath);
        WCHAR folder[MAX_PATH * 2];
        lstrcpynW(folder, wpath, ARRAYSIZE(folder));
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            if (save && (!wname || !*wname))
                IFileDialog_SetFileName(dlg, PathFindFileNameW(wpath));
            PathRemoveFileSpecW(folder);
        }
        if (folder[0]) {
            IShellItem *item = NULL;
            if (SUCCEEDED(SHCreateItemFromParsingName(
                    folder, NULL, &IID_IShellItem, (void **)&item)) && item) {
                IFileDialog_SetFolder(dlg, item);
                IShellItem_Release(item);
            }
        }
    }
    if (wname && *wname) IFileDialog_SetFileName(dlg, PathFindFileNameW(wname));
    free(wpath);
    free(wname);
}

static void bz_dialog_set_filters(IFileDialog *dlg, const char *extensions_csv)
{
    WCHAR *csv = bz_wide(extensions_csv), *token, *next = NULL;
    WCHAR patterns[512], label[560];
    size_t used = 0;
    COMDLG_FILTERSPEC specs[2];
    UINT n = 0;

    patterns[0] = 0;
    for (token = csv; token && *token; token = next) {
        next = wcschr(token, L',');
        if (next) *next++ = 0;
        while (*token == L' ' || *token == L'.' || *token == L'*') token++;
        if (!*token || used + wcslen(token) + 4 >= ARRAYSIZE(patterns)) continue;
        used += (size_t)_snwprintf(patterns + used, ARRAYSIZE(patterns) - used,
                                   L"%ls*.%ls", used ? L";" : L"", token);
    }
    free(csv);
    if (used) {
        _snwprintf(label, ARRAYSIZE(label), L"Files (%ls)", patterns);
        label[ARRAYSIZE(label) - 1] = 0;
        specs[n].pszName = label;
        specs[n].pszSpec = patterns;
        n++;
    }
    specs[n].pszName = L"All Files";
    specs[n].pszSpec = L"*.*";
    n++;
    IFileDialog_SetFileTypes(dlg, n, specs);
}

/* The window whose call is being answered, or else the main one. */
static HWND bz_dialog_owner(void)
{
    BezelWin *w = bz_on_main_thread() ? bz_win_by_serial(bezel__g.serial) : NULL;
    if (!w) w = bz_win_by_label("main");
    return w ? w->hwnd : NULL;
}

static char *bz_run_open_dialog(const char *title, const char *extensions_csv,
                                const char *default_path, BOOL directory,
                                BOOL multiple, BOOL as_json)
{
    HWND owner = bz_dialog_owner();
    IFileOpenDialog *dlg = NULL;
    HRESULT hr;
    char *result = NULL;

    if (bezel__g.headless) return NULL;
    hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IFileOpenDialog, (void **)&dlg);
    if (SUCCEEDED(hr) && dlg) {
        DWORD opts = 0;
        IFileOpenDialog_GetOptions(dlg, &opts);
        opts |= FOS_NOCHANGEDIR | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
        if (directory) opts |= FOS_PICKFOLDERS;
        else opts |= FOS_FILEMUSTEXIST;
        if (multiple) opts |= FOS_ALLOWMULTISELECT;
        IFileOpenDialog_SetOptions(dlg, opts);
        if (title && *title) {
            WCHAR *wt = bz_wide(title);
            if (wt) IFileOpenDialog_SetTitle(dlg, wt);
            free(wt);
        }
        if (!directory && extensions_csv && *extensions_csv)
            bz_dialog_set_filters((IFileDialog *)dlg, extensions_csv);
        bz_dialog_set_start((IFileDialog *)dlg, default_path, NULL, FALSE);

        if (SUCCEEDED(IFileOpenDialog_Show(dlg, owner))) {
            if (multiple) {
                IShellItemArray *arr = NULL;
                if (SUCCEEDED(IFileOpenDialog_GetResults(dlg, &arr)) && arr) {
                    DWORD count = 0, i;
                    BezelBuf b = { NULL, 0, 0, 0 };
                    IShellItemArray_GetCount(arr, &count);
                    bezel__buf_str(&b, "[");
                    for (i = 0; i < count; i++) {
                        IShellItem *item = NULL;
                        if (SUCCEEDED(IShellItemArray_GetItemAt(arr, i, &item)) && item) {
                            PWSTR wpath = NULL;
                            if (SUCCEEDED(IShellItem_GetDisplayName(
                                    item, SIGDN_FILESYSPATH, &wpath)) && wpath) {
                                char *u8 = bz_utf8(wpath);
                                if (i > 0) bezel__buf_str(&b, ",");
                                bezel__buf_json_str(&b, u8 ? u8 : "");
                                free(u8);
                                CoTaskMemFree(wpath);
                            }
                            IShellItem_Release(item);
                        }
                    }
                    bezel__buf_str(&b, "]");
                    result = bezel__buf_take(&b);
                    IShellItemArray_Release(arr);
                }
            } else {
                IShellItem *item = NULL;
                if (SUCCEEDED(IFileOpenDialog_GetResult(dlg, &item)) && item) {
                    PWSTR wpath = NULL;
                    if (SUCCEEDED(IShellItem_GetDisplayName(
                            item, SIGDN_FILESYSPATH, &wpath)) && wpath) {
                        char *u8 = bz_utf8(wpath);
                        result = as_json ? (u8 ? bezel__json_quote(u8) : NULL) : u8;
                        if (as_json) free(u8);
                        CoTaskMemFree(wpath);
                    }
                    IShellItem_Release(item);
                }
            }
        }
        IFileOpenDialog_Release(dlg);
        return result;
    }

    /* Fallback to GetOpenFileNameW when Common Item Dialog is unavailable. */
    if (!directory && !multiple) {
        OPENFILENAMEW ofn;
        WCHAR path[4096];
        WCHAR *wt = bz_wide(title), *wf = bz_filter_legacy(extensions_csv);
        path[0] = 0;
        memset(&ofn, 0, sizeof ofn);
        ofn.lStructSize = sizeof ofn;
        ofn.hwndOwner = owner;
        ofn.lpstrFilter = wf;
        ofn.lpstrFile = path;
        ofn.nMaxFile = ARRAYSIZE(path);
        ofn.lpstrTitle = wt && *wt ? wt : NULL;
        ofn.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
                    OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
        if (GetOpenFileNameW(&ofn)) {
            char *u8 = bz_utf8(path);
            result = as_json ? (u8 ? bezel__json_quote(u8) : NULL) : u8;
            if (as_json) free(u8);
        }
        free(wt);
        free(wf);
    }
    return result;
}

static char *bz_run_save_dialog(const char *title, const char *default_name,
                                const char *default_path, BOOL as_json)
{
    HWND owner = bz_dialog_owner();
    IFileSaveDialog *dlg = NULL;
    HRESULT hr;
    char *result = NULL;

    if (bezel__g.headless) return NULL;
    hr = CoCreateInstance(&CLSID_FileSaveDialog, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IFileSaveDialog, (void **)&dlg);
    if (SUCCEEDED(hr) && dlg) {
        DWORD opts = 0;
        IFileSaveDialog_GetOptions(dlg, &opts);
        opts |= FOS_NOCHANGEDIR | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
                FOS_OVERWRITEPROMPT;
        IFileSaveDialog_SetOptions(dlg, opts);
        if (title && *title) {
            WCHAR *wt = bz_wide(title);
            if (wt) IFileSaveDialog_SetTitle(dlg, wt);
            free(wt);
        }
        bz_dialog_set_start((IFileDialog *)dlg, default_path, default_name, TRUE);
        if (SUCCEEDED(IFileSaveDialog_Show(dlg, owner))) {
            IShellItem *item = NULL;
            if (SUCCEEDED(IFileSaveDialog_GetResult(dlg, &item)) && item) {
                PWSTR wpath = NULL;
                if (SUCCEEDED(IShellItem_GetDisplayName(
                        item, SIGDN_FILESYSPATH, &wpath)) && wpath) {
                    char *u8 = bz_utf8(wpath);
                    result = as_json ? (u8 ? bezel__json_quote(u8) : NULL) : u8;
                    if (as_json) free(u8);
                    CoTaskMemFree(wpath);
                }
                IShellItem_Release(item);
            }
        }
        IFileSaveDialog_Release(dlg);
        return result;
    }

    {
        OPENFILENAMEW ofn;
        WCHAR path[4096];
        WCHAR *wt = bz_wide(title), *wn = bz_wide(default_name);
        path[0] = 0;
        if (wn) lstrcpynW(path, PathFindFileNameW(wn), ARRAYSIZE(path));
        memset(&ofn, 0, sizeof ofn);
        ofn.lStructSize = sizeof ofn;
        ofn.hwndOwner = owner;
        ofn.lpstrFile = path;
        ofn.nMaxFile = ARRAYSIZE(path);
        ofn.lpstrTitle = wt && *wt ? wt : NULL;
        ofn.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
                    OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY;
        if (GetSaveFileNameW(&ofn)) {
            char *u8 = bz_utf8(path);
            result = as_json ? (u8 ? bezel__json_quote(u8) : NULL) : u8;
            if (as_json) free(u8);
        }
        free(wt);
        free(wn);
    }
    return result;
}

/* ---- Single Instance (Named Mutex + Named Pipe) ------------------------ */

#define BZ_SI_MAX 65536   /* bytes of a message */
#define BZ_SI_MS 2000     /* for one message, on both sides */
#define BZ_SI_WAIT 5000   /* for an instance that starts or quits */

/* Connects ('c'), reads ('r') or writes ('w'), for `ms` at most and not after
 * si_stop. */
static BOOL bz_si_io(HANDLE pipe, char op, void *buf, DWORD len, DWORD *done,
                     DWORD ms)
{
    OVERLAPPED ov;
    HANDLE wait[2];
    DWORD n = 0, err;
    BOOL ok;

    memset(&ov, 0, sizeof ov);
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return FALSE;
    ok = op == 'c' ? ConnectNamedPipe(pipe, &ov)
       : op == 'r' ? ReadFile(pipe, buf, len, NULL, &ov)
                   : WriteFile(pipe, buf, len, NULL, &ov);
    err = ok ? ERROR_SUCCESS : GetLastError();
    if (ok || err == ERROR_IO_PENDING) {
        wait[0] = ov.hEvent;
        wait[1] = bz.si_stop;
        ok = WaitForMultipleObjects(bz.si_stop ? 2 : 1, wait, FALSE, ms) ==
             WAIT_OBJECT_0;
        if (!ok) CancelIoEx(pipe, &ov);
        ok = GetOverlappedResult(pipe, &ov, &n, TRUE) && ok;
    } else {
        ok = op == 'c' && err == ERROR_PIPE_CONNECTED;
    }
    CloseHandle(ov.hEvent);
    if (done) *done = n;
    return ok;
}

static DWORD bz_si_left(ULONGLONG end)
{
    ULONGLONG now = GetTickCount64();
    return now < end ? (DWORD)(end - now) : 0;
}

/* One launch: JSON and a 0 byte. The answer is one byte, once the app has it. */
static void bz_si_receive(HANDLE pipe)
{
    ULONGLONG end = GetTickCount64() + BZ_SI_MS;
    char *buf = (char *)malloc(BZ_SI_MAX), ack = 1;
    DWORD total = 0, got = 0;

    if (!buf) return;
    while (total < BZ_SI_MAX && (!total || buf[total - 1])) {
        if (!bz_si_io(pipe, 'r', buf + total, BZ_SI_MAX - total, &got,
                      bz_si_left(end)) || !got)
            break;
        total += got;
    }
    if (total && !buf[total - 1] && bezel__json_valid(buf) && !bz.stopping) {
        if (bz.msg_hwnd &&
            PostMessageW(bz.msg_hwnd, BZ_WM_INSTANCE, 0, (LPARAM)buf)) {
            buf = NULL;
        } else if (!bz.msg_hwnd && !bz.si_pending_json) {
            bz.si_pending_json = buf;
            buf = NULL;
        }
        /* Disconnecting drops what is unread: wait until the other side closes. */
        if (!buf && bz_si_io(pipe, 'w', &ack, 1, NULL, bz_si_left(end)))
            bz_si_io(pipe, 'r', &ack, 1, NULL, bz_si_left(end));
    }
    free(buf);
}

static DWORD WINAPI bz_si_thread_proc(LPVOID arg)
{
    SECURITY_ATTRIBUTES sa = { sizeof sa, bz.si_sd, FALSE };
    HANDLE pipe = INVALID_HANDLE_VALUE;
    DWORD pause = 100;
    (void)arg;
    while (WaitForSingleObject(bz.si_stop, 0) == WAIT_TIMEOUT) {
        /* Kept from one launch to the next, so that nobody else gets the name. */
        if (pipe == INVALID_HANDLE_VALUE)
            pipe = CreateNamedPipeW(
                bz.si_pipe_name,
                PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE |
                    FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
                    PIPE_REJECT_REMOTE_CLIENTS,
                1, 16, BZ_SI_MAX, 0, &sa);
        if (pipe != INVALID_HANDLE_VALUE &&
            bz_si_io(pipe, 'c', NULL, 0, NULL, INFINITE)) {
            bz_si_receive(pipe);
            DisconnectNamedPipe(pipe);
            continue;
        }
        if (WaitForSingleObject(bz.si_stop, 0) != WAIT_TIMEOUT) break;
        if (pause == 100)
            fprintf(stderr, "bezel: later launches cannot reach this one (%lu)\n",
                    (unsigned long)GetLastError());
        if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
        pipe = INVALID_HANDLE_VALUE;
        WaitForSingleObject(bz.si_stop, pause);
        if (pause < 10000) pause *= 2;
    }
    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    return 0;
}

static void bz_stop_single_instance(void)
{
    if (!bz.si_mutex) return;
    SetEvent(bz.si_stop);
    if (bz.si_thread) {
        WaitForSingleObject(bz.si_thread, INFINITE);
        CloseHandle(bz.si_thread);
        bz.si_thread = NULL;
    }
    CloseHandle(bz.si_stop);
    bz.si_stop = NULL;
    ReleaseMutex(bz.si_mutex);
    CloseHandle(bz.si_mutex);
    bz.si_mutex = NULL;
    free(bz.si_pending_json);
    bz.si_pending_json = NULL;
}

/* 1: the first instance has the message. 0: not yet. -1: the pipe is not ours. */
static int bz_si_hand_over(const char *payload)
{
    ULONGLONG end = GetTickCount64() + BZ_SI_MS;
    PSECURITY_DESCRIPTOR sd = NULL;
    PSID owner = NULL, me = NULL;
    BOOL dflt;
    char ack = 0;
    int rc = -1;
    HANDLE pipe = CreateFileW(
        bz.si_pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
        SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION | FILE_FLAG_OVERLAPPED,
        NULL);

    if (pipe == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_ACCESS_DENIED ? -1 : 0;
    /* The owner is the user of the process that made the pipe. Nobody can name
     * another user there, while a process id can be used again. */
    if (GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION,
                        &owner, NULL, NULL, NULL, &sd) == ERROR_SUCCESS &&
        owner && GetSecurityDescriptorOwner(bz.si_sd, &me, &dflt) && me &&
        EqualSid(owner, me))
        rc = bz_si_io(pipe, 'w', (void *)payload, (DWORD)strlen(payload) + 1,
                      NULL, bz_si_left(end)) &&
             bz_si_io(pipe, 'r', &ack, 1, NULL, bz_si_left(end)) && ack == 1;
    LocalFree(sd);
    CloseHandle(pipe);
    return rc;
}

/* An app without a console must not just vanish. */
static int bz_si_failed(const WCHAR *why)
{
    WCHAR exe[MAX_PATH] = L"";
    fprintf(stderr, "bezel: %ls\n", why);
    /* bezel_run, which knows whether there is a window, comes later. */
    if (bezel__g.headless || wcsstr(GetCommandLineW(), L"--headless")) return -1;
    GetModuleFileNameW(NULL, exe, MAX_PATH - 1);
    PathStripPathW(exe);
    PathRemoveExtensionW(exe);
    MessageBoxW(NULL, why, exe, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    return -1;
}

/* Names this user in this session, and lets only this user in. */
static BOOL bz_si_names(const WCHAR *id, WCHAR *mutex_name, size_t cap)
{
    union { TOKEN_USER user; BYTE room[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]; } t;
    WCHAR sddl[400];
    LPWSTR sid = NULL;
    HANDLE token = NULL;
    DWORD n, session = 0;
    BOOL ok;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return FALSE;
    ok = GetTokenInformation(token, TokenUser, &t, sizeof t, &n) &&
         ConvertSidToStringSidW(t.user.User.Sid, &sid) &&
         ProcessIdToSessionId(GetCurrentProcessId(), &session);
    CloseHandle(token);
    if (ok) {
        _snwprintf(mutex_name, cap, L"Local\\BezelSI_%ls_%ls", id, sid);
        mutex_name[cap - 1] = 0;
        _snwprintf(bz.si_pipe_name, ARRAYSIZE(bz.si_pipe_name),
                   L"\\\\.\\pipe\\BezelSI_%ls_%ls_%lu", id, sid,
                   (unsigned long)session);
        bz.si_pipe_name[ARRAYSIZE(bz.si_pipe_name) - 1] = 0;
        _snwprintf(sddl, ARRAYSIZE(sddl), L"O:%lsD:P(A;;GA;;;%ls)", sid, sid);
        sddl[ARRAYSIZE(sddl) - 1] = 0;
        LocalFree(bz.si_sd);
        bz.si_sd = NULL;
        ok = ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl, SDDL_REVISION_1, &bz.si_sd, NULL);
    }
    LocalFree(sid);
    return ok;
}

static char *bz_build_si_payload(int argc, const char *const *argv)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    WCHAR wcwd[MAX_PATH * 2];
    char *cwd = NULL;
    int i;

    bezel__buf_str(&b, "{\"args\":[");
    if (argv && argc > 0) {
        for (i = 0; i < argc; i++) {
            if (i > 0) bezel__buf_str(&b, ",");
            bezel__buf_json_str(&b, argv[i] ? argv[i] : "");
        }
    } else {
        int wargc = 0;
        LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
        if (wargv) {
            for (i = 0; i < wargc; i++) {
                char *u8 = bz_utf8(wargv[i]);
                if (i > 0) bezel__buf_str(&b, ",");
                bezel__buf_json_str(&b, u8 ? u8 : "");
                free(u8);
            }
            LocalFree(wargv);
        }
    }
    bezel__buf_str(&b, "],\"cwd\":");
    if (GetCurrentDirectoryW(ARRAYSIZE(wcwd), wcwd)) cwd = bz_utf8(wcwd);
    bezel__buf_json_str(&b, cwd ? cwd : "");
    free(cwd);
    bezel__buf_str(&b, "}");
    return bezel__buf_take(&b);
}

static void bz_relaunch(void)
{
    WCHAR exe[MAX_PATH * 2];
    LPWSTR cmdline;
    WCHAR *cmd_copy;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    size_t len;

    if (bezel__g.headless) {
        WCHAR flag[8];
        if (GetEnvironmentVariableW(L"BEZEL_RESTARTED", flag, ARRAYSIZE(flag)))
            return;
        SetEnvironmentVariableW(L"BEZEL_RESTARTED", L"1");
    }
    if (!GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe))) return;
    cmdline = GetCommandLineW();
    len = cmdline ? wcslen(cmdline) + 1 : 1;
    cmd_copy = (WCHAR *)malloc(len * sizeof(WCHAR));
    if (!cmd_copy) return;
    if (cmdline) memcpy(cmd_copy, cmdline, len * sizeof(WCHAR));
    else cmd_copy[0] = 0;

    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    memset(&pi, 0, sizeof pi);
    if (CreateProcessW(exe, cmd_copy, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    free(cmd_copy);
}

/* ---- Message-only window procedure ------------------------------------- */

static LRESULT CALLBACK bz_msg_wndproc(HWND hwnd, UINT msg, WPARAM wparam,
                                       LPARAM lparam)
{
    switch (msg) {
    case BZ_WM_CALL: {
        BezelMainFn fn = (BezelMainFn)wparam;
        if (fn) fn((void *)lparam);
        return 0;
    }
    case BZ_WM_SYNC: {
        BezelSyncCall *call = (BezelSyncCall *)lparam;
        if (call && call->fn) call->fn(call->arg);
        if (call && call->done) SetEvent(call->done);
        return 0;
    }
    case BZ_WM_IPC: {
        uint32_t serial = (uint32_t)wparam;
        char *text = (char *)lparam;
        BezelWin *w = bz_win_by_serial(serial);
        if (!bz.stopping && w && w->active) {
            const char *old_from = bezel__g.from;
            uint32_t old_serial = bezel__g.serial;
            char label[sizeof w->label], *reply;
            /* A dialog runs a loop: w may close and its slot get another window. */
            memcpy(label, w->label, sizeof label);
            bezel__g.from = strcmp(label, "main") ? label : NULL;
            bezel__g.serial = serial;
            reply = bezel__dispatch(text);
            bezel__g.from = old_from;
            bezel__g.serial = old_serial;
            if (reply) {
                bz_exec_win(bz_win_by_serial(serial), reply);
                bezel_free(reply);
            }
        }
        free(text);
        return 0;
    }
    case BZ_WM_INSTANCE: {
        char *json = (char *)lparam;
        BezelWin *main_win = bz_win_by_label("main");
        if (main_win && !bezel__g.headless) bz_show_win_native(main_win, TRUE);
        bz_win_event(main_win, "second-instance", json ? json : "{}");
        free(json);
        return 0;
    }
    case BZ_WM_TRAY:
        if (LOWORD(lparam) == WM_LBUTTONUP) bz_tray_handle_click(FALSE);
        else if (LOWORD(lparam) == WM_RBUTTONUP) bz_tray_handle_click(TRUE);
        return 0;
    case BZ_WM_QUIT:
        bz_shutdown((int)wparam);
        return 0;
    case WM_TIMER:
        if (wparam == BZ_TIMER_DEADLINE) {
            KillTimer(hwnd, BZ_TIMER_DEADLINE);
            if (bz.tasks_pending)
                fprintf(stderr, "bezel: auto-exit after %d ms with the eval "
                                "or screenshot still pending\n",
                        bz.auto_exit_ms);
            bz_shutdown(bz.tasks_pending ? BEZEL_EXIT_TIMEOUT
                        : bz.failed ? BEZEL_EXIT_FAILED : BEZEL_EXIT_OK);
        }
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
}

/* ---- User data directory ----------------------------------------------- */

static void bz_user_data_dir(WCHAR *out, size_t cap, BOOL headless, BOOL mirror)
{
    WCHAR exe[MAX_PATH], base[MAX_PATH];
    DWORD n;

    if (!mirror && bz.ephemeral_user_data_dir[0]) {
        lstrcpynW(out, bz.ephemeral_user_data_dir, (int)cap);
        return;
    }
    if (!mirror && !headless) {
        n = GetEnvironmentVariableW(L"WEBVIEW2_USER_DATA_FOLDER", out, (DWORD)cap);
        if (n > 0 && n < cap) return;
    }
    if (mirror) {
        char rnd[33];
        WCHAR wrnd[33];
        int i;
        bz_random_hex(rnd);
        for (i = 0; i < 16; i++) wrnd[i] = (WCHAR)rnd[i];
        wrnd[16] = 0;
        n = GetTempPathW(MAX_PATH, base);
        if (!n || n >= MAX_PATH) lstrcpyW(base, L".");
        _snwprintf(out, cap, L"%lsbezel-mirror-%lu-%ls", base,
                   (unsigned long)GetCurrentProcessId(), wrnd);
        out[cap - 1] = 0;
        lstrcpynW(bz.mirror_dir, out, ARRAYSIZE(bz.mirror_dir));
        return;
    }
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (!n || n >= MAX_PATH) {
        n = GetTempPathW(MAX_PATH, base);
        if (!n || n >= MAX_PATH) lstrcpyW(base, L".");
    }
#ifdef BEZEL_APP_ID
    lstrcpynW(exe, L"" BEZEL_APP_ID, MAX_PATH);
#else
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) lstrcpyW(exe, L"bezel");
    exe[MAX_PATH - 1] = 0;
    PathStripPathW(exe);
    PathRemoveExtensionW(exe);
#endif
    _snwprintf(out, cap, L"%ls\\%ls\\WebView2%ls", base, exe,
               headless ? L"-headless" : L"");
    out[cap - 1] = 0;
}

/* ---- Public C API ------------------------------------------------------ */

static void bz_request_stop(int code)
{
    if (bz.msg_hwnd) PostMessageW(bz.msg_hwnd, BZ_WM_QUIT, (WPARAM)code, 0);
}

typedef struct BezelEvalReq {
    uint32_t serial;
    char *js;
} BezelEvalReq;

static void bz_eval_main(void *arg)
{
    BezelEvalReq *req = (BezelEvalReq *)arg;
    BezelWin *w = req->serial ? bz_win_by_serial(req->serial)
                              : bz_win_by_label("main");
    if (w && w->view && !bz.stopping) bz_exec_win(w, req->js);
    free(req->js);
    free(req);
}

static int bz_eval_window(uint32_t serial, const char *js)
{
    BezelEvalReq *req;
    WCHAR *check;
    if (!js) return -1;
    check = bz_wide(js); /* validates UTF-8 */
    if (!check) return -1;
    free(check);
    req = (BezelEvalReq *)malloc(sizeof *req);
    if (!req) return -1;
    req->serial = serial;
    req->js = bezel__strdup(js);
    if (!req->js) { free(req); return -1; }
    if (!bz_post_main(bz_eval_main, req)) {
        free(req->js);
        free(req);
        return -1;
    }
    return 0;
}

int bezel_eval_js(const char *js)
{
    return bz_eval_window(0, js);
}

typedef struct BezelEmitReq {
    char *label;
    char *js;
} BezelEmitReq;

static void bz_emit_main(void *arg)
{
    BezelEmitReq *req = (BezelEmitReq *)arg;
    int i;
    for (i = 0; i < BZ_MAX_WINDOWS; i++) {
        if (bz.wins[i].active && bz.wins[i].view &&
            (!req->label || !strcmp(bz.wins[i].label, req->label)))
            bz_exec_win(&bz.wins[i], req->js);
    }
    free(req->label);
    free(req->js);
    free(req);
}

typedef struct BezelEmitBytesReq {
    char *label;
    char *head;
    uint8_t *data;
    size_t len;
    int is_bytes;
} BezelEmitBytesReq;

static void bz_emit_bytes_main(void *arg)
{
    BezelEmitBytesReq *req = (BezelEmitBytesReq *)arg;
    int i;
    for (i = 0; i < BZ_MAX_WINDOWS; i++) {
        if (bz.wins[i].active && bz.wins[i].view &&
            (!req->label || !strcmp(bz.wins[i].label, req->label)))
            bz_send_data(bz.wins[i].serial, req->head, req->data, req->len,
                         req->is_bytes);
    }
    free(req->label);
    free(req->head);
    free(req->data);
    free(req);
}

static int bz_emit_data(const char *label, const char *name, const void *bytes,
                        size_t len, int is_bytes)
{
    BezelEmitBytesReq *req;
    BezelBuf head = { NULL, 0, 0, 0 };
    if ((label && !bezel__label_valid(label)) || !bezel__name_valid(name) ||
        (!bytes && len))
        return -1;
    bezel__buf_str(&head, "window.__bezel&&window.__bezel._b(\"");
    bezel__buf_str(&head, name);
    bezel__buf_str(&head, "\",");
    req = (BezelEmitBytesReq *)calloc(1, sizeof *req);
    if (!req || !head.p) { free(req); free(head.p); return -1; }
    req->label = label ? bezel__strdup(label) : NULL;
    req->head = bezel__buf_take(&head);
    if (len > 0) {
        req->data = (uint8_t *)malloc(len);
        if (!req->data) { free(req->label); free(req->head); free(req); return -1; }
        memcpy(req->data, bytes, len);
    }
    req->len = len;
    req->is_bytes = is_bytes;
    if (!bz_post_main(bz_emit_bytes_main, req)) {
        free(req->label);
        free(req->head);
        free(req->data);
        free(req);
        return -1;
    }
    return 0;
}

static int bz_emit_common(const char *label, const char *name, const char *json)
{
    if (label && !bezel__label_valid(label)) return -1;
    if (!bezel__name_valid(name)) return -1;
    if (json && !bezel__json_valid(json)) return -1;
    if (json && strlen(json) >= BEZEL__LARGE)
        return bz_emit_data(label, name, json, strlen(json), 0);
    {
        char *js = bezel__event_js(name, json);
        BezelEmitReq *req;
        if (!js) return -1;
        req = (BezelEmitReq *)malloc(sizeof *req);
        if (!req) { bezel_free(js); return -1; }
        req->label = label ? bezel__strdup(label) : NULL;
        req->js = js;
        if (label && !req->label) { free(js); free(req); return -1; }
        if (!bz_post_main(bz_emit_main, req)) {
            free(req->label);
            free(req->js);
            free(req);
            return -1;
        }
        return 0;
    }
}

int bezel_emit_event(const char *name, const char *json)
{
    return bz_emit_common(NULL, name, json);
}

int bezel_emit_event_to(const char *label, const char *name, const char *json)
{
    return label ? bz_emit_common(label, name, json) : -1;
}

int bezel_emit_bytes(const char *label, const char *name, const void *bytes,
                     size_t len)
{
    return bz_emit_data(label, name, bytes, len, 1);
}

int bezel_set_page_origin(const char *origin)
{
    return bezel__set_origin(origin);
}

int bezel_set_window_options(const char *json)
{
    const char *prob;
    if (!json) {
        free(bz.main_options);
        bz.main_options = NULL;
        return 0;
    }
    prob = bz_option_problem(json);
    if (prob) return -1;
    free(bz.main_options);
    bz.main_options = bezel__strdup(json);
    return bz.main_options ? 0 : -1;
}

typedef struct BezelWinCallReq {
    const char *label;
    const char *op;
    const char *args;
    char *result;
} BezelWinCallReq;

static void bz_win_call_thunk(void *arg)
{
    BezelWinCallReq *r = (BezelWinCallReq *)arg;
    r->result = bz_window_op_main(r->label, r->op, r->args);
}

char *bezel_window_call(const char *label, const char *op, const char *args_json)
{
    BezelWinCallReq req;
    if (args_json && *args_json && !bezel__json_valid(args_json))
        return bezel_ipc_error("invalid JSON arguments");
    req.label = label;
    req.op = op;
    req.args = args_json;
    req.result = NULL;
    if (!bz_call_main_sync(bz_win_call_thunk, &req))
        return bezel_ipc_error("bezel_run is not running");
    return req.result;
}

void bezel_set_window_handler(BezelWindowHandler handler, void *ctx)
{
    bz.window_handler = handler;
    bz.window_ctx = ctx;
}

typedef struct BezelMenuAddReq {
    BezelMenuSpec spec;
    int rc;
} BezelMenuAddReq;

static void bz_menu_add_thunk(void *arg)
{
    BezelMenuAddReq *r = (BezelMenuAddReq *)arg;
    if (bz.menu_count >= BZ_MAX_MENU_ITEMS) { r->rc = -1; return; }
    r->spec.cmd_id = (WORD)(BZ_MENU_CMD_BASE + bz.menu_count);
    bz.menu_items[bz.menu_count++] = r->spec;
    if (bz.started) bz_rebuild_menus();
    r->rc = 0;
}

int bezel_menu_add(const char *menu, const char *id, const char *title,
                   const char *accelerator)
{
    BezelMenuAddReq req;
    if (!menu || !*menu || !id || !*id || !title || !*title) return -1;
    memset(&req, 0, sizeof req);
    if (!bz_parse_accel(accelerator, &req.spec.vk, &req.spec.fvirt)) return -1;
    snprintf(req.spec.menu, sizeof req.spec.menu, "%s", menu);
    snprintf(req.spec.id, sizeof req.spec.id, "%s", id);
    snprintf(req.spec.title, sizeof req.spec.title, "%s", title);
    if (bz.running) {
        if (!bz_call_main_sync(bz_menu_add_thunk, &req)) return -1;
        return req.rc;
    }
    bz_menu_add_thunk(&req);
    return req.rc;
}

int bezel_set_menu_options(const char *json)
{
    if (!json) {
        free(bz.menu_options);
        bz.menu_options = NULL;
        return 0;
    }
    if (!bezel__json_valid(json) ||
        bz_json_for_obj(json, bz_menu_opt_check, NULL) != 0)
        return -1;
    free(bz.menu_options);
    bz.menu_options = bezel__strdup(json);
    if (bz.started) bz_rebuild_menus();
    return bz.menu_options ? 0 : -1;
}

int bezel_single_instance(const char *app_id, int argc, const char *const *argv)
{
    WCHAR clean_id[96], mutex_name[300];
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, FALSE };
    size_t i, j = 0;
    ULONGLONG deadline = GetTickCount64() + BZ_SI_WAIT;
    char *payload = NULL;

    if (!app_id || !*app_id) return -1;
    for (i = 0; app_id[i] && j < ARRAYSIZE(clean_id) - 1; i++) {
        unsigned char c = (unsigned char)app_id[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_')
            clean_id[j++] = (WCHAR)c;
        else
            clean_id[j++] = L'_';
    }
    clean_id[j] = 0;
    if (!bz_si_names(clean_id, mutex_name, ARRAYSIZE(mutex_name)))
        return bz_si_failed(L"The app cannot tell who is using it.");
    sa.lpSecurityDescriptor = bz.si_sd;

    for (;;) {
        HANDLE m = CreateMutexW(&sa, TRUE, mutex_name);
        int sent;
        if (m && GetLastError() != ERROR_ALREADY_EXISTS) {
            /* We are the first instance. */
            free(payload);
            bz.si_mutex = m;
            bz.si_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
            if (bz.si_stop)
                bz.si_thread = CreateThread(NULL, 0, bz_si_thread_proc, NULL, 0, NULL);
            return 1;
        }
        if (m) CloseHandle(m);

        /* Another instance holds the mutex: hand the arguments over. */
        if (!payload) payload = bz_build_si_payload(argc, argv);
        sent = m && payload ? bz_si_hand_over(payload) : -1;
        if (sent == 1) {
            free(payload);
            return 0;
        }
        if (GetTickCount64() >= deadline) {
            free(payload);
            return bz_si_failed(
                sent ? L"Another program uses the name of this app. The app "
                       L"cannot tell whether it is already running."
                     : L"The app is already running, but it does not answer. "
                       L"Quit it and start it again.");
        }
        Sleep(100);
    }
}

int bezel_restart(void)
{
    if (!bz.running) return -1;
    bz.restart = TRUE;
    bz_request_stop(BEZEL_EXIT_OK);
    return 0;
}

static void bz_activate_thunk(void *arg)
{
    int i;
    (void)arg;
    if (bezel__g.headless) return;
    for (i = 0; i < BZ_MAX_WINDOWS; i++) {
        if (bz.wins[i].active && bz.wins[i].hwnd && bz.wins[i].visible) {
            ShowWindow(bz.wins[i].hwnd, SW_RESTORE);
            SetForegroundWindow(bz.wins[i].hwnd);
        }
    }
}

int bezel_app_activate(void)
{
    if (!bz.running) return -1;
    return bz_call_main_sync(bz_activate_thunk, NULL) ? 0 : -1;
}

static void bz_hide_thunk(void *arg)
{
    int i;
    (void)arg;
    for (i = 0; i < BZ_MAX_WINDOWS; i++) {
        if (bz.wins[i].active && bz.wins[i].hwnd) {
            bz.wins[i].visible = FALSE;
            if (!bezel__g.headless) ShowWindow(bz.wins[i].hwnd, SW_HIDE);
        }
    }
}

int bezel_app_hide(void)
{
    if (!bz.running) return -1;
    return bz_call_main_sync(bz_hide_thunk, NULL) ? 0 : -1;
}

static void bz_dock_thunk(void *arg)
{
    int visible = *(int *)arg;
    int i;
    bz.no_dock = !visible;
    if (bezel__g.headless) return;
    for (i = 0; i < BZ_MAX_WINDOWS; i++) {
        if (bz.wins[i].active && bz.wins[i].hwnd) {
            HWND h = bz.wins[i].hwnd;
            DWORD ex = (DWORD)GetWindowLongPtrW(h, GWL_EXSTYLE);
            BOOL was_vis = IsWindowVisible(h);
            if (visible) ex = (ex & ~(DWORD)WS_EX_TOOLWINDOW) | WS_EX_APPWINDOW;
            else ex = (ex & ~(DWORD)WS_EX_APPWINDOW) | WS_EX_TOOLWINDOW;
            if (was_vis) ShowWindow(h, SW_HIDE);
            SetWindowLongPtrW(h, GWL_EXSTYLE, (LONG_PTR)ex);
            if (was_vis) ShowWindow(h, SW_SHOWNOACTIVATE);
        }
    }
}

int bezel_set_dock_icon(int visible)
{
    if (!bz.running) {
        bz.no_dock = !visible;
        return 0;
    }
    return bz_call_main_sync(bz_dock_thunk, &visible) ? 0 : -1;
}

int bezel_set_media_permissions(uint32_t mask)
{
    bz.media_mask = mask & (BEZEL_MEDIA_CAMERA | BEZEL_MEDIA_MICROPHONE);
    return 0;
}

char *bezel_resource_path(const char *name)
{
    WCHAR exe_dir[MAX_PATH * 2], cand[MAX_PATH * 2], *wname;
    const char *p;
    size_t i;

    if (!name || !*name || name[0] == '/' || name[0] == '\\') return NULL;
    if (name[0] && name[1] == ':') return NULL;
    for (p = name; *p; p++) {
        if (p[0] == '.' && p[1] == '.' &&
            (p == name || p[-1] == '/' || p[-1] == '\\') &&
            (p[2] == 0 || p[2] == '/' || p[2] == '\\'))
            return NULL;
    }
    if (!GetModuleFileNameW(NULL, exe_dir, ARRAYSIZE(exe_dir))) return NULL;
    PathRemoveFileSpecW(exe_dir);
    wname = bz_wide(name);
    if (!wname) return NULL;
    for (i = 0; wname[i]; i++)
        if (wname[i] == L'/') wname[i] = L'\\';

    /* 1. <exe_dir>\resources\<name> */
    _snwprintf(cand, ARRAYSIZE(cand), L"%ls\\resources\\%ls", exe_dir, wname);
    cand[ARRAYSIZE(cand) - 1] = 0;
    if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES) {
        free(wname);
        return bz_utf8(cand);
    }
    /* 2. <exe_dir>\<name> */
    _snwprintf(cand, ARRAYSIZE(cand), L"%ls\\%ls", exe_dir, wname);
    cand[ARRAYSIZE(cand) - 1] = 0;
    free(wname);
    if (GetFileAttributesW(cand) != INVALID_FILE_ATTRIBUTES)
        return bz_utf8(cand);
    return NULL;
}

int bezel_open_url(const char *url)
{
    WCHAR wide[2048];
    if (!url || (strncmp(url, "https://", 8) && strncmp(url, "http://", 7) &&
                 strncmp(url, "mailto:", 7) && strncmp(url, "tel:", 4)) ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url, -1, wide, 2048))
        return -1;
    bz_open_external(wide);
    return 0;
}

char *bezel_dialog_open_file(const char *title, const char *extensions_csv)
{
    return bz_run_open_dialog(title, extensions_csv, NULL, FALSE, FALSE, FALSE);
}

char *bezel_dialog_save_file(const char *title, const char *default_name)
{
    return bz_run_save_dialog(title, default_name, NULL, FALSE);
}

char *bezel_dialog_open(const char *options_json)
{
    char *title, *ext, *def, *res;
    BOOL dir, mult;
    if (options_json && !bezel__json_valid(options_json))
        return bezel_ipc_error("invalid dialog options");
    title = bezel__json_get_string(options_json, "title");
    ext = bezel__json_get_string(options_json, "extensions");
    def = bezel__json_get_string(options_json, "defaultPath");
    dir = bz_json_bool(options_json, "directory", FALSE);
    mult = bz_json_bool(options_json, "multiple", FALSE);
    res = bz_run_open_dialog(title, ext, def, dir, mult, TRUE);
    free(title); free(ext); free(def);
    return res;
}

char *bezel_dialog_save(const char *options_json)
{
    char *title, *name, *def, *res;
    if (options_json && !bezel__json_valid(options_json))
        return bezel_ipc_error("invalid dialog options");
    title = bezel__json_get_string(options_json, "title");
    name = bezel__json_get_string(options_json, "defaultName");
    def = bezel__json_get_string(options_json, "defaultPath");
    res = bz_run_save_dialog(title, name, def, TRUE);
    free(title); free(name); free(def);
    return res;
}

static BOOL bz_open_clipboard(void)
{
    int tries;
    BezelWin *main_win = bz_win_by_label("main");
    HWND owner = bz.msg_hwnd ? bz.msg_hwnd : (main_win ? main_win->hwnd : NULL);
    for (tries = 0; tries < 10; tries++) {
        if (OpenClipboard(owner)) return TRUE;
        Sleep(10);
    }
    return FALSE;
}

char *bezel_clipboard_get(void)
{
    char *text = NULL;
    HANDLE data;
    if (!bz_open_clipboard()) return NULL;
    data = GetClipboardData(CF_UNICODETEXT);
    if (data) {
        const WCHAR *wide = (const WCHAR *)GlobalLock(data);
        if (wide) {
            text = bz_utf8(wide);
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return text;
}

int bezel_clipboard_set(const char *text)
{
    WCHAR *wide = bz_wide(text);
    HGLOBAL block = NULL;
    BOOL ok = FALSE;
    size_t bytes;

    if (!wide) return -1;
    bytes = (wcslen(wide) + 1) * sizeof *wide;
    block = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (block) {
        void *dest = GlobalLock(block);
        if (dest) {
            memcpy(dest, wide, bytes);
            GlobalUnlock(block);
            if (bz_open_clipboard()) {
                EmptyClipboard();
                ok = SetClipboardData(CF_UNICODETEXT, block) != NULL;
                CloseClipboard();
            }
        }
        if (!ok) GlobalFree(block);
    }
    free(wide);
    return ok ? 0 : -1;
}

int bezel_tray_set(const char *title, const char *tooltip)
{
    if (!title && !tooltip) return bezel_tray_update(NULL);
    {
        BezelBuf b = { NULL, 0, 0, 0 };
        int rc;
        bezel__buf_str(&b, "{");
        if (title) {
            bezel__buf_str(&b, "\"title\":");
            bezel__buf_json_str(&b, title);
            if (tooltip) bezel__buf_str(&b, ",");
        }
        if (tooltip) {
            bezel__buf_str(&b, "\"tooltip\":");
            bezel__buf_json_str(&b, tooltip);
        }
        bezel__buf_str(&b, "}");
        rc = b.p ? bezel_tray_update(b.p) : -1;
        free(b.p);
        return rc;
    }
}

int bezel_tray_update(const char *json)
{
    BezelTrayReq req = { json, -1 };
    if (bz.running) {
        if (!bz_call_main_sync(bz_tray_update_main, &req)) return -1;
        return req.rc;
    }
    bz_tray_update_main(&req);
    return req.rc;
}

int bezel_window_set_title(const char *title)
{
    BezelBuf b = { NULL, 0, 0, 0 };
    char *err;
    if (!title) return -1;
    bezel__buf_str(&b, "{\"title\":");
    bezel__buf_json_str(&b, title);
    bezel__buf_str(&b, "}");
    if (!b.p) return -1;
    err = bezel_window_call("main", "setTitle", b.p);
    free(b.p);
    if (err) { bezel_free(err); return -1; }
    return 0;
}

int bezel_screenshot_png(const char *out_path)
{
    ULONGLONG deadline = GetTickCount64() + 10000;
    BezelWin *main_win = bz_win_by_label("main");
    MSG msg;

    if (!out_path || !*out_path || !main_win || !main_win->view) return -1;
    if (!bz_capture(out_path, FALSE)) return -1;
    while (bz.capture_state == 0 && GetTickCount64() < deadline) {
        if (!PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
            continue;
        }
        if (msg.message == WM_QUIT) {
            PostQuitMessage((int)msg.wParam);
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return bz.capture_state == 1 ? 0 : -1;
}

void bezel_quit(int exit_code)
{
    bz_request_stop(exit_code);
}

void *bezel_win_main_hwnd(void)
{
    BezelWin *main_win = bz_win_by_label("main");
    return (main_win && main_win->hwnd) ? (void *)main_win->hwnd : NULL;
}

void *bezel_win_webview2_env(void)
{
    return (void *)bz.env;
}

void bezel_win_set_browser_args(const char *args)
{
    free(bz.browser_args);
    bz.browser_args = (args && *args) ? bezel__strdup(args) : NULL;
}

void bezel_win_set_shutdown_handler(void (*fn)(void *), void *ctx)
{
    bz.shutdown_hook = fn;
    bz.shutdown_ctx = ctx;
}

void bezel_win_set_ephemeral_user_data_dir(const WCHAR *dir)
{
    if (dir && *dir) {
        lstrcpynW(bz.ephemeral_user_data_dir, dir, ARRAYSIZE(bz.ephemeral_user_data_dir));
    } else {
        bz.ephemeral_user_data_dir[0] = 0;
    }
}

void bezel_win_set_eco_qos(int enabled)
{
    typedef struct {
        ULONG Version;
        ULONG ControlMask;
        ULONG StateMask;
    } BzPowerThrottlingState;
    typedef BOOL (WINAPI *SetProcInfoFn)(HANDLE, DWORD, LPVOID, DWORD);
    HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
    SetProcInfoFn fn;
    BzPowerThrottlingState state;

    if (!kernel32) return;
    fn = (SetProcInfoFn)(void (*)(void))GetProcAddress(
        kernel32, "SetProcessInformation");
    if (!fn) return;
    memset(&state, 0, sizeof state);
    state.Version = 1;
    state.ControlMask = 0x1;
    state.StateMask = enabled ? 0x1 : 0;
    fn(GetCurrentProcess(), 4, &state, (DWORD)sizeof state);
}

int bezel_run(const BezelWindowConfig *cfg, const char *entry_url,
              const char *startup_eval_js, const char *screenshot_path,
              int auto_exit_ms)
{
    BezelWindowConfig defaults = BEZEL_WINDOW_CONFIG_DEFAULT;
    HINSTANCE instance = GetModuleHandleW(NULL);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    WNDCLASSEXW wc, mwc;
    WCHAR data_dir[MAX_PATH * 2];
    HRESULT ole, hr;
    MSG msg;
    int code = BEZEL_EXIT_OK;
    const char *prob;

    if (!cfg) cfg = &defaults;
    if (bz.running) {
        fprintf(stderr, "bezel: bezel_run is already running\n");
        return BEZEL_EXIT_USAGE;
    }

    if (user32) {
        typedef BOOL(WINAPI *SetContext)(HANDLE);
        SetContext set_context = (SetContext)(void (*)(void))GetProcAddress(
            user32, "SetProcessDpiAwarenessContext");
        if (set_context) set_context((HANDLE)(INT_PTR)-4);
        else SetProcessDPIAware();
    }
    ole = OleInitialize(NULL);
    if (FAILED(ole) && ole != RPC_E_CHANGED_MODE) {
        fprintf(stderr, "bezel: OLE/COM initialization failed\n");
        return BEZEL_EXIT_USAGE;
    }

    bz.main_tid = GetCurrentThreadId();
    InterlockedExchange(&bz.ended, 0);
    bz.cfg = *cfg;
    bz.cfg.title = NULL;
    bezel__g.headless = cfg->headless != 0;
    bezel__g.diag = cfg->headless || cfg->devtools;
    bezel__g.eval_window = bz_eval_window;
    bezel__g.send_data = bz_send_data;
    bezel__g.take_data = bz_take_data;
    bezel__g.eval_sink = NULL;
    bezel__g.eval_token[0] = 0;

    free(bz.entry);
    free(bz.eval_js);
    free(bz.shot_path);
    bz.entry = bezel__strdup(bezel__set_entry(entry_url));
    bz.eval_js = startup_eval_js && *startup_eval_js
                     ? bezel__strdup(startup_eval_js) : NULL;
    bz.shot_path = screenshot_path && *screenshot_path
                       ? bezel__strdup(screenshot_path) : NULL;
    bz.auto_exit_ms = auto_exit_ms;
    bz.has_tasks = bz.eval_js || bz.shot_path;
    bz.tasks_pending = bz.has_tasks;
    bz.failed = FALSE;
    bz.stopping = FALSE;
    bz.restart = FALSE;
    bz.exit_code = BEZEL_EXIT_OK;
    bz.eval_stage = 0;
    bz.mirror_dir[0] = 0;
    memset(bz.wins, 0, sizeof bz.wins);

    memset(&mwc, 0, sizeof mwc);
    mwc.cbSize = sizeof mwc;
    mwc.lpfnWndProc = bz_msg_wndproc;
    mwc.hInstance = instance;
    mwc.lpszClassName = BZ_MSG_CLASS;
    RegisterClassExW(&mwc);

    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = bz_wndproc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = BZ_WIN_CLASS;
    RegisterClassExW(&wc);

    bz.msg_hwnd = CreateWindowExW(0, BZ_MSG_CLASS, L"", 0, 0, 0, 0, 0,
                                  HWND_MESSAGE, NULL, instance, NULL);
    if (!bz.msg_hwnd) {
        fprintf(stderr, "bezel: could not create message window\n");
        code = BEZEL_EXIT_FAILED;
        goto done;
    }

    bz.running = TRUE;
    code = bezel__start_app();
    if (code) goto done;

    prob = bz_create_window("main", cfg, bz.main_options);
    if (prob) {
        fprintf(stderr, "bezel: could not create main window: %s\n", prob);
        code = BEZEL_EXIT_FAILED;
        goto done;
    }
    bz.started = TRUE;
    if (bz.tray_active) bz_tray_apply();
    if (bz.si_pending_json) {
        PostMessageW(bz.msg_hwnd, BZ_WM_INSTANCE, 0, (LPARAM)bz.si_pending_json);
        bz.si_pending_json = NULL;
    }
    if (auto_exit_ms > 0)
        SetTimer(bz.msg_hwnd, BZ_TIMER_DEADLINE, (UINT)auto_exit_ms, NULL);

    bz_user_data_dir(data_dir, ARRAYSIZE(data_dir), cfg->headless != 0,
                     bezel__g.mirror != 0);
    hr = bz_create_webview2_env(data_dir, &bz_options, &bz_on_environment);
    if (FAILED(hr)) {
        bz_report_missing_webview2(hr);
        bz.failed = TRUE;
        bz_shutdown(BEZEL_EXIT_FAILED);
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (bz.haccel) {
            HWND root = GetAncestor(msg.hwnd, GA_ROOT);
            if (root && TranslateAcceleratorW(root, bz.haccel, &msg))
                continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    code = bz.exit_code;

done:
    InterlockedExchange(&bz.ended, 1);
    bz.running = FALSE;
    bz.started = FALSE;
    bezel__g.eval_sink = NULL;
    bz_run_shutdown_hook();
    bz_tray_remove();
    {
        int i;
        for (i = 0; i < BZ_MAX_WINDOWS; i++)
            if (bz.wins[i].active) bz_destroy_win(&bz.wins[i]);
    }
    while (bz.blobs) {
        BezelBlob *b = bz.blobs;
        bz.blobs = b->next;
        free(b->data);
        free(b);
    }
    if (bz.capture_stream) { IStream_Release(bz.capture_stream); bz.capture_stream = NULL; }
    if (bz.env) { ICoreWebView2Environment_Release(bz.env); bz.env = NULL; }
    if (bz.haccel) { DestroyAcceleratorTable(bz.haccel); bz.haccel = NULL; }
    if (bz.menubar) { DestroyMenu(bz.menubar); bz.menubar = NULL; }
    if (bz.tray_hmenu) { DestroyMenu(bz.tray_hmenu); bz.tray_hmenu = NULL; }
    if (bz.msg_hwnd) { DestroyWindow(bz.msg_hwnd); bz.msg_hwnd = NULL; }
    UnregisterClassW(BZ_WIN_CLASS, instance);
    UnregisterClassW(BZ_MSG_CLASS, instance);
    bz_stop_single_instance();
    if (bz.mirror_dir[0]) {
        bz_rm_rf_w(bz.mirror_dir);
        bz.mirror_dir[0] = 0;
    }
    if (bz.ephemeral_user_data_dir[0]) {
        bz_rm_rf_w(bz.ephemeral_user_data_dir);
        bz.ephemeral_user_data_dir[0] = 0;
    }
    if (SUCCEEDED(ole)) OleUninitialize();
    if (bz.restart) bz_relaunch();
    fflush(stdout);
    return code;
}
