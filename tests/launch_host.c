/* SPDX-License-Identifier: Apache-2.0
 * A windowed host for tests/launch.sh. Only run it under bench/window_probe:
 * on its own it opens a real window. */
#include "bezel_platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <objc/message.h>
#include <string.h>

/* "desktop": what only a windowed run does. The page reports what it saw. */
static char *report(const char *cmd, const char *payload, void *ctx)
{
    (void)cmd;
    (void)ctx;
    const char *path = getenv("BEZEL_TEST_REPORT");
    FILE *out = path ? fopen(path, "w") : NULL;
    if (out) {
        fputs(payload, out);
        fclose(out);
    }
    return NULL;
}

static int start(void *ctx)
{
    (void)ctx; /* before the main window, and visible like any other */
    return bezel_window_call("early", "open", "{\"url\":\"two.html\",\"width\":200,\"height\":200}") ? 9 : 0;
}

static int start_nodock(void *ctx)
{
    (void)ctx;
    bezel_set_dock_icon(0);
    return 0;
}

static char *report_policy(const char *cmd, const char *payload, void *ctx)
{
    char buf[32];
    id app = ((id (*)(id, SEL))objc_msgSend)((id)objc_getClass("NSApplication"),
                                             sel_registerName("sharedApplication"));
    long policy = ((long (*)(id, SEL))objc_msgSend)(app, sel_registerName("activationPolicy"));
    snprintf(buf, sizeof buf, "%ld", policy);
    return report(cmd, buf, ctx);
}

int main(int argc, char **argv)
{
    static const char desktop[] = "<!doctype html><style>body{background:#204060;color:#fff}</style>Desktop<script>"
        "const w=(o,a)=>bezel.invoke('bezel.window.'+o,a);(async()=>{"
        "const inset=(await w('state')).titleBarInset>0;"
        "await w('open',{label:'two',url:'two.html',frameless:true,width:300,height:200});"
        "const two=(await w('state',{label:'two'})).width===300;"
        "await w('setAlwaysOnTop');await w('maximize');const max=(await w('state')).maximized;"
        "await w('toggleMaximize');const back=!(await w('state')).maximized;"
        "await w('hide',{label:'two'});await w('show',{label:'two',focus:true});"
        "await w('close',{label:'two'});"
        "await w('open',{label:'high',url:'two.html',visible:false,alwaysOnTop:true,level:5,center:true,width:300,height:200});"
        "const h=await w('state',{label:'high'}),a=(await w('monitors')).find(m=>m.primary).workArea;"
        "const high=h.level===5&&h.alwaysOnTop&&Math.abs(h.x+h.outerWidth/2-a.x-a.width/2)<=1&&Math.abs(h.y+h.outerHeight/2-a.y-a.height/2)<=1;"
        "await w('close',{label:'high'});"
        "await w('open',{label:'plain',url:'two.html',borderless:true,resizable:false,width:300,height:200});"
        "await w('focus',{label:'plain'});const p=await w('state',{label:'plain'});"
        "const plain=p.width===300&&p.height===200&&p.outerHeight===200&&p.titleBarInset===0&&!p.windowButtons;await w('close',{label:'plain'});"
        "await bezel.invoke('done',[inset,two,max,back,(await w('list')).join()==='main,early',high,plain])"
        "})().catch(e=>bezel.invoke('done',e.message))</script>";
    static const char known[] = "<!doctype html><style>body{background:#204060;color:#fff;font:20vw system-ui}</style>Known";
    static const char plain[] = "<!doctype html><title>x</title><h1>No background</h1>";
    static const char stuck[] = "<!doctype html>Stuck<script>for (const t = Date.now(); Date.now() - t < 2500;);</script>";
    /* "buttons": where the window buttons are after each thing that makes
     * AppKit lay them out again. */
    static const char buttons[] = "<!doctype html><style>body{background:#204060;color:#fff}</style>Buttons<script>"
        "const w=(o,a)=>bezel.invoke('bezel.window.'+o,a),seen=[];"
        "const look=async()=>{await new Promise(r=>setTimeout(r,250));const b=(await w('state')).windowButtons;"
        "seen.push(!!b&&b.x===14&&b.barHeight===b.height+25&&Math.abs(b.y-(b.barHeight-b.height)/2)<=1)};(async()=>{"
        "await look();await w('setSize',{width:700,height:500});await look();"
        "await w('setTitle',{title:'x'});await look();await w('setTheme',{value:'light'});await look();"
        "await w('setVibrancy',{value:'sidebar'});await w('focus');await look();"
        "await w('hide');await w('show');await look();"
        "await bezel.invoke('done',seen)})().catch(e=>bezel.invoke('done',e.message))</script>";
    const char *mode = argc > 1 ? argv[1] : "known", *page = known, *entry = NULL;
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    int ms = 0;
    cfg.title = "launch test";
    cfg.vibrancy = !strcmp(mode, "vibrancy");
    cfg.frameless = !strcmp(mode, "frameless");
    cfg.transparent = !strcmp(mode, "transparent");
    if (!strcmp(mode, "unknown") || cfg.vibrancy) page = plain;
    if (!strcmp(mode, "stuck")) page = stuck;
    if (!strcmp(mode, "failed")) { entry = "http://127.0.0.1:9/"; ms = 1500; } /* nothing listens there */
    if (!strcmp(mode, "desktop")) {
        page = desktop;
        bezel_set_ipc_handler(report, NULL);
        bezel_set_capabilities(BEZEL_CAP_ALL);
        bezel_set_start_handler(start, NULL);
        bezel_set_window_options("{\"titleBar\":\"overlay\",\"trafficLights\":false,\"fileDrops\":true}");
        bezel_register_asset("two.html", (const uint8_t *)plain, sizeof plain - 1, NULL);
    }
    if (!strcmp(mode, "vibrancy_overlay")) {
        page = "<!doctype html><style>body{background:#204060;color:#fff}</style>VO<script>"
               "bezel.invoke('bezel.window.state').then(s=>bezel.invoke('done',[s.width,s.height,s.outerHeight]))"
               "</script>";
        cfg.width = 600; cfg.height = 400; cfg.vibrancy = 1;
        bezel_set_ipc_handler(report, NULL);
        bezel_set_capabilities(BEZEL_CAP_IPC | BEZEL_CAP_WINDOW_CONTROL);
        bezel_set_window_options("{\"titleBar\":\"overlay\",\"vibrancy\":\"underWindowBackground\"}");
    }
    if (!strcmp(mode, "nodock")) {
        page = "<!doctype html><style>body{background:#204060;color:#fff}</style>Nodock<script>bezel.invoke('done',0)</script>";
        bezel_set_ipc_handler(report_policy, NULL);
        bezel_set_capabilities(BEZEL_CAP_IPC);
        bezel_set_start_handler(start_nodock, NULL);
    }
    if (!strcmp(mode, "buttons")) {
        page = buttons;
        bezel_set_ipc_handler(report, NULL);
        bezel_set_capabilities(BEZEL_CAP_ALL);
        bezel_set_window_options("{\"titleBar\":\"overlay\",\"trafficLightPosition\":{\"x\":14,\"y\":25}}");
    }
    if (bezel_register_asset("index.html", (const uint8_t *)page, strlen(page), NULL)) return 9;
    return bezel_run(&cfg, entry, NULL, NULL, ms);
}
