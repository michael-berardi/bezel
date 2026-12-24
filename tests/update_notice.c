/* SPDX-License-Identifier: Apache-2.0
 * The update notice against a local feed: no network. tests/update_notice.sh
 * builds this around the real bridge, so it compiles what apps compile. */
#include <stdio.h>
static char opened[320];
#define BEZEL_UPDATE_OPEN(url) snprintf(opened, sizeof opened, "%s", url)
#include "../platform/bezel_clack_bridge.c"

/* The two functions the bridge gets from src/main.cl. */
int64_t bezel_clack_mirror_gate(ClackString cmd) { (void)cmd; return 0; }
ClackString bezel_clack_ipc_dispatch(ClackString cmd, ClackString payload) { (void)cmd; (void)payload; return clack_str_new(); }

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static char dir[512], feed[600], latest[32];
static const long long T = 2000000000;

/* The check, with the cache a day old, against a feed holding `body`. */
static int ask(const char *body, long long now) {
    char path[600], url[700];
    unlink(up.cache);
    snprintf(path, sizeof path, "%s", feed);
    unlink(path);
    if (body) CHECK(!update_write(path, body));
    snprintf(url, sizeof url, "file://%s", path);
    latest[0] = '\0';
    return update_check(url, "=file", now, latest, sizeof latest);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    snprintf(dir, sizeof dir, "%s", argv[1]);
    snprintf(feed, sizeof feed, "%s/latest.json", dir);
    setenv("HOME", dir, 1);
    unsetenv("XDG_CACHE_HOME");
    unsetenv("XDG_CONFIG_HOME");
    CHECK(bezel_update_setting() == -1); /* an app without [updates] */
    update_setup("Good Night", "someone/app", "1.2.3");
    CHECK(strstr(up.cache, "/good-night/update.json"));

    CHECK(update_key("1.2.3") > update_key("1.2.2") && update_key("2.0.0") > update_key("1.99999.99999"));
    CHECK(update_key("1.10.0") > update_key("1.9.0"));
    static const char *const bad[] = { "", "1.2", "1.2.3.4", "1.2.3-rc1", "v1.2.3", "01.2.3", "1.2.x", "1.2.100000", " 1.2.3" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) CHECK(update_key(bad[i]) < 0);

    CHECK(ask("{\"tag_name\":\"v1.3.0\",\"draft\":false,\"prerelease\":false,\"body\":\"notes \\\"x\\\"\"}", T) && !strcmp(latest, "v1.3.0"));
    struct stat st;
    CHECK(!stat(up.cache, &st) && (st.st_mode & 0777) == 0600);
    CHECK(!ask("{\"tag_name\":\"v1.2.3\"}", T));                              /* same */
    CHECK(!ask("{\"tag_name\":\"v1.2.2\"}", T));                              /* older */
    CHECK(!ask("{\"tag_name\":\"v1.3.0\",\"prerelease\":true}", T));
    CHECK(!ask("{\"tag_name\":\"v1.3.0\",\"draft\":true}", T));
    CHECK(!ask("{\"tag_name\":\"v1.3.0-rc1\"}", T));
    CHECK(!ask("{\"tag_name\":\"v1.3.0\\\"}\"}", T));                          /* hostile tag */
    CHECK(!ask("<html>rate limited", T));
    CHECK(!strcmp(update_load().error, "the release record is not JSON"));
    CHECK(!ask(NULL, T));                                                      /* no network */
    CHECK(!strncmp(update_load().error, "curl exit ", 10));
    CHECK(update_load().checked == T);
    puts("PASS newer, same, older, prerelease, draft, broken, unreachable");

    /* Once a day: a second look neither asks again nor forgets. */
    CHECK(ask("{\"tag_name\":\"v1.3.0\"}", T));
    CHECK(!update_write(feed, "{\"tag_name\":\"v1.4.0\"}"));
    char url[700];
    snprintf(url, sizeof url, "file://%s", feed);
    CHECK(update_check(url, "=file", T + UPDATE_DAY - 1, latest, sizeof latest) && !strcmp(latest, "v1.3.0"));
    CHECK(update_check(url, "=file", T + UPDATE_DAY, latest, sizeof latest) && !strcmp(latest, "v1.4.0"));

    /* The cache folder holds the one file the docs name. */
    char lockfile[1200];
    snprintf(lockfile, sizeof lockfile, "%s.lock", up.cache);
    CHECK(access(lockfile, F_OK));

    /* Shown: quiet for a day. Skip: quiet until a newer release. */
    UpdateState s = update_load();
    s.shown = T + UPDATE_DAY;
    CHECK(!update_save(s));
    CHECK(!update_check(url, "=file", T + UPDATE_DAY + 60, latest, sizeof latest));
    CHECK(update_command("bezel-update:open") == -1 && !opened[0]); /* no notice, no buttons */
    CHECK(update_command("ping") == 0);
    strcpy(up.latest, "v1.4.0");
    CHECK(update_command("bezel-update:open") == 1);
    CHECK(!strcmp(opened, "https://github.com/someone/app/releases/tag/v1.4.0"));
    strcpy(up.latest, "v1.4.0");
    CHECK(update_command("bezel-update:skip") == 1);
    CHECK(!update_check(url, "=file", T + 3 * UPDATE_DAY, latest, sizeof latest));
    CHECK(!update_write(feed, "{\"tag_name\":\"v1.5.0\"}"));
    CHECK(update_check(url, "=file", T + 5 * UPDATE_DAY, latest, sizeof latest) && !strcmp(latest, "v1.5.0"));
    strcpy(up.latest, "v1.5.0");
    CHECK(update_command("bezel-update:later") == 1 && !up.latest[0]);
    /* "shown" counts only when the page says so; a tag without v keeps its link. */
    CHECK(ask("{\"tag_name\":\"1.6.0\"}", T + 9 * UPDATE_DAY) && !strcmp(latest, "1.6.0"));
    CHECK(update_load().shown != (long long)time(NULL) && !up.seen);
    strcpy(up.latest, "1.6.0");
    CHECK(update_command("bezel-update:shown") == 1 && up.seen && up.latest[0]);
    CHECK(update_load().shown >= (long long)time(NULL) - 5);
    CHECK(update_command("bezel-update:open") == 1 && !strcmp(opened, "https://github.com/someone/app/releases/tag/1.6.0"));
    puts("PASS once a day, shown, open, skip, later");

    /* The setting, kept in a file only while it says no. */
    CHECK(bezel_update_setting() == 1);
    bezel_update_set(0);
    CHECK(bezel_update_setting() == 0);
    bezel_update_set(1);
    CHECK(bezel_update_setting() == 1 && access(up.off, F_OK));

    static const char *const vars[] = { "BEZEL_NO_UPDATE_CHECK", "GOOD_NIGHT_NO_UPDATE_CHECK", "CI", "CLAUDECODE", "AI_AGENT" };
    for (size_t i = 0; i < 5; ++i) unsetenv(vars[i]);
    unsetenv("CODEX_SANDBOX");
    unsetenv("GEMINI_CLI");
    CHECK(!update_env_off());
    for (size_t i = 0; i < 5; ++i) {
        setenv(vars[i], "1", 1);
        CHECK(update_env_off());
        unsetenv(vars[i]);
    }
    puts("PASS setting and environment opt-out");

    ClackString js = update_script("v1.5.0");
    char path[600];
    snprintf(path, sizeof path, "%s/notice.js", dir);
    CHECK(!update_write(path, js.data) && strstr(js.data, "Good Night 1.5.0 is available. You have 1.2.3."));
    return 0;
}
