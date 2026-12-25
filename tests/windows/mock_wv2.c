/* SPDX-License-Identifier: Apache-2.0
 * Minimal x86_64 EmbeddedBrowserWebView.dll test double for Wine:
 * verifies bezel_win.c's registry discovery, LoadLibraryExW, and
 * ICoreWebView2EnvironmentOptions / Options4 / CustomSchemeRegistration COM
 * vtables without needing Chromium to render in Wine. */
#define COBJMACROS
#define CINTERFACE
#define WIN32_LEAN_AND_MEAN
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include "windows/webview2_shim.h"

static const GUID M_IID_EnvOpt = {
    0x2fde08a8, 0x1e9a, 0x4766,
    { 0x8c, 0x05, 0x95, 0xa9, 0xce, 0xb9, 0xd1, 0xc5 }
};
static const GUID M_IID_EnvOpt4 = {
    0xac52d13f, 0x0d38, 0x475a,
    { 0x9d, 0xca, 0x87, 0x65, 0x80, 0xd6, 0x79, 0x3e }
};

__declspec(dllexport) HRESULT STDAPICALLTYPE
CreateWebViewEnvironmentWithOptionsInternal(
    BOOL checkRunningInstance, int runtimeType, PCWSTR userDataFolder,
    IUnknown *environmentOptions,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *handler)
{
    ICoreWebView2EnvironmentOptions *opt = NULL;
    ICoreWebView2EnvironmentOptions4 *opt4 = NULL;
    LPWSTR ver = NULL;
    UINT32 scount = 0;
    ICoreWebView2CustomSchemeRegistration **schemes = NULL;
    FILE *f;
    WCHAR log_path[MAX_PATH * 2];

    if (!GetEnvironmentVariableW(L"BEZEL_MOCK_WV2_LOG", log_path,
                                 ARRAYSIZE(log_path)))
        lstrcpyW(log_path, L"mock_wv2.log");

    f = _wfopen(log_path, L"w");
    if (f) {
        fprintf(f, "check=%d runtimeType=%d\n", (int)checkRunningInstance,
                runtimeType);
        if (userDataFolder) {
            char u8[1024];
            WideCharToMultiByte(CP_UTF8, 0, userDataFolder, -1, u8, sizeof u8,
                                NULL, NULL);
            fprintf(f, "userData=%s\n", u8);
        }
        if (environmentOptions &&
            SUCCEEDED(IUnknown_QueryInterface(environmentOptions, &M_IID_EnvOpt,
                                              (void **)&opt)) && opt) {
            if (SUCCEEDED(ICoreWebView2EnvironmentOptions_get_TargetCompatibleBrowserVersion(
                    opt, &ver)) && ver) {
                char u8[128];
                WideCharToMultiByte(CP_UTF8, 0, ver, -1, u8, sizeof u8, NULL, NULL);
                fprintf(f, "targetVer=%s\n", u8);
                CoTaskMemFree(ver);
            }
            ICoreWebView2EnvironmentOptions_Release(opt);
        }
        if (environmentOptions &&
            SUCCEEDED(IUnknown_QueryInterface(environmentOptions, &M_IID_EnvOpt4,
                                              (void **)&opt4)) && opt4) {
            if (SUCCEEDED(ICoreWebView2EnvironmentOptions4_GetCustomSchemeRegistrations(
                    opt4, &scount, &schemes)) && schemes && scount > 0) {
                LPWSTR sname = NULL;
                BOOL sec = FALSE, auth = FALSE;
                UINT32 ocount = 0;
                LPWSTR *origins = NULL;
                ICoreWebView2CustomSchemeRegistration_get_SchemeName(schemes[0], &sname);
                ICoreWebView2CustomSchemeRegistration_get_TreatAsSecure(schemes[0], &sec);
                ICoreWebView2CustomSchemeRegistration_get_HasAuthorityComponent(schemes[0], &auth);
                ICoreWebView2CustomSchemeRegistration_GetAllowedOrigins(schemes[0], &ocount, &origins);
                if (sname) {
                    char u8[64];
                    WideCharToMultiByte(CP_UTF8, 0, sname, -1, u8, sizeof u8, NULL, NULL);
                    fprintf(f, "scheme=%s secure=%d auth=%d\n", u8, (int)sec, (int)auth);
                    CoTaskMemFree(sname);
                }
                if (origins && ocount > 0) {
                    char u8[128];
                    WideCharToMultiByte(CP_UTF8, 0, origins[0], -1, u8, sizeof u8, NULL, NULL);
                    fprintf(f, "origin=%s\n", u8);
                    CoTaskMemFree(origins[0]);
                }
                CoTaskMemFree(origins);
                CoTaskMemFree(schemes);
            }
            ICoreWebView2EnvironmentOptions4_Release(opt4);
        }
        fclose(f);
    }
    if (handler) {
        /* Report clean failure after verifying COM options so bezel_run exits cleanly. */
        ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler_Invoke(
            handler, E_ABORT, NULL);
    }
    return S_OK;
}
