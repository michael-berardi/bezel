/* SPDX-License-Identifier: Apache-2.0
 *
 * bezel_win.c - Bezel platform layer for Windows (Win32 + WebView2, plain C).
 *
 * Build:  cl /O2 /W4 /Iplatform /I<WebView2 SDK>\build\native\include
 *            /c platform\windows\bezel_win.c
 *         (or x86_64-w64-mingw32-gcc with the same include paths)
 * Link:   WebView2LoaderStatic.lib (or WebView2Loader.dll.lib) user32.lib
 *         gdi32.lib shell32.lib shlwapi.lib comdlg32.lib ole32.lib uuid.lib
 *
 * Needs the Evergreen WebView2 Runtime 110 or later: bezel://app is
 * registered as a real custom scheme (ICoreWebView2EnvironmentOptions4), so
 * no virtual host and no localhost port are involved.
 *
 * Platform limits: `vibrancy` is ignored; `transparent` clears the page
 * background over the window background; each asset response is copied once
 * into an IStream; Range requests get the whole body; the tray has an icon
 * and tooltip only, so `title` is the tooltip when `tooltip` is NULL.
 *
 * Launch gap: the window waits for the page. Only macOS shows it sooner, in the
 * page's background colour (bezel__page_background). Not supported here: more
 * than one window, extra window options, window operations and events, menus,
 * file drops, single
 * instance, restart, media permissions, resource paths, folder or multiple
 * selection, a dialog's starting folder, a page origin other than bezel://app,
 * raw bytes, a tray menu or icon, activation and running without a taskbar
 * entry (see docs/desktop.md).
 *
 * Mirror gap: headless and mirror runs keep their WebView2 profile in a
 * separate "-headless" user-data folder. That never touches the app's own
 * profile, but unlike macOS and Linux it is reused by the next mirror run
 * instead of being discarded. The mirror path is not yet run on Windows.
 *
 * WebView2 does not run its callbacks re-entrantly, so IPC messages are
 * re-posted to the window and handled from the plain message loop. That lets
 * an IPC handler open a modal dialog or call bezel_screenshot_png.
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
#define _CRT_RAND_S
#define _CRT_SECURE_NO_WARNINGS
#include <stdlib.h>
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlwapi.h>

#include "WebView2.h"

#define BEZEL_PLATFORM_IMPLEMENTATION
#define BEZEL__SINGLE_WINDOW
#include "bezel_platform.h"

/* Oldest runtime that supports custom scheme registration. */
#define BZ_MIN_RUNTIME L"110.0.1587.40"

#define BZ_WM_EVAL (WM_APP + 1) /* lParam: malloc'd WCHAR* script */
#define BZ_WM_QUIT (WM_APP + 2) /* wParam: exit code */
#define BZ_WM_TRAY (WM_APP + 3)
#define BZ_WM_IPC  (WM_APP + 4) /* lParam: malloc'd UTF-8 message */
#define BZ_TIMER_DEADLINE 1
#define BZ_TRAY_QUIT 1

/* WebView2.h declares its IIDs but the SDK ships no C definitions. */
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

static struct {
    HWND hwnd;
    ICoreWebView2Environment *env;
    ICoreWebView2Controller *controller;
    ICoreWebView2 *view;
    BezelWindowConfig cfg;
    char *entry;
    char *eval_js;
    char *shot_path;
    int auto_exit_ms;
    int dpi;
    BOOL running;
    BOOL has_tasks;     /* an eval and/or screenshot was requested */
    BOOL tasks_pending; /* ...and has not finished yet */
    BOOL loaded;        /* first main-frame load has settled */
    BOOL failed;
    BOOL stopping;
    int exit_code;
    int eval_stage; /* 1: probing as expression, 2: probing as statements */
    IStream *capture_stream;
    int capture_state; /* 0 idle/pending, 1 written, -1 failed */
    BOOL capture_busy;
    BOOL capture_task;
    BOOL tray_shown;
    BOOL tray_pending;
    WCHAR tray_tip[128];
} bz;

static void bz_run_screenshot(void);

/* ---- strings ----------------------------------------------------------- */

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

static void bz_exec(const char *js)
{
    WCHAR *wide = bz.view ? bz_wide(js) : NULL;
    if (wide) ICoreWebView2_ExecuteScript(bz.view, wide, NULL);
    free(wide);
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

/* Every stop goes through the message queue, so the controller is never
 * closed from inside one of its own callbacks. Safe from any thread. */
static void bz_request_stop(int code)
{
    if (bz.hwnd) PostMessageW(bz.hwnd, BZ_WM_QUIT, (WPARAM)code, 0);
}

/* ---- COM plumbing ------------------------------------------------------ */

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

/* Callback objects are static singletons, so reference counts are inert.
 * `var##_Invoke` must be defined first. */
#define BZ_HANDLER(var, Iface, iid)                                           \
    static HRESULT STDMETHODCALLTYPE var##_QI(Iface *self, REFIID riid,       \
                                              void **out)                     \
    {                                                                         \
        return bz_qi(self, riid, &iid, out);                                  \
    }                                                                         \
    static ULONG STDMETHODCALLTYPE var##_AddRef(Iface *self)                  \
    {                                                                         \
        (void)self;                                                           \
        return 2;                                                             \
    }                                                                         \
    static ULONG STDMETHODCALLTYPE var##_Release(Iface *self)                 \
    {                                                                         \
        (void)self;                                                           \
        return 1;                                                             \
    }                                                                         \
    static Iface##Vtbl var##_vtbl = { .QueryInterface = var##_QI,             \
                                      .AddRef = var##_AddRef,                 \
                                      .Release = var##_Release,               \
                                      .Invoke = var##_Invoke };               \
    static Iface var = { &var##_vtbl }

/* ---- bezel:// custom scheme registration ------------------------------- */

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
    *value = NULL; /* use the runtime default */
    return S_OK;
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
    .get_AdditionalBrowserArguments = bz_opt_get_unset,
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
    return bz_qi(self, riid, &BZ_IID_ICoreWebView2CustomSchemeRegistration,
                 out);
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
    (void)self;
    if (!name) return E_POINTER;
    *name = bz_co_dup(L"bezel");
    return *name ? S_OK : E_OUTOFMEMORY;
}
static HRESULT STDMETHODCALLTYPE bz_sch_get_true(ICoreWebView2CustomSchemeRegistration *self,
                                                 BOOL *value)
{
    (void)self;
    if (!value) return E_POINTER;
    *value = TRUE; /* a secure context with a host: bezel://app */
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE bz_sch_put_bool(ICoreWebView2CustomSchemeRegistration *self,
                                                 BOOL value)
{
    (void)self;
    (void)value;
    return E_NOTIMPL;
}
/* Only the app's own pages may request bezel:// resources. */
static HRESULT STDMETHODCALLTYPE bz_sch_get_origins(
    ICoreWebView2CustomSchemeRegistration *self, UINT32 *count,
    LPWSTR **origins)
{
    (void)self;
    if (!count || !origins) return E_POINTER;
    *count = 0;
    *origins = (LPWSTR *)CoTaskMemAlloc(sizeof **origins);
    if (!*origins) return E_OUTOFMEMORY;
    (*origins)[0] = bz_co_dup(L"bezel://app");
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

/* ---- startup eval and screenshot --------------------------------------- */

static void bz_tasks_finished(void)
{
    bz.tasks_pending = FALSE;
    if (bezel__g.headless)
        bz_request_stop(bz.failed ? BEZEL_EXIT_FAILED : BEZEL_EXIT_OK);
}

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
BZ_HANDLER(bz_on_capture, ICoreWebView2CapturePreviewCompletedHandler,
           BZ_IID_ICoreWebView2CapturePreviewCompletedHandler);

/* Starts a PNG capture of the web view. Returns FALSE if it cannot start. */
static BOOL bz_capture(const char *path, BOOL task)
{
    WCHAR *wide = bz_wide(path);
    IStream *stream = NULL;
    HRESULT hr = E_FAIL;

    if (wide && bz.view && !bz.capture_busy)
        hr = SHCreateStreamOnFileEx(wide,
                                    STGM_CREATE | STGM_WRITE |
                                        STGM_SHARE_EXCLUSIVE,
                                    FILE_ATTRIBUTE_NORMAL, TRUE, NULL,
                                    &stream);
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
        bz.view, COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_PNG, stream,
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

/* The probe script only defines a function, so its result is "0" exactly
 * when the source parses in that form; user code has not run yet. */
static HRESULT STDMETHODCALLTYPE bz_on_probe_Invoke(
    ICoreWebView2ExecuteScriptCompletedHandler *self, HRESULT hr,
    LPCWSTR result)
{
    (void)self;
    if (bz.eval_stage != 1 && bz.eval_stage != 2) return S_OK;
    if (SUCCEEDED(hr) && result && !lstrcmpW(result, L"0")) {
        unsigned r[4] = { 0, 0, 0, 0 };
        char token[40], *js;
        int i;
        for (i = 0; i < 4; i++) rand_s(&r[i]);
        snprintf(token, sizeof token, "%08x%08x%08x%08x", r[0], r[1], r[2],
                 r[3]);
        js = bezel__eval_run_js(bz.eval_js, bz.eval_stage == 1, token);
        bz.eval_stage = 3; /* running */
        if (!js) {
            bz_eval_result(0, "out of memory");
            return S_OK;
        }
        bezel__g.eval_sink = bz_eval_result;
        bz_exec(js);
        free(js);
    } else if (bz.eval_stage == 1) {
        bz_probe_eval(0);
    } else {
        bz_eval_result(0, "SyntaxError: the eval source does not parse");
    }
    return S_OK;
}
BZ_HANDLER(bz_on_probe, ICoreWebView2ExecuteScriptCompletedHandler,
           BZ_IID_ICoreWebView2ExecuteScriptCompletedHandler);

/* The source runs as the body of an async function. When it parses as one
 * expression its value is the result; otherwise it is a statement list and
 * must use `return`. */
static void bz_probe_eval(int expr)
{
    char *js = bezel__eval_probe_js(bz.eval_js, expr);
    WCHAR *wide = bz_wide(js);
    HRESULT hr = E_OUTOFMEMORY;
    bz.eval_stage = expr ? 1 : 2;
    if (wide) hr = ICoreWebView2_ExecuteScript(bz.view, wide, &bz_on_probe);
    free(wide);
    free(js);
    if (FAILED(hr)) bz_eval_result(0, "could not run the eval source");
}

static void bz_first_load_settled(BOOL failed)
{
    if (bz.loaded) return;
    bz.loaded = TRUE;
    if (failed) bz.failed = TRUE;
    if (!bz.has_tasks) return;
    if (bz.failed) bz_tasks_finished(); /* nothing useful to run or capture */
    else if (bz.eval_js) bz_probe_eval(1);
    else bz_run_screenshot();
}

/* ---- WebView2 events --------------------------------------------------- */

static HRESULT STDMETHODCALLTYPE bz_on_resource_Invoke(
    ICoreWebView2WebResourceRequestedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2WebResourceRequestedEventArgs *args)
{
    ICoreWebView2WebResourceRequest *request = NULL;
    ICoreWebView2WebResourceResponse *response = NULL;
    LPWSTR wuri = NULL, wmethod = NULL;
    WCHAR *wheaders;
    char *uri;
    const BezelAsset *asset = NULL;
    IStream *body = NULL;
    BezelBuf headers = { NULL, 0, 0, 0 };
    const char *reason = "Method Not Allowed";
    int status = 405;

    (void)self;
    (void)sender;
    if (!bz.env ||
        FAILED(ICoreWebView2WebResourceRequestedEventArgs_get_Request(
            args, &request)) ||
        !request)
        return S_OK;
    ICoreWebView2WebResourceRequest_get_Uri(request, &wuri);
    ICoreWebView2WebResourceRequest_get_Method(request, &wmethod);
    ICoreWebView2WebResourceRequest_Release(request);
    uri = bz_utf8(wuri);
    if (wmethod && (!lstrcmpiW(wmethod, L"GET") || !lstrcmpiW(wmethod, L"HEAD")))
        status = bezel__resolve_url(uri, &asset);

    bezel__buf_str(&headers, "Cache-Control: no-store\r\n"
                             "X-Content-Type-Options: nosniff\r\n"
                             "Content-Type: ");
    if (status == 200) {
        reason = "OK";
        bezel__buf_str(&headers, asset->mime);
        if (*bezel__csp()) {
            bezel__buf_str(&headers, "\r\nContent-Security-Policy: ");
            bezel__buf_str(&headers, bezel__csp());
        }
        if (asset->len <= 0xFFFFFFFFu)
            body = SHCreateMemStream(asset->bytes, (UINT)asset->len);
    } else {
        static const char text[] = "Not available";
        reason = status == 404 ? "Not Found"
               : status == 400 ? "Bad Request" : reason;
        bezel__buf_str(&headers, "text/plain; charset=utf-8");
        body = SHCreateMemStream((const BYTE *)text, sizeof text - 1);
        if (bezel__g.diag || (uri && bz.entry && !strcmp(uri, bz.entry)))
            fprintf(stderr, "[bezel:asset] %d %s\n", status, uri ? uri : "");
        if (!bz.loaded && uri && bz.entry && !strcmp(uri, bz.entry))
            bz.failed = TRUE;
    }
    wheaders = bz_wide(headers.p);
    if (wheaders) {
        WCHAR *wreason = bz_wide(reason);
        if (wreason &&
            SUCCEEDED(ICoreWebView2Environment_CreateWebResourceResponse(
                bz.env, body, status, wreason, wheaders, &response)) &&
            response) {
            ICoreWebView2WebResourceRequestedEventArgs_put_Response(args,
                                                                    response);
            ICoreWebView2WebResourceResponse_Release(response);
        }
        free(wreason);
    }
    free(wheaders);
    free(headers.p);
    if (body) IStream_Release(body);
    free(uri);
    CoTaskMemFree(wuri);
    CoTaskMemFree(wmethod);
    return S_OK;
}
BZ_HANDLER(bz_on_resource, ICoreWebView2WebResourceRequestedEventHandler,
           BZ_IID_ICoreWebView2WebResourceRequestedEventHandler);

static HRESULT STDMETHODCALLTYPE bz_on_message_Invoke(
    ICoreWebView2WebMessageReceivedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2WebMessageReceivedEventArgs *args)
{
    LPWSTR wsource = NULL, wtext = NULL;
    char *source, *text = NULL;

    (void)self;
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
        /* Handled from the message loop; see the note at the top. */
        if (text && !PostMessageW(bz.hwnd, BZ_WM_IPC, 0, (LPARAM)text))
            free(text);
    }
    free(source);
    CoTaskMemFree(wsource);
    CoTaskMemFree(wtext);
    return S_OK;
}
BZ_HANDLER(bz_on_message, ICoreWebView2WebMessageReceivedEventHandler,
           BZ_IID_ICoreWebView2WebMessageReceivedEventHandler);

/* The main frame only ever shows trusted origins, so the bridge is never
 * exposed to remote content. Links the user clicks to anywhere else open in
 * the default browser. */
static HRESULT STDMETHODCALLTYPE bz_on_nav_start_Invoke(
    ICoreWebView2NavigationStartingEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2NavigationStartingEventArgs *args)
{
    LPWSTR wuri = NULL;
    char *uri;
    BOOL by_user = FALSE;

    (void)self;
    (void)sender;
    ICoreWebView2NavigationStartingEventArgs_get_Uri(args, &wuri);
    uri = bz_utf8(wuri);
    if (!bz_uri_allowed(uri)) {
        ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
        ICoreWebView2NavigationStartingEventArgs_get_IsUserInitiated(args,
                                                                     &by_user);
        if (by_user) bz_open_external(wuri);
        else fprintf(stderr, "bezel: blocked navigation to %s\n",
                     uri ? uri : "");
    }
    free(uri);
    CoTaskMemFree(wuri);
    return S_OK;
}
BZ_HANDLER(bz_on_nav_start, ICoreWebView2NavigationStartingEventHandler,
           BZ_IID_ICoreWebView2NavigationStartingEventHandler);

static HRESULT STDMETHODCALLTYPE bz_on_nav_done_Invoke(
    ICoreWebView2NavigationCompletedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2NavigationCompletedEventArgs *args)
{
    BOOL ok = FALSE;
    COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;

    (void)self;
    (void)sender;
    ICoreWebView2NavigationCompletedEventArgs_get_IsSuccess(args, &ok);
    ICoreWebView2NavigationCompletedEventArgs_get_WebErrorStatus(args, &status);
    if (!ok && status == COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED)
        return S_OK; /* our own policy cancelling a navigation */
    if (!ok)
        fprintf(stderr, "bezel: page load failed (web error %d)\n",
                (int)status);
    bz_first_load_settled(!ok);
    return S_OK;
}
BZ_HANDLER(bz_on_nav_done, ICoreWebView2NavigationCompletedEventHandler,
           BZ_IID_ICoreWebView2NavigationCompletedEventHandler);

static HRESULT STDMETHODCALLTYPE bz_on_new_window_Invoke(
    ICoreWebView2NewWindowRequestedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2NewWindowRequestedEventArgs *args)
{
    LPWSTR wuri = NULL;
    char *uri;
    BOOL by_user = FALSE;

    (void)self;
    ICoreWebView2NewWindowRequestedEventArgs_put_Handled(args, TRUE);
    ICoreWebView2NewWindowRequestedEventArgs_get_Uri(args, &wuri);
    ICoreWebView2NewWindowRequestedEventArgs_get_IsUserInitiated(args,
                                                                 &by_user);
    uri = bz_utf8(wuri);
    if (uri && bezel__origin_trusted(uri)) /* single window */
        ICoreWebView2_Navigate(sender, wuri);
    else if (by_user)
        bz_open_external(wuri);
    free(uri);
    CoTaskMemFree(wuri);
    return S_OK;
}
BZ_HANDLER(bz_on_new_window, ICoreWebView2NewWindowRequestedEventHandler,
           BZ_IID_ICoreWebView2NewWindowRequestedEventHandler);

static HRESULT STDMETHODCALLTYPE bz_on_process_failed_Invoke(
    ICoreWebView2ProcessFailedEventHandler *self, ICoreWebView2 *sender,
    ICoreWebView2ProcessFailedEventArgs *args)
{
    COREWEBVIEW2_PROCESS_FAILED_KIND kind =
        COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;

    (void)self;
    ICoreWebView2ProcessFailedEventArgs_get_ProcessFailedKind(args, &kind);
    if (kind != COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED &&
        kind != COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED)
        return S_OK; /* helper processes recover on their own */
    fprintf(stderr, "bezel: the web content process exited unexpectedly\n");
    if (bezel__g.headless || bz.tasks_pending ||
        kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
        bz.failed = TRUE;
        bz_request_stop(BEZEL_EXIT_FAILED);
    } else {
        ICoreWebView2_Reload(sender);
    }
    return S_OK;
}
BZ_HANDLER(bz_on_process_failed, ICoreWebView2ProcessFailedEventHandler,
           BZ_IID_ICoreWebView2ProcessFailedEventHandler);

/* Headless only: alert/confirm/prompt are logged and dismissed so they can
 * never block an agent. */
static HRESULT STDMETHODCALLTYPE bz_on_dialog_Invoke(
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
BZ_HANDLER(bz_on_dialog, ICoreWebView2ScriptDialogOpeningEventHandler,
           BZ_IID_ICoreWebView2ScriptDialogOpeningEventHandler);

/* ---- window ------------------------------------------------------------ */

static int bz_px(int points)
{
    return MulDiv(points, bz.dpi, 96);
}

static void bz_resize(void)
{
    RECT bounds;
    if (!bz.controller || !GetClientRect(bz.hwnd, &bounds)) return;
    ICoreWebView2Controller_put_Bounds(bz.controller, bounds);
}

static void bz_show_window(void)
{
    if (bezel__g.headless) {
        /* Shown, but fully transparent, click-through, never activated and
         * behind every other window, so the page renders and animates as it
         * does for a user. */
        ShowWindow(bz.hwnd, SW_SHOWNOACTIVATE);
        SetWindowPos(bz.hwnd, HWND_BOTTOM, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    } else {
        ShowWindow(bz.hwnd, SW_SHOW);
        SetForegroundWindow(bz.hwnd);
    }
}

/* Adds the script so that it runs in the top frame only. */
static void bz_add_script(const char *source)
{
    BezelBuf js = { NULL, 0, 0, 0 };
    WCHAR *wide;
    bezel__buf_str(&js, "if(window===window.top){");
    bezel__buf_str(&js, source);
    bezel__buf_str(&js, "\n}");
    wide = bz_wide(js.p);
    if (wide)
        ICoreWebView2_AddScriptToExecuteOnDocumentCreated(bz.view, wide, NULL);
    free(wide);
    free(js.p);
}

static HRESULT STDMETHODCALLTYPE bz_on_controller_Invoke(
    ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *self,
    HRESULT hr, ICoreWebView2Controller *controller)
{
    ICoreWebView2Settings *settings = NULL;
    EventRegistrationToken token;
    WCHAR *entry;

    (void)self;
    if (bz.stopping) return S_OK;
    if (FAILED(hr) || !controller ||
        FAILED(ICoreWebView2Controller_get_CoreWebView2(controller,
                                                        &bz.view)) ||
        !bz.view) {
        fprintf(stderr, "bezel: could not create the web view (0x%08lx)\n",
                (unsigned long)hr);
        bz.failed = TRUE;
        bz_request_stop(BEZEL_EXIT_FAILED);
        return S_OK;
    }
    bz.controller = controller;
    ICoreWebView2Controller_AddRef(controller);

    if (SUCCEEDED(ICoreWebView2_get_Settings(bz.view, &settings)) && settings) {
        BOOL dev = bz.cfg.devtools != 0;
        ICoreWebView2Settings_put_AreDevToolsEnabled(settings, dev);
        ICoreWebView2Settings_put_AreDefaultContextMenusEnabled(settings, dev);
        ICoreWebView2Settings_put_IsStatusBarEnabled(settings, FALSE);
        ICoreWebView2Settings_put_IsZoomControlEnabled(settings, FALSE);
        ICoreWebView2Settings_put_AreHostObjectsAllowed(settings, FALSE);
        if (bezel__g.headless)
            ICoreWebView2Settings_put_AreDefaultScriptDialogsEnabled(settings,
                                                                     FALSE);
        ICoreWebView2Settings_Release(settings);
    }
    if (bz.cfg.transparent) {
        ICoreWebView2Controller2 *controller2 = NULL;
        COREWEBVIEW2_COLOR clear = { 0, 0, 0, 0 };
        if (SUCCEEDED(ICoreWebView2Controller_QueryInterface(
                controller, &BZ_IID_ICoreWebView2Controller2,
                (void **)&controller2)) &&
            controller2) {
            ICoreWebView2Controller2_put_DefaultBackgroundColor(controller2,
                                                                clear);
            ICoreWebView2Controller2_Release(controller2);
        }
    }

    ICoreWebView2_AddWebResourceRequestedFilter(
        bz.view, L"bezel://*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    ICoreWebView2_add_WebResourceRequested(bz.view, &bz_on_resource, &token);
    ICoreWebView2_add_WebMessageReceived(bz.view, &bz_on_message, &token);
    ICoreWebView2_add_NavigationStarting(bz.view, &bz_on_nav_start, &token);
    ICoreWebView2_add_NavigationCompleted(bz.view, &bz_on_nav_done, &token);
    ICoreWebView2_add_NewWindowRequested(bz.view, &bz_on_new_window, &token);
    ICoreWebView2_add_ProcessFailed(bz.view, &bz_on_process_failed, &token);
    if (bezel__g.headless)
        ICoreWebView2_add_ScriptDialogOpening(bz.view, &bz_on_dialog, &token);
    bz_add_script(bezel__runtime_js);
    if (bezel__g.diag) bz_add_script(bezel__diag_js);

    bz_resize();
    ICoreWebView2Controller_put_IsVisible(controller, TRUE);
    bz_show_window();
    entry = bz_wide(bz.entry);
    if (!entry || FAILED(ICoreWebView2_Navigate(bz.view, entry))) {
        fprintf(stderr, "bezel: invalid entry URL\n");
        bz.failed = TRUE;
        bz_request_stop(BEZEL_EXIT_USAGE);
    }
    free(entry);
    return S_OK;
}
BZ_HANDLER(bz_on_controller,
           ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
           BZ_IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler);

static HRESULT STDMETHODCALLTYPE bz_on_environment_Invoke(
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *self,
    HRESULT hr, ICoreWebView2Environment *environment)
{
    (void)self;
    if (bz.stopping) return S_OK;
    if (SUCCEEDED(hr) && environment) {
        bz.env = environment;
        ICoreWebView2Environment_AddRef(environment);
        hr = ICoreWebView2Environment_CreateCoreWebView2Controller(
            environment, bz.hwnd, &bz_on_controller);
    }
    if (FAILED(hr)) {
        fprintf(stderr,
                "bezel: WebView2 is unavailable (0x%08lx); install the "
                "Evergreen WebView2 Runtime 110 or later\n",
                (unsigned long)hr);
        bz.failed = TRUE;
        bz_request_stop(BEZEL_EXIT_FAILED);
    }
    return S_OK;
}
BZ_HANDLER(bz_on_environment,
           ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
           BZ_IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler);

static void bz_tray_remove(void)
{
    NOTIFYICONDATAW icon;
    if (!bz.tray_shown) return;
    memset(&icon, 0, sizeof icon);
    icon.cbSize = sizeof icon;
    icon.hWnd = bz.hwnd;
    icon.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &icon);
    bz.tray_shown = FALSE;
}

static void bz_tray_apply(void)
{
    NOTIFYICONDATAW icon;
    bz.tray_pending = FALSE;
    if (bezel__g.headless || !bz.hwnd) return;
    memset(&icon, 0, sizeof icon);
    icon.cbSize = sizeof icon;
    icon.hWnd = bz.hwnd;
    icon.uID = 1;
    icon.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    icon.uCallbackMessage = BZ_WM_TRAY;
    icon.hIcon = (HICON)GetClassLongPtrW(bz.hwnd, GCLP_HICON);
    lstrcpynW(icon.szTip, bz.tray_tip, ARRAYSIZE(icon.szTip));
    if (Shell_NotifyIconW(bz.tray_shown ? NIM_MODIFY : NIM_ADD, &icon))
        bz.tray_shown = TRUE;
}

static void bz_tray_menu(void)
{
    HMENU menu = CreatePopupMenu();
    POINT at;
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, BZ_TRAY_QUIT, L"Quit");
    GetCursorPos(&at);
    SetForegroundWindow(bz.hwnd); /* so the menu closes on an outside click */
    if (TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                       at.x, at.y, 0, bz.hwnd, NULL) == BZ_TRAY_QUIT)
        bz_request_stop(BEZEL_EXIT_OK);
    DestroyMenu(menu);
}

static void bz_shutdown(int code)
{
    if (bz.stopping) return;
    bz.stopping = TRUE;
    bz.exit_code = code;
    if (bz.controller) ICoreWebView2Controller_Close(bz.controller);
    DestroyWindow(bz.hwnd);
}

static LRESULT CALLBACK bz_wndproc(HWND hwnd, UINT message, WPARAM wparam,
                                   LPARAM lparam)
{
    switch (message) {
    case WM_SIZE:
        bz_resize();
        return 0;
    case WM_SETFOCUS:
        if (bz.controller)
            ICoreWebView2Controller_MoveFocus(
                bz.controller, COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        return 0;
    case WM_GETMINMAXINFO:
        if (bz.cfg.min_w > 0 || bz.cfg.min_h > 0) {
            MINMAXINFO *info = (MINMAXINFO *)lparam;
            RECT frame = { 0, 0, bz_px(bz.cfg.min_w > 0 ? bz.cfg.min_w : 1),
                           bz_px(bz.cfg.min_h > 0 ? bz.cfg.min_h : 1) };
            AdjustWindowRectEx(&frame,
                               (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE),
                               FALSE,
                               (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
            info->ptMinTrackSize.x = frame.right - frame.left;
            info->ptMinTrackSize.y = frame.bottom - frame.top;
        }
        return 0;
    case WM_DPICHANGED: {
        const RECT *suggested = (const RECT *)lparam;
        bz.dpi = HIWORD(wparam);
        SetWindowPos(hwnd, NULL, suggested->left, suggested->top,
                     suggested->right - suggested->left,
                     suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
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
    case BZ_WM_EVAL:
        if (bz.view && !bz.stopping)
            ICoreWebView2_ExecuteScript(bz.view, (const WCHAR *)lparam, NULL);
        free((void *)lparam);
        return 0;
    case BZ_WM_IPC: {
        char *text = (char *)lparam;
        char *reply = bz.stopping ? NULL : bezel__dispatch(text);
        free(text);
        if (reply) {
            bz_exec(reply);
            bezel_free(reply);
        }
        return 0;
    }
    case BZ_WM_QUIT:
        bz_shutdown((int)wparam);
        return 0;
    case BZ_WM_TRAY:
        if (LOWORD(lparam) == WM_LBUTTONUP) {
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
        } else if (LOWORD(lparam) == WM_RBUTTONUP) {
            bz_tray_menu();
        }
        return 0;
    case WM_DESTROY:
        if (!bz.stopping) { /* closed by the user */
            bz.stopping = TRUE;
            bz.exit_code = BEZEL_EXIT_OK;
            if (bz.controller) ICoreWebView2Controller_Close(bz.controller);
        }
        bz_tray_remove();
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
}

/* %LOCALAPPDATA%\<exe name>\WebView2[-headless]: writable, and reused, so
 * repeated agent runs do not pile up profile folders. */
static void bz_user_data_dir(WCHAR *out, size_t cap, BOOL headless)
{
    WCHAR exe[MAX_PATH], base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (!n || n >= MAX_PATH) {
        n = GetTempPathW(MAX_PATH, base);
        if (!n || n >= MAX_PATH) lstrcpyW(base, L".");
    }
    if (!GetModuleFileNameW(NULL, exe, MAX_PATH)) lstrcpyW(exe, L"bezel");
    exe[MAX_PATH - 1] = 0;
    PathStripPathW(exe);
    PathRemoveExtensionW(exe);
    _snwprintf(out, cap, L"%ls\\%ls\\WebView2%ls", base, exe,
               headless ? L"-headless" : L"");
    out[cap - 1] = 0;
}

/* ---- C API ------------------------------------------------------------- */

int bezel_run(const BezelWindowConfig *cfg, const char *entry_url,
              const char *startup_eval_js, const char *screenshot_path,
              int auto_exit_ms)
{
    static const WCHAR class_name[] = L"BezelWindow";
    BezelWindowConfig defaults = BEZEL_WINDOW_CONFIG_DEFAULT;
    HINSTANCE instance = GetModuleHandleW(NULL);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    WNDCLASSEXW wc;
    WCHAR data_dir[MAX_PATH * 2], *title;
    DWORD style, ex_style = 0;
    RECT frame;
    HRESULT com, hr;
    HDC screen;
    MSG msg;
    int code;

    if (!cfg) cfg = &defaults;
    if (bz.running) {
        fprintf(stderr, "bezel: bezel_run is already running\n");
        return BEZEL_EXIT_USAGE;
    }
    /* Per-monitor DPI awareness, when the OS has it (Windows 10 1703+). */
    if (user32) {
        typedef BOOL(WINAPI *SetContext)(HANDLE);
        SetContext set_context = (SetContext)(void (*)(void))GetProcAddress(
            user32, "SetProcessDpiAwarenessContext");
        if (set_context) set_context((HANDLE)(INT_PTR)-4);
    }
    com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
        fprintf(stderr, "bezel: COM initialization failed\n");
        return BEZEL_EXIT_USAGE;
    }

    /* Reset everything except a tray request made before the run. */
    {
        BOOL tray_pending = bz.tray_pending;
        WCHAR tip[ARRAYSIZE(bz.tray_tip)];
        memcpy(tip, bz.tray_tip, sizeof tip);
        memset(&bz, 0, sizeof bz);
        memcpy(bz.tray_tip, tip, sizeof tip);
        bz.tray_pending = tray_pending;
    }
    bz.cfg = *cfg;
    bz.cfg.title = NULL; /* the caller's string is not ours to keep */
    bezel__g.headless = cfg->headless != 0;
    bezel__g.diag = cfg->headless || cfg->devtools;
    bezel__g.eval_window = bezel__eval_window;
    bezel__g.eval_sink = NULL;
    bezel__g.eval_token[0] = 0;
    bz.entry = bezel__strdup(bezel__set_entry(entry_url));
    bz.eval_js = startup_eval_js && *startup_eval_js
        ? bezel__strdup(startup_eval_js) : NULL;
    bz.shot_path = screenshot_path && *screenshot_path
        ? bezel__strdup(screenshot_path) : NULL;
    bz.auto_exit_ms = auto_exit_ms;
    bz.has_tasks = bz.eval_js || bz.shot_path;
    bz.tasks_pending = bz.has_tasks;
    bz.exit_code = BEZEL_EXIT_OK;
    screen = GetDC(NULL);
    bz.dpi = screen ? GetDeviceCaps(screen, LOGPIXELSX) : 96;
    if (screen) ReleaseDC(NULL, screen);
    code = bezel__start_app();
    if (code) goto done;

    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = bz_wndproc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = class_name;
    RegisterClassExW(&wc);

    if (cfg->headless) {
        style = WS_POPUP;
        ex_style = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
                   WS_EX_NOACTIVATE;
    } else if (cfg->frameless) {
        style = WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU;
        if (cfg->resizable) style |= WS_THICKFRAME | WS_MAXIMIZEBOX;
    } else {
        style = WS_OVERLAPPEDWINDOW;
        if (!cfg->resizable) style &= ~(DWORD)(WS_THICKFRAME | WS_MAXIMIZEBOX);
    }
    frame.left = frame.top = 0;
    frame.right = bz_px(cfg->width > 0 ? cfg->width : 1024);
    frame.bottom = bz_px(cfg->height > 0 ? cfg->height : 720);
    AdjustWindowRectEx(&frame, style, FALSE, ex_style);
    title = bz_wide(cfg->title && *cfg->title ? cfg->title : "Bezel");
    bz.hwnd = CreateWindowExW(ex_style, class_name, title ? title : L"Bezel",
                              style, cfg->headless ? 0 : CW_USEDEFAULT,
                              cfg->headless ? 0 : CW_USEDEFAULT,
                              frame.right - frame.left,
                              frame.bottom - frame.top, NULL, NULL, instance,
                              NULL);
    free(title);
    if (!bz.hwnd) {
        fprintf(stderr, "bezel: could not create the window\n");
        code = BEZEL_EXIT_FAILED;
        goto done;
    }
    if (cfg->headless) SetLayeredWindowAttributes(bz.hwnd, 0, 0, LWA_ALPHA);
    bz.running = TRUE;
    if (bz.tray_pending) bz_tray_apply();
    if (auto_exit_ms > 0)
        SetTimer(bz.hwnd, BZ_TIMER_DEADLINE, (UINT)auto_exit_ms, NULL);

    bz_user_data_dir(data_dir, ARRAYSIZE(data_dir), cfg->headless != 0);
    hr = CreateCoreWebView2EnvironmentWithOptions(NULL, data_dir, &bz_options,
                                                  &bz_on_environment);
    if (FAILED(hr)) {
        fprintf(stderr,
                "bezel: WebView2 is unavailable (0x%08lx); install the "
                "Evergreen WebView2 Runtime 110 or later\n",
                (unsigned long)hr);
        bz.failed = TRUE;
        bz_shutdown(BEZEL_EXIT_FAILED);
    }
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    code = bz.exit_code;

done:
    bz.running = FALSE;
    bz.hwnd = NULL;
    bezel__g.eval_sink = NULL;
    if (bz.capture_stream) IStream_Release(bz.capture_stream);
    if (bz.view) ICoreWebView2_Release(bz.view);
    if (bz.controller) ICoreWebView2Controller_Release(bz.controller);
    if (bz.env) ICoreWebView2Environment_Release(bz.env);
    bz.capture_stream = NULL;
    bz.view = NULL;
    bz.controller = NULL;
    bz.env = NULL;
    free(bz.entry);
    free(bz.eval_js);
    free(bz.shot_path);
    bz.entry = bz.eval_js = bz.shot_path = NULL;
    UnregisterClassW(class_name, instance);
    if (SUCCEEDED(com)) CoUninitialize();
    fflush(stdout);
    return code;
}

void bezel_quit(int exit_code)
{
    bz_request_stop(exit_code);
}

int bezel_eval_js(const char *js)
{
    WCHAR *wide = bz_wide(js);
    if (!wide) return -1;
    /* Posted, so this is safe from any thread. */
    if (!bz.hwnd || !PostMessageW(bz.hwnd, BZ_WM_EVAL, 0, (LPARAM)wide)) {
        free(wide);
        return -1;
    }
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
    WCHAR *wide = bz_wide(title);
    BOOL ok = wide && bz.hwnd && SetWindowTextW(bz.hwnd, wide);
    free(wide);
    return ok ? 0 : -1;
}

/* Builds "Files (*.a;*.b)\0*.a;*.b\0All Files\0*.*\0\0" for the dialog. */
static WCHAR *bz_filter(const char *extensions_csv)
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
        if (!*token || used + wcslen(token) + 4 >= ARRAYSIZE(patterns))
            continue;
        used += (size_t)_snwprintf(patterns + used,
                                   ARRAYSIZE(patterns) - used, L"%ls*.%ls",
                                   used ? L";" : L"", token);
    }
    free(csv);
    cap = 2 * used + 64;
    out = p = (WCHAR *)calloc(cap, sizeof *out); /* zeroed: ends in \0\0 */
    if (!out) return NULL;
    if (used) {
        p += _snwprintf(p, cap, L"Files (%ls)", patterns) + 1;
        memcpy(p, patterns, (used + 1) * sizeof *p);
        p += used + 1;
    }
    memcpy(p, all, sizeof all - sizeof(WCHAR));
    return out;
}

static char *bz_file_dialog(const char *title, const char *extensions_csv,
                            const char *default_name, BOOL save)
{
    OPENFILENAMEW dialog;
    WCHAR path[4096];
    WCHAR *wtitle, *wfilter, *wname;
    BOOL ok;

    if (bezel__g.headless) return NULL; /* dialogs never block an agent */
    wtitle = bz_wide(title);
    wfilter = bz_filter(extensions_csv);
    wname = bz_wide(default_name);
    path[0] = 0;
    if (wname) lstrcpynW(path, PathFindFileNameW(wname), ARRAYSIZE(path));
    memset(&dialog, 0, sizeof dialog);
    dialog.lStructSize = sizeof dialog;
    dialog.hwndOwner = bz.hwnd;
    dialog.lpstrFilter = wfilter;
    dialog.lpstrFile = path;
    dialog.nMaxFile = ARRAYSIZE(path);
    dialog.lpstrTitle = wtitle && *wtitle ? wtitle : NULL;
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
                   OFN_HIDEREADONLY |
                   (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    ok = save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog);
    free(wtitle);
    free(wfilter);
    free(wname);
    return ok ? bz_utf8(path) : NULL;
}

char *bezel_dialog_open_file(const char *title, const char *extensions_csv)
{
    return bz_file_dialog(title, extensions_csv, NULL, FALSE);
}

char *bezel_dialog_save_file(const char *title, const char *default_name)
{
    return bz_file_dialog(title, NULL, default_name, TRUE);
}

static BOOL bz_open_clipboard(void)
{
    int tries;
    for (tries = 0; tries < 10; tries++) { /* another app may hold it */
        if (OpenClipboard(bz.hwnd)) return TRUE;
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
        if (!ok) GlobalFree(block); /* on success the clipboard owns it */
    }
    free(wide);
    return ok ? 0 : -1;
}

int bezel_tray_set(const char *title, const char *tooltip)
{
    const char *tip = tooltip && *tooltip ? tooltip : title;
    WCHAR *wide;

    if (!title && !tooltip) {
        bz.tray_pending = FALSE;
        bz_tray_remove();
        return 0;
    }
    wide = bz_wide(tip ? tip : "");
    if (!wide) return -1;
    lstrcpynW(bz.tray_tip, wide, ARRAYSIZE(bz.tray_tip));
    free(wide);
    if (!bz.running) { /* remember it until the app is up */
        bz.tray_pending = TRUE;
        return 0;
    }
    bz_tray_apply();
    return (bz.tray_shown || bezel__g.headless) ? 0 : -1;
}

int bezel_screenshot_png(const char *out_path)
{
    ULONGLONG deadline = GetTickCount64() + 10000;
    MSG msg;

    if (!out_path || !*out_path || !bz.view) return -1;
    if (!bz_capture(out_path, FALSE)) return -1;
    /* The capture completes on this thread, so keep its loop turning. */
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
