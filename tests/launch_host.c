/* SPDX-License-Identifier: Apache-2.0
 * A windowed host for tests/launch.sh. Only run it under bench/window_probe:
 * on its own it opens a real window. */
#include "bezel_platform.h"
#include <string.h>

int main(int argc, char **argv)
{
    static const char known[] = "<!doctype html><style>body{background:#204060;color:#fff;font:20vw system-ui}</style>Known";
    static const char plain[] = "<!doctype html><title>x</title><h1>No background</h1>";
    static const char stuck[] = "<!doctype html>Stuck<script>for (const t = Date.now(); Date.now() - t < 2500;);</script>";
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
    if (bezel_register_asset("index.html", (const uint8_t *)page, strlen(page), NULL)) return 9;
    return bezel_run(&cfg, entry, NULL, NULL, ms);
}
