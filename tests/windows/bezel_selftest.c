/* SPDX-License-Identifier: Apache-2.0
 * Real-Windows 10/11 WebView2 self-test program.
 * Usage: bezel_selftest.exe <output_folder>
 *
 * Runs Bezel headless against the installed Evergreen WebView2 Runtime,
 * verifies custom scheme, CSP, worker, localStorage, IPC, deferred replies,
 * raw bytes (ArrayBuffer), 1 MB large JSON, events, multi-window, dark theme,
 * DPI/monitors, and writes <output_folder>/report.json and
 * <output_folder>/main.png. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "bezel_platform.h"

static const char INDEX_HTML[] =
    "<!doctype html><html lang='en'><meta charset='utf-8'>"
    "<title>Bezel Windows Self-Test</title>"
    "<style>body{margin:0;padding:24px;background:#121820;color:#eaf2ff;"
    "font:16px/1.5 system-ui}h1{margin:0 0 8px;color:#7bd4c8}"
    "#status{padding:12px;border-radius:8px;background:#1d2633}</style>"
    "<body><h1>Bezel Windows WebView2 Self-Test</h1>"
    "<div id='status'>Running...</div></body></html>";

static const char CHILD_HTML[] =
    "<!doctype html><html><meta charset='utf-8'><title>Child</title>"
    "<body>Child window</body></html>";

static const char WORKER_JS[] =
    "try{eval('1');postMessage('allowed')}catch(e){postMessage('refused')}";

typedef struct DeferArg {
    uint64_t ticket;
    int mode; /* 0 = json, 1 = bytes, 2 = large json */
} DeferArg;

static DWORD WINAPI defer_worker(LPVOID arg)
{
    DeferArg *da = (DeferArg *)arg;
    Sleep(25);
    if (da->mode == 0) {
        bezel_ipc_resolve(da->ticket, "{\"deferred\":true,\"n\":42}");
    } else if (da->mode == 1) {
        size_t len = 1024 * 1024;
        uint8_t *buf = (uint8_t *)malloc(len);
        if (buf) {
            size_t i;
            for (i = 0; i < len; i++) buf[i] = (uint8_t)(i & 255);
            bezel_ipc_resolve_bytes(da->ticket, buf, len);
            free(buf);
        } else {
            bezel_ipc_reject(da->ticket, "oom");
        }
    } else {
        size_t n = 40000;
        size_t cap = n * 16 + 32;
        char *buf = (char *)malloc(cap);
        if (buf) {
            size_t pos = 0, i;
            buf[pos++] = '[';
            for (i = 0; i < n; i++) {
                if (i) buf[pos++] = ',';
                pos += (size_t)snprintf(buf + pos, cap - pos, "{\"i\":%zu}", i);
            }
            buf[pos++] = ']';
            buf[pos] = 0;
            bezel_ipc_resolve(da->ticket, buf);
            free(buf);
        } else {
            bezel_ipc_reject(da->ticket, "oom");
        }
    }
    free(da);
    return 0;
}

static char *report; /* what the page has found */

static char *on_ipc(const char *cmd, const char *payload, void *ctx)
{
    (void)ctx;
    if (!strcmp(cmd, "report")) {
        free(report);
        report = _strdup(payload);
        return NULL;
    }
    if (!strcmp(cmd, "ping")) {
        char *out = (char *)bezel_alloc(64);
        if (out) snprintf(out, 64, "{\"pong\":true,\"window\":\"%s\"}",
                          bezel_ipc_window());
        return out;
    }
    if (!strcmp(cmd, "err_obj"))
        return bezel_ipc_error_json("{\"code\":\"E_TEST\",\"ok\":false}");
    if (!strcmp(cmd, "defer_json") || !strcmp(cmd, "defer_bytes") ||
        !strcmp(cmd, "defer_large")) {
        DeferArg *da = (DeferArg *)malloc(sizeof *da);
        if (!da) return bezel_ipc_error("oom");
        da->ticket = bezel_ipc_defer();
        da->mode = !strcmp(cmd, "defer_json") ? 0
                 : !strcmp(cmd, "defer_bytes") ? 1 : 2;
        HANDLE t = CreateThread(NULL, 0, defer_worker, da, 0, NULL);
        if (t) CloseHandle(t);
        return NULL;
    }
    if (!strcmp(cmd, "emit_burst")) {
        static const uint8_t raw[16] = { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15 };
        bezel_emit_event("burst", "1");
        bezel_emit_bytes("main", "burst", raw, sizeof raw);
        bezel_emit_event_to("main", "burst", "3");
        return NULL;
    }
    char why[200];
    snprintf(why, sizeof why, "unknown command: %s", cmd);
    return bezel_ipc_error(why);
}

static const char EVAL_JS[] =
    "const results = {};\n"
    "const ok = (k, cond) => { results[k] = !!cond; if (!cond) throw new Error('failed: ' + k); };\n"
    "ok('secureContext', window.isSecureContext);\n"
    "ok('origin', location.origin === 'bezel://app');\n"
    "ok('label', bezel.window.label === 'main');\n"
    "const ping = await bezel.invoke('ping');\n"
    "ok('ping', ping.pong === true && ping.window === 'main');\n"
    "let errVal = null;\n"
    "try { await bezel.invoke('err_obj'); } catch (e) { errVal = e; }\n"
    "ok('errorJson', errVal && !(errVal instanceof Error) && errVal.code === 'E_TEST');\n"
    "const def = await bezel.invoke('defer_json');\n"
    "ok('deferredJson', def.deferred === true && def.n === 42);\n"
    "const big = await bezel.invoke('defer_large');\n"
    "ok('largeJson', Array.isArray(big) && big.length === 40000 && big[39999].i === 39999);\n"
    "const bytes = await bezel.invoke('defer_bytes');\n"
    "const u8 = new Uint8Array(bytes);\n"
    "ok('rawBytes', bytes instanceof ArrayBuffer && u8.length === 1048576 && u8[0] === 0 && u8[255] === 255 && u8[1048575] === 255);\n"
    "const seq = [];\n"
    "bezel.on('burst', v => seq.push(v instanceof ArrayBuffer ? 'b' + v.byteLength : v));\n"
    "await bezel.invoke('emit_burst');\n"
    "for (let i = 0; i < 60 && seq.length < 3; i++) await new Promise(r => setTimeout(r, 25));\n"
    "ok('eventsOrder', JSON.stringify(seq) === JSON.stringify([1, 'b16', 3]));\n"
    "localStorage.setItem('bezel_selftest', 'persisted');\n"
    "ok('localStorage', localStorage.getItem('bezel_selftest') === 'persisted');\n"
    "const workerRes = await new Promise(r => { const w = new Worker('worker.js'); w.onmessage = e => r(e.data); });\n"
    "ok('workerCsp', workerRes === 'refused');\n"
    "await bezel.invoke('bezel.window.setTheme', { value: 'dark' });\n"
    "const st = await bezel.invoke('bezel.window.state');\n"
    "ok('state', st.label === 'main' && st.theme === 'dark' && st.scaleFactor >= 1);\n"
    "const mons = await bezel.invoke('bezel.window.monitors');\n"
    "ok('monitors', Array.isArray(mons) && mons.length >= 1 && mons.some(m => m.primary));\n"
    "await bezel.invoke('bezel.window.open', { label: 'child', url: 'child.html', width: 320, height: 240, visible: false });\n"
    "const list = await bezel.invoke('bezel.window.list');\n"
    "ok('multiWindow', list.includes('main') && list.includes('child'));\n"
    "await bezel.invoke('bezel.window.destroy', { label: 'child' });\n"
    "await bezel.clipboard.write('bezel-win-ok');\n"
    "ok('clipboard', (await bezel.clipboard.read()) === 'bezel-win-ok');\n"
    "document.getElementById('status').textContent = 'ALL PASSED (' + Object.keys(results).length + ' checks)';\n"
    "await bezel.invoke('report', { ok: true, checks: results, scaleFactor: st.scaleFactor, theme: st.theme });\n";

int main(int argc, char **argv)
{
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    const char *out_dir = argc >= 2 ? argv[1] : ".";
    char shot_path[MAX_PATH * 2], report_path[MAX_PATH * 2];
    int rc;

    CreateDirectoryA(out_dir, NULL);
    snprintf(shot_path, sizeof shot_path, "%s\\main.png", out_dir);
    snprintf(report_path, sizeof report_path, "%s\\report.json", out_dir);

    bezel_register_asset("index.html", (const uint8_t *)INDEX_HTML,
                         sizeof INDEX_HTML - 1, "text/html; charset=utf-8");
    bezel_register_asset("child.html", (const uint8_t *)CHILD_HTML,
                         sizeof CHILD_HTML - 1, "text/html; charset=utf-8");
    bezel_register_asset("worker.js", (const uint8_t *)WORKER_JS,
                         sizeof WORKER_JS - 1, "text/javascript; charset=utf-8");
    bezel_set_ipc_handler(on_ipc, NULL);
    bezel_set_capabilities(BEZEL_CAP_ALL);
    bezel_set_window_options("{\"title\":\"Bezel Self-Test\",\"theme\":\"dark\"}");

    cfg.title = "Bezel Self-Test";
    cfg.width = 640;
    cfg.height = 420;
    cfg.headless = 1;

    rc = bezel_run(&cfg, NULL, EVAL_JS, shot_path, 20000);
    {
        FILE *f = fopen(report_path, "wb");
        if (f) {
            fprintf(f, "{\"exitCode\":%d,\"screenshot\":\"main.png\",\"result\":%s}\n",
                    rc, report ? report : "null");
            fclose(f);
        }
        printf("selftest exit=%d report=%s screenshot=%s\n",
               rc, report_path, shot_path);
    }
    return rc ? rc : !report;
}
