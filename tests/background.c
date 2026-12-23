/* SPDX-License-Identifier: Apache-2.0
 * The colour a window gets before its page is drawn. A wrong answer is a
 * visible flash, so anything uncertain must come back as "unknown". */
#define BEZEL_PLATFORM_IMPLEMENTATION
#include "bezel_platform.h"

#define PAGE(head) "<!doctype html><html><head>" head "</head><body></body></html>"
#define CSS(text) PAGE("<style>" text "</style>")

/* `light` and `dark` are the expected colours, or NULL for unknown. */
static const struct { const char *html, *css, *light, *dark; } cases[] = {
    /* what `bezel new` writes, and the benchmark page */
    { PAGE("<link rel=\"stylesheet\" href=\"style.css\">"), "body { margin: 0; background: #15191f; color: #ecf2fa; }", "15191f", "15191f" },
    { PAGE("<link rel=stylesheet href=/style.css>"), "html,body{background-color:rgb(1, 2, 3)}", "010203", "010203" },
    { PAGE("<link rel='stylesheet' href='./style.css?v=2'>"), "body{background:#abc}", "aabbcc", "aabbcc" },
    { CSS(":root{--bg:#fff} @media (prefers-color-scheme: dark){:root{--bg:#111}} body{background:var(--bg)}"), "", "ffffff", "111111" },
    { CSS("body{background:rgb(var(--c) / 1)} html{--c:10 20 30}"), "", "0a141e", "0a141e" },
    { CSS("body{background:var(--none, black)}"), "", "000000", "000000" },
    { CSS("html{background:#111} body{background:none}"), "", "111111", "111111" },
    { CSS("html{background:#111} body{background:#111}"), "", "111111", "111111" },
    { CSS("body{background:#fff!important} body{background:#111}"), "", "ffffff", "ffffff" },
    { CSS("html body{background:#222} body{background:#111}"), "", "222222", "222222" },
    { CSS("/* body{background:red} */ @font-face{src:url(x)} body{background:#111}"), "", "111111", "111111" },
    { CSS("@media print{body{background:#fff}} body{background:#111} .card,p::before{background:red}"), "", "111111", "111111" },
    { "<html><body class='a night' style='color:red'><style>.night{background:#123456}</style>", "", "123456", "123456" },
    { "<html><style>body{background:#111}</style><body style=\"background:#222\">", "", "222222", "222222" },
    { PAGE("<!-- <style>body{background:#fff}</style> --><script>'<style>body{background:#fff}</style>'</script><style>body{background:#111}</style>"), "", "111111", "111111" },
    { PAGE("<style media=print>body{background:#fff}</style><style>body{background:#111}</style>"), "", "111111", "111111" },
    /* the override */
    { PAGE("<meta name=\"bezel-background\" content=\"#101119\"><style>body{background:url(x.png)}</style>"), "", "101119", "101119" },
    { PAGE("<meta name=bezel-background media='(prefers-color-scheme: dark)' content=#000><meta name=bezel-background content=#fff>"), "", "ffffff", "000000" },
    /* unknown: nothing says so, or something may change it */
    { PAGE(""), "", NULL, NULL },
    { PAGE("<link rel=stylesheet href=gone.css>"), "", NULL, NULL },
    { PAGE("<link rel=stylesheet href=https://example.com/a.css><style>body{background:#111}</style>"), "", NULL, NULL },
    { PAGE("<link rel=stylesheet href=../a.css><style>body{background:#111}</style>"), "", NULL, NULL },
    { PAGE("<base href=/x/><style>body{background:#111}</style>"), "", NULL, NULL },
    { CSS("@import 'x.css'; body{background:#111}"), "", NULL, NULL },
    { CSS("body{background:linear-gradient(#111,#222)}"), "", NULL, NULL },
    { CSS("html{background:#fff} body{background:url(a.png)}"), "", NULL, NULL },
    { CSS("body{background:#1118}"), "", NULL, NULL },
    { CSS("html{background:#fff} body{background:#111}"), "", NULL, NULL },
    { CSS("body{background-color:#111;background-image:url(a.png)}"), "", NULL, NULL },
    { CSS("@layer a,b; @layer b{body{background:#111}} @layer a{body{background:#222}}"), "", NULL, NULL },
    { PAGE("<link rel='alternate stylesheet' href=style.css><style>body{background:#111}</style>"), "", NULL, NULL },
    { CSS("body{--a:var(--b)var(--b)var(--b)var(--b);--b:var(--c)var(--c)var(--c)var(--c);--c:var(--d)var(--d)var(--d)var(--d);--d:#111;background:var(--a)}"), "", NULL, NULL },
    { CSS("body{background:oklch(0.2 0 0)}"), "", NULL, NULL },
    { CSS("body{background:transparent}"), "", NULL, NULL },
    { CSS("body{background:#fff} html.dark body{background:#111}"), "", NULL, NULL },
    { CSS("body{background:#fff} body[data-theme=dark]{background:#111}"), "", NULL, NULL },
    { CSS(":root{--bg:#fff} .dark{--bg:#111} body{background:var(--bg)}"), "", NULL, NULL },
    { CSS("body{background:#fff} @media (min-width: 600px){body{background:#111}}"), "", NULL, NULL },
    { CSS("body{background:#fff; &.dark{background:#111}}"), "", NULL, NULL },
    { CSS("body{--a:var(--b);--b:var(--a);background:var(--a)}"), "", NULL, NULL },
    { PAGE("<meta name=bezel-background content=red>"), "", NULL, NULL },
    /* broken input must not crash or read past the end */
    { "<html", "", NULL, NULL },
    { "<style", "", NULL, NULL },
    { "<style>body{background:var(", "", NULL, NULL },
    { "<style>body{background:#11", "", NULL, NULL },
    { "<style>@media (", "", NULL, NULL },
    { "<meta name=\"bezel-background", "", NULL, NULL },
    { "<style>body{background:\"\\", "", NULL, NULL },
};

int main(void)
{
    size_t i, bad = 0, cut;
    int dark;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        /* exact-size heap copies, so a sanitizer sees any overrun */
        size_t hn = strlen(cases[i].html), cn = strlen(cases[i].css);
        uint8_t *css = malloc(cn + 1);
        memcpy(css, cases[i].css, cn);
        for (cut = 0; cut <= hn; cut++) { /* the whole page, then every prefix */
            size_t n = hn - cut;
            uint8_t *html = malloc(n ? n : 1);
            memcpy(html, cases[i].html, n);
            bezel_register_asset("index.html", html, n, NULL);
            bezel_register_asset("style.css", css, cn, NULL);
            if (cut) freopen("/dev/null", "w", stderr);
            for (dark = 0; dark < 2; dark++) {
                unsigned char rgb[3];
                char got[8] = "unknown";
                const char *want = dark ? cases[i].dark : cases[i].light;
                if (bezel__page_background("bezel://app/index.html", dark, rgb))
                    snprintf(got, sizeof got, "%02x%02x%02x", rgb[0], rgb[1], rgb[2]);
                if (!cut && strcmp(got, want ? want : "unknown")) {
                    printf("FAIL %s, %s\n  %s\n  want %s, got %s\n", dark ? "dark" : "light",
                           cases[i].css, cases[i].html, want ? want : "unknown", got);
                    bad++;
                }
            }
            bezel_register_asset("index.html", (const uint8_t *)"", 0, NULL);
            free(html);
        }
        bezel_register_asset("style.css", (const uint8_t *)"", 0, NULL);
        free(css);
    }
    if (!bad) printf("PASS page background: %zu pages, light and dark, and every truncation of each\n", i);
    return bad != 0;
}
