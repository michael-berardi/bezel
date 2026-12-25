/* SPDX-License-Identifier: Apache-2.0
 * Tests for the BEZEL__SINGLE_WINDOW shared header code (Linux/Windows path). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BEZEL_PLATFORM_IMPLEMENTATION
#define BEZEL__SINGLE_WINDOW
#include "bezel_platform.h"

static char last_eval[1024];
static int open_calls, save_calls;

int bezel_eval_js(const char *js) {
    snprintf(last_eval, sizeof last_eval, "%s", js ? js : "");
    return 0;
}
int bezel_window_set_title(const char *t) { (void)t; return 0; }
char *bezel_clipboard_get(void) { return NULL; }
int bezel_clipboard_set(const char *t) { (void)t; return 0; }
char *bezel_dialog_open_file(const char *t, const char *e) {
    (void)t; (void)e;
    open_calls++;
    return bezel__strdup("/tmp/picked.txt");
}
char *bezel_dialog_save_file(const char *t, const char *d) {
    (void)t; (void)d;
    save_calls++;
    return bezel__strdup("/tmp/saved.txt");
}
int bezel_tray_set(const char *t, const char *p) { (void)t; (void)p; return 0; }
int bezel_open_url(const char *u) { (void)u; return 0; }
int bezel_emit_event(const char *n, const char *j) { (void)n; (void)j; return 0; }
void bezel_quit(int code) { (void)code; }
int bezel_screenshot_png(const char *p) { (void)p; return 0; }
int bezel_run(const BezelWindowConfig *c, const char *u, const char *e,
              const char *s, int ms) {
    (void)c; (void)u; (void)e; (void)s; (void)ms;
    return 0;
}

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    return 1; } } while (0)

int main(void) {
    /* Finding 1: single-window backend reports extra window options unsupported
     * (bezel_clack_bridge.c warns and continues on non-Apple). */
    CHECK(bezel_set_window_options(NULL) == 0);
    CHECK(bezel_set_window_options("{\"minWidth\":900}") == -1);
    /* Finding 13: null or empty defaultPath falls back to standard dialog. */
    bezel_set_capabilities(BEZEL_CAP_DIALOG);
    char *r = bezel__dispatch("{\"id\":1,\"cmd\":\"bezel.dialog.saveFile\",\"payload\":{\"defaultPath\":null}}");
    CHECK(r && strstr(r, "/tmp/saved.txt") && save_calls == 1);
    free(r);
    r = bezel__dispatch("{\"id\":2,\"cmd\":\"bezel.dialog.openFile\",\"payload\":{\"defaultPath\":\"\"}}");
    CHECK(r && strstr(r, "/tmp/picked.txt") && open_calls == 1);
    free(r);
    r = bezel__dispatch("{\"id\":3,\"cmd\":\"bezel.dialog.saveFile\",\"payload\":{\"defaultPath\":\"/tmp\"}}");
    CHECK(r && strstr(r, "not supported") && save_calls == 1);
    free(r);
    puts("PASS single_window");
    return 0;
}
