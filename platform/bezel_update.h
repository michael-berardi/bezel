/* SPDX-License-Identifier: Apache-2.0
 * The update notice of an app with [updates] in bezel.toml. Included only by
 * platform/bezel_clack_bridge.c. At most one anonymous request a day for the
 * latest release on GitHub; the page gets no network access, only a line it
 * can dismiss. Nothing here downloads or installs anything.
 * Windows: not implemented yet, so a Windows build shows no notice. */
#ifndef BEZEL_UPDATE_H
#define BEZEL_UPDATE_H

#ifdef _WIN32
#include <winhttp.h>
#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif

#define UPDATE_DAY 86400

static struct {
    char name[128], repo[200], version[32];
    char cache[1100], off[1100];
    char latest[32];
    int seen;
    CRITICAL_SECTION lock;
    LONG lock_init;
} up;

typedef struct { long long checked, shown; char latest[32], skipped[32], error[200]; } UpdateState;

static void update_lock_ensure(void) {
    if (!InterlockedCompareExchange(&up.lock_init, 1, 0))
        InitializeCriticalSection(&up.lock);
}

static long long update_key(const char *v) {
    long long key = 0;
    for (int part = 0; part < 3; ++part) {
        long long n = 0;
        int digits = 0;
        const char *start = v;
        for (; *v >= '0' && *v <= '9' && digits < 6; ++v, ++digits) n = n * 10 + (*v - '0');
        if (!digits || digits > 5 || (digits > 1 && *start == '0')) return -1;
        if (*v != (part < 2 ? '.' : '\0')) return -1;
        if (part < 2) ++v;
        key = key * 100000 + n;
    }
    return key;
}

static long long update_tag_key(const char *tag) { return update_key(tag[0] == 'v' ? tag + 1 : tag); }

static void update_folder(char *out, size_t size, const char *file) {
    char slug[128];
    size_t n = 0;
    for (const char *p = up.name; *p && n < sizeof slug - 1; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c >= 'A' && c <= 'Z') slug[n++] = (char)(c + 32);
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 128) slug[n++] = (char)c;
        else if (n && slug[n - 1] != '-') slug[n++] = '-';
    }
    slug[n] = '\0';
    const char *base = getenv("LOCALAPPDATA");
    int len = (n && base && *base) ? snprintf(out, size, "%s\\%s\\%s", base, slug, file) : -1;
    if (len < 0 || (size_t)len >= size) out[0] = '\0';
}

static void update_setup(const char *name, const char *repo, const char *version) {
    update_lock_ensure();
    snprintf(up.name, sizeof up.name, "%s", name);
    snprintf(up.repo, sizeof up.repo, "%s", repo);
    snprintf(up.version, sizeof up.version, "%s", version);
    update_folder(up.cache, sizeof up.cache, "update.json");
    update_folder(up.off, sizeof up.off, "updates-off");
}

static int update_env_off(void) {
    static const char *const names[] = { "BEZEL_NO_UPDATE_CHECK", "CI", "CLAUDECODE",
                                         "CODEX_SANDBOX", "GEMINI_CLI", "AI_AGENT" };
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) {
        const char *v = getenv(names[i]);
        if (v && *v) return 1;
    }
    char own[160];
    size_t n = 0;
    for (const char *p = up.name; *p && n < 128; ++p) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        own[n++] = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ? c : '_';
    }
    snprintf(own + n, sizeof own - n, "_NO_UPDATE_CHECK");
    const char *v = getenv(own);
    return v && *v;
}

int bezel_update_setting(void) {
    if (!up.repo[0] || !up.off[0]) return -1;
    return GetFileAttributesA(up.off) == INVALID_FILE_ATTRIBUTES ? 1 : 0;
}

static void update_parents(const char *path) {
    char dir[1100];
    snprintf(dir, sizeof dir, "%s", path);
    for (char *p = dir + 3; *p; ++p)
        if (*p == '\\' || *p == '/') { char c = *p; *p = '\0'; CreateDirectoryA(dir, NULL); *p = c; }
}

static int update_write(const char *path, const char *text) {
    char tmp[1140];
    if (!path[0]) return -1;
    update_parents(path);
    snprintf(tmp, sizeof tmp, "%s.%lu.tmp", path, (unsigned long)GetCurrentProcessId());
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    size_t len = strlen(text);
    int bad = fwrite(text, 1, len, f) != len;
    bad |= fclose(f) != 0;
    if (!bad) bad = !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING);
    if (bad) DeleteFileA(tmp);
    return bad ? -1 : 0;
}

void bezel_update_set(int on) {
    update_lock_ensure();
    if (!up.off[0]) return;
    if (on) { DeleteFileA(up.off); return; }
    if (update_write(up.off, "")) fputs("bezel: cannot save the update setting\n", stderr);
    EnterCriticalSection(&up.lock);
    up.latest[0] = '\0';
    LeaveCriticalSection(&up.lock);
    bezel_eval_js("document.getElementById('bezel-update')?.remove();document.documentElement.style.removeProperty('--bezel-update-height');");
}

static void update_text(ClackJson *root, const char *key, char *out, size_t size) {
    ClackString name = str(key);
    ClackJson *value = clack_json_object_get(root, name);
    out[0] = '\0';
    if (value) {
        ClackString json = clack_json_stringify(value);
        size_t n = 0;
        if (json.len >= 2 && json.data[0] == '"' && !memchr(json.data, '\\', json.len)) {
            n = json.len - 2 < size - 1 ? json.len - 2 : size - 1;
            memcpy(out, json.data + 1, n);
        }
        out[n] = '\0';
        clack_str_drop(&json);
    }
    clack_str_drop(&name);
}

static ClackJson *update_parse(const char *text) {
    ClackString source = str(text), error = clack_str_new();
    ClackJson *root = clack_json_parse(source, &error);
    clack_str_drop(&source);
    clack_str_drop(&error);
    return root;
}

static UpdateState update_load(void) {
    UpdateState s = { 0 };
    char body[1024], number[32];
    FILE *f = up.cache[0] ? fopen(up.cache, "rb") : NULL;
    if (!f) return s;
    body[fread(body, 1, sizeof body - 1, f)] = '\0';
    fclose(f);
    ClackJson *root = update_parse(body);
    if (!root) return s;
    update_text(root, "checked", number, sizeof number);
    s.checked = _atoi64(number);
    update_text(root, "shown", number, sizeof number);
    s.shown = _atoi64(number);
    update_text(root, "latest", s.latest, sizeof s.latest);
    update_text(root, "skipped", s.skipped, sizeof s.skipped);
    update_text(root, "error", s.error, sizeof s.error);
    clack_json_free(root);
    return s;
}

static int update_save(UpdateState s) {
    char body[512];
    snprintf(body, sizeof body,
             "{\"checked\":\"%lld\",\"shown\":\"%lld\",\"latest\":\"%s\",\"skipped\":\"%s\",\"error\":\"%s\"}\n",
             s.checked, s.shown, s.latest, s.skipped, s.error);
    return update_write(up.cache, body);
}

static int update_fetch_github(const char *repo, char *body, size_t size) {
    HINTERNET hSession = NULL, hConnect = NULL, hRequest = NULL;
    WCHAR path[320];
    int n = MultiByteToWideChar(CP_UTF8, 0, repo, -1, NULL, 0);
    int rc = -1;
    if (n <= 0 || n > 240) return -1;
    WCHAR wrepo[256];
    MultiByteToWideChar(CP_UTF8, 0, repo, -1, wrepo, 256);
    _snwprintf(path, 320, L"/repos/%ls/releases/latest", wrepo);
    path[319] = 0;

    hSession = WinHttpOpen(L"bezel-update-check", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return -1;
    DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof protos);
    WinHttpSetTimeouts(hSession, 4000, 4000, 4000, 4000);
    hConnect = WinHttpConnect(hSession, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) goto out;
    hRequest = WinHttpOpenRequest(hConnect, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                  WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hRequest) goto out;
    if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest, NULL))
        goto out;
    DWORD status = 0, slen = sizeof status;
    if (!WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &slen, WINHTTP_NO_HEADER_INDEX) ||
        status != 200)
        goto out;
    size_t used = 0;
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
        DWORD to_read = avail;
        if (used + to_read >= size) to_read = (DWORD)(size - 1 - used);
        if (!to_read) break;
        DWORD got = 0;
        if (!WinHttpReadData(hRequest, body + used, to_read, &got) || !got) break;
        used += got;
    }
    body[used] = '\0';
    rc = 0;
out:
    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    if (hSession) WinHttpCloseHandle(hSession);
    return rc;
}

static ClackString update_script(const char *latest) {
    char line[256];
    snprintf(line, sizeof line, "%s %s is available. You have %s.", up.name, latest + (latest[0] == 'v'), up.version);
    ClackString raw = str(line), quoted = bezel_quote(raw);
    ClackString js = str("(()=>{const say=w=>window.bezel.invoke('bezel-update:'+w).catch(console.warn);"
        "const room=document.documentElement.style;"
        "if(document.getElementById('bezel-update')){say('shown');return}"
        "const e=(t,c)=>{const n=document.createElement(t);n.style.cssText=c;return n};"
        "const bar=e('div','position:fixed;left:0;right:0;bottom:0;z-index:2147483647;display:flex;flex-wrap:wrap;"
        "gap:8px;align-items:center;justify-content:flex-end;padding:8px 12px;box-sizing:border-box;"
        "color-scheme:light dark;background:Canvas;color:CanvasText;border-top:1px solid GrayText;"
        "font:13px/1.4 system-ui,sans-serif;letter-spacing:normal;text-transform:none;text-align:left');"
        "bar.id='bezel-update';bar.setAttribute('role','status');"
        "const text=e('span','flex:1 1 200px;margin:0');text.textContent=");
    clack_str_push_str(&js, quoted);
    clack_str_push_cstr(&js, ";bar.append(text);"
        "for(const [label,what] of [['Open release page','open'],['Later','later'],['Skip','skip']]){"
        "const b=e('button','font:inherit;margin:0;padding:3px 10px;width:auto;height:auto;border:1px solid GrayText;"
        "border-radius:6px;background:ButtonFace;color:ButtonText;cursor:pointer');"
        "b.type='button';b.textContent=label;"
        "b.onclick=()=>{bar.remove();room.removeProperty('--bezel-update-height');say(what)};bar.append(b)}"
        "document.body.append(bar);"
        "const fit=()=>{if(bar.isConnected)room.setProperty('--bezel-update-height',bar.offsetHeight+'px');"
        "else room.removeProperty('--bezel-update-height')};"
        "new ResizeObserver(fit).observe(bar);fit();say('shown')})();");
    clack_str_drop(&raw);
    clack_str_drop(&quoted);
    return js;
}

static int update_command(const char *cmd) {
    if (strncmp(cmd, "bezel-update:", 13)) return 0;
    const char *what = cmd + 13;
    update_lock_ensure();
    EnterCriticalSection(&up.lock);
    int done = 0;
    if (up.latest[0]) {
        if (!strcmp(what, "shown")) {
            UpdateState s = update_load();
            s.shown = (long long)time(NULL);
            up.seen = !update_save(s);
            LeaveCriticalSection(&up.lock);
            return 1;
        }
        if (!strcmp(what, "open")) {
            char url[320];
            snprintf(url, sizeof url, "https://github.com/%s/releases/tag/%s", up.repo, up.latest);
            bezel_open_url(url);
            done = 1;
        } else if (!strcmp(what, "skip")) {
            UpdateState s = update_load();
            snprintf(s.skipped, sizeof s.skipped, "%s", up.latest);
            done = !update_save(s);
        } else {
            done = !strcmp(what, "later");
        }
        if (done) up.latest[0] = '\0';
    }
    LeaveCriticalSection(&up.lock);
    return done ? 1 : -1;
}

static DWORD WINAPI update_win_thread(LPVOID unused) {
    (void)unused;
    char latest[32] = { 0 };
    Sleep(2000);
    if (bezel_update_setting() != 1) return 0;
    long long now = (long long)time(NULL);
    UpdateState s = update_load();
    if (now - s.checked >= UPDATE_DAY || now < s.checked) {
        s.checked = now;
        snprintf(s.error, sizeof s.error, "the check did not finish");
        if (update_save(s)) return 0;
        static char body[262144];
        int code = update_fetch_github(up.repo, body, sizeof body);
        EnterCriticalSection(&up.lock);
        s = update_load();
        s.error[0] = '\0';
        ClackJson *root = code ? NULL : update_parse(body);
        if (code) snprintf(s.error, sizeof s.error, "https check failed");
        else if (!root) snprintf(s.error, sizeof s.error, "the release record is not JSON");
        else {
            char tag[32];
            update_text(root, "tag_name", tag, sizeof tag);
            ClackString draft = member(body, "draft"), pre = member(body, "prerelease");
            if (strcmp(draft.data, "true") && strcmp(pre.data, "true") && update_tag_key(tag) >= 0)
                snprintf(s.latest, sizeof s.latest, "%s", tag);
            else
                snprintf(s.error, sizeof s.error, "no stable release in the record");
            clack_str_drop(&draft);
            clack_str_drop(&pre);
            clack_json_free(root);
        }
        int failed = update_save(s);
        LeaveCriticalSection(&up.lock);
        if (failed) return 0;
    }
    if (update_tag_key(s.latest) < 0 || update_tag_key(s.latest) <= update_key(up.version)) return 0;
    if (!strcmp(s.latest, s.skipped)) return 0;
    if (s.shown && now >= s.shown && now - s.shown < UPDATE_DAY) return 0;
    snprintf(latest, sizeof latest, "%s", s.latest);
    EnterCriticalSection(&up.lock);
    if (bezel_update_setting() == 1) snprintf(up.latest, sizeof up.latest, "%s", latest);
    LeaveCriticalSection(&up.lock);
    ClackString js = update_script(latest);
    for (int i = 0; i < 20 && bezel_update_setting() == 1; ++i, Sleep(1000)) {
        EnterCriticalSection(&up.lock);
        int done = up.seen || !up.latest[0];
        LeaveCriticalSection(&up.lock);
        if (done) break;
        bezel_eval_js(js.data);
    }
    clack_str_drop(&js);
    return 0;
}

static void update_start(void) {
    HANDLE h;
    if (bezel_update_setting() != 1 || update_key(up.version) < 0 || !up.cache[0] || update_env_off()) return;
    h = CreateThread(NULL, 0, update_win_thread, NULL, 0, NULL);
    if (h) CloseHandle(h);
}
#else
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>

extern char **environ;

#define UPDATE_DAY 86400

static struct {
    char name[128], repo[200], version[32];
    char cache[1100], off[1100]; /* the check's result; the "no" of the setting */
    char latest[32];             /* the tag the notice on screen names */
    int seen;                    /* the page said the line is up */
    pthread_mutex_t lock;
} up = { .lock = PTHREAD_MUTEX_INITIALIZER };

typedef struct { long long checked, shown; char latest[32], skipped[32], error[200]; } UpdateState;

/* x.y.z as one number; -1 for anything else, prereleases included. */
static long long update_key(const char *v) {
    long long key = 0;
    for (int part = 0; part < 3; ++part) {
        long long n = 0;
        int digits = 0;
        const char *start = v;
        for (; *v >= '0' && *v <= '9' && digits < 6; ++v, ++digits) n = n * 10 + (*v - '0');
        if (!digits || digits > 5 || (digits > 1 && *start == '0')) return -1;
        if (*v != (part < 2 ? '.' : '\0')) return -1;
        if (part < 2) ++v;
        key = key * 100000 + n;
    }
    return key;
}

static long long update_tag_key(const char *tag) { return update_key(tag[0] == 'v' ? tag + 1 : tag); }

/* A folder per app, named after it: "Good Night" is good-night. */
static void update_folder(char *out, size_t size, const char *variable, const char *mac,
                          const char *other, const char *file) {
    char slug[128];
    size_t n = 0;
    for (const char *p = up.name; *p && n < sizeof slug - 1; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c >= 'A' && c <= 'Z') slug[n++] = (char)(c + 32);
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c >= 128) slug[n++] = (char)c;
        else if (n && slug[n - 1] != '-') slug[n++] = '-';
    }
    slug[n] = '\0';
    const char *base = getenv(variable), *home = getenv("HOME");
#ifdef __APPLE__
    const char *under = mac;
    (void)other;
#else
    const char *under = other;
    (void)mac;
#endif
    int len = -1;
    if (base && base[0] == '/') len = snprintf(out, size, "%s/%s/%s", base, slug, file);
    else if (home && home[0] == '/') len = snprintf(out, size, "%s/%s/%s/%s", home, under, slug, file);
    if (!n || len < 0 || (size_t)len >= size) out[0] = '\0';
}

static void update_setup(const char *name, const char *repo, const char *version) {
    snprintf(up.name, sizeof up.name, "%s", name);
    snprintf(up.repo, sizeof up.repo, "%s", repo);
    snprintf(up.version, sizeof up.version, "%s", version);
    update_folder(up.cache, sizeof up.cache, "XDG_CACHE_HOME", "Library/Caches", ".cache", "update.json");
    update_folder(up.off, sizeof up.off, "XDG_CONFIG_HOME", "Library/Application Support", ".config", "updates-off");
}

/* Off by environment (BEZEL_ or <APP>_NO_UPDATE_CHECK) or under CI and agents. */
static int update_env_off(void) {
    static const char *const names[] = { "BEZEL_NO_UPDATE_CHECK", "CI", "CLAUDECODE",
                                         "CODEX_SANDBOX", "GEMINI_CLI", "AI_AGENT" };
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i) {
        const char *v = getenv(names[i]);
        if (v && *v) return 1;
    }
    char own[160];
    size_t n = 0;
    for (const char *p = up.name; *p && n < 128; ++p) {
        char c = *p;
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        own[n++] = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ? c : '_';
    }
    snprintf(own + n, sizeof own - n, "_NO_UPDATE_CHECK");
    const char *v = getenv(own);
    return v && *v;
}

/* The menu's switch: 1 on, 0 off, -1 when this app has no update notice. */
int bezel_update_setting(void) {
    if (!up.repo[0] || !up.off[0]) return -1;
    return access(up.off, F_OK) ? 1 : 0;
}

static void update_parents(const char *path) {
    char dir[1100];
    snprintf(dir, sizeof dir, "%s", path);
    for (char *p = dir + 1; *p; ++p)
        if (*p == '/') { *p = '\0'; mkdir(dir, 0700); *p = '/'; }
}

/* Whole file or nothing, readable only by its owner. */
static int update_write(const char *path, const char *text) {
    char tmp[1120];
    if (!path[0]) return -1;
    update_parents(path);
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) return -1;
    size_t len = strlen(text);
    int bad = write(fd, text, len) != (ssize_t)len;
    bad |= close(fd) != 0;
    if (!bad) bad = rename(tmp, path) != 0;
    if (bad) unlink(tmp);
    return bad ? -1 : 0;
}

void bezel_update_set(int on) {
    if (!up.off[0]) return;
    if (on) {
        unlink(up.off);
        return;
    }
    if (update_write(up.off, "")) fprintf(stderr, "bezel: cannot save the update setting: %s\n", strerror(errno));
    pthread_mutex_lock(&up.lock);
    up.latest[0] = '\0'; /* the buttons go with the line */
    pthread_mutex_unlock(&up.lock);
    bezel_eval_js("document.getElementById('bezel-update')?.remove();document.documentElement.style.removeProperty('--bezel-update-height');");
}

/* A string member of a JSON object, or "". */
static void update_text(ClackJson *root, const char *key, char *out, size_t size) {
    ClackString name = str(key);
    ClackJson *value = clack_json_object_get(root, name);
    out[0] = '\0';
    if (value) {
        ClackString json = clack_json_stringify(value);
        size_t n = 0;
        /* Plain strings only: anything with an escape is not a value we use. */
        if (json.len >= 2 && json.data[0] == '"' && !memchr(json.data, '\\', json.len)) {
            n = json.len - 2 < size - 1 ? json.len - 2 : size - 1;
            memcpy(out, json.data + 1, n);
        }
        out[n] = '\0';
        clack_str_drop(&json);
    }
    clack_str_drop(&name);
}

static ClackJson *update_parse(const char *text) {
    ClackString source = str(text), error = clack_str_new();
    ClackJson *root = clack_json_parse(source, &error);
    clack_str_drop(&source);
    clack_str_drop(&error);
    return root;
}

static UpdateState update_load(void) {
    UpdateState s = { 0 };
    char body[1024], number[32];
    FILE *f = up.cache[0] ? fopen(up.cache, "rb") : NULL;
    if (!f) return s;
    body[fread(body, 1, sizeof body - 1, f)] = '\0';
    fclose(f);
    ClackJson *root = update_parse(body);
    if (!root) return s;
    update_text(root, "checked", number, sizeof number);
    s.checked = atoll(number);
    update_text(root, "shown", number, sizeof number);
    s.shown = atoll(number);
    update_text(root, "latest", s.latest, sizeof s.latest);
    update_text(root, "skipped", s.skipped, sizeof s.skipped);
    update_text(root, "error", s.error, sizeof s.error);
    clack_json_free(root);
    return s;
}

static int update_save(UpdateState s) {
    char body[512];
    /* The three texts are versions or a fixed cause: nothing to escape. */
    snprintf(body, sizeof body,
             "{\"checked\":\"%lld\",\"shown\":\"%lld\",\"latest\":\"%s\",\"skipped\":\"%s\",\"error\":\"%s\"}\n",
             s.checked, s.shown, s.latest, s.skipped, s.error);
    return update_write(up.cache, body);
}

/* One GET with the system's curl: no cookies, no ~/.curlrc, 4 seconds. */
static int update_fetch(const char *url, const char *protocol, char *body, size_t size) {
    int fd[2];
    pid_t pid;
    if (pipe(fd)) return -1;
    fcntl(fd[0], F_SETFD, FD_CLOEXEC);
    fcntl(fd[1], F_SETFD, FD_CLOEXEC);
    char *const argv[] = { "curl", "--disable", "--silent", "--fail", "--max-time", "4",
        "--max-filesize", "1000000", "--user-agent", "bezel-update-check",
        "--proto", (char *)protocol, "--", (char *)url, NULL };
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fd[1], 1);
    int failed = posix_spawn(&pid, "/usr/bin/curl", &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(fd[1]);
    size_t used = 0;
    char spill[4096];
    while (!failed) {
        int room = used + 1 < size;
        ssize_t n = read(fd[0], room ? body + used : spill, room ? size - 1 - used : sizeof spill);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (room) used += (size_t)n;
    }
    body[used] = '\0';
    close(fd[0]);
    if (failed) return -1;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* Asks at most once a day, then says whether a notice is due: a newer stable
 * release, not skipped, and not shown in the last day. */
static int update_check(const char *url, const char *protocol, long long now, char *latest, size_t size) {
    UpdateState s = update_load();
    if (now - s.checked >= UPDATE_DAY || now < s.checked) {
        /* Two copies starting together: only the one holding the cache folder
         * asks. Locking the folder leaves no lock file behind. */
        char folder[1100];
        update_parents(up.cache);
        snprintf(folder, sizeof folder, "%s", up.cache);
        char *slash = strrchr(folder, '/');
        if (!slash) return 0;
        *slash = '\0';
        int lock = open(folder, O_RDONLY | O_CLOEXEC);
        if (lock < 0) return 0;
        if (flock(lock, LOCK_EX | LOCK_NB)) { close(lock); return 0; }
        s = update_load(); /* another copy may just have finished */
        if (s.checked && now >= s.checked && now - s.checked < UPDATE_DAY) { close(lock); goto judge; }
        /* Claim the day before asking, so a quit or a crash cannot repeat it.
         * No cache, no request. */
        s.checked = now;
        snprintf(s.error, sizeof s.error, "the check did not finish");
        if (update_save(s)) { close(lock); return 0; }
        static char body[262144];
        int code = update_fetch(url, protocol, body, sizeof body);
        pthread_mutex_lock(&up.lock);
        s = update_load();
        s.error[0] = '\0';
        ClackJson *root = code ? NULL : update_parse(body);
        if (code) snprintf(s.error, sizeof s.error, "curl exit %d", code);
        else if (!root) snprintf(s.error, sizeof s.error, "the release record is not JSON");
        else {
            char tag[32];
            update_text(root, "tag_name", tag, sizeof tag);
            ClackString draft = member(body, "draft"), pre = member(body, "prerelease");
            if (strcmp(draft.data, "true") && strcmp(pre.data, "true") && update_tag_key(tag) >= 0)
                snprintf(s.latest, sizeof s.latest, "%s", tag);
            else
                snprintf(s.error, sizeof s.error, "no stable release in the record");
            clack_str_drop(&draft);
            clack_str_drop(&pre);
            clack_json_free(root);
        }
        int failed = update_save(s);
        pthread_mutex_unlock(&up.lock);
        close(lock);
        if (failed) return 0;
    }
judge:
    if (update_tag_key(s.latest) < 0 || update_tag_key(s.latest) <= update_key(up.version)) return 0;
    if (!strcmp(s.latest, s.skipped)) return 0;
    if (s.shown && now >= s.shown && now - s.shown < UPDATE_DAY) return 0;
    snprintf(latest, size, "%s", s.latest);
    return 1;
}

/* The line at the bottom of the window. Names are JSON strings, and styles go
 * through the CSSOM, which the page's Content-Security-Policy allows. */
static ClackString update_script(const char *latest) {
    char line[256];
    snprintf(line, sizeof line, "%s %s is available. You have %s.", up.name, latest + (latest[0] == 'v'), up.version);
    ClackString raw = str(line), quoted = bezel_quote(raw);
    ClackString js = str("(()=>{const say=w=>window.bezel.invoke('bezel-update:'+w).catch(console.warn);"
        "const room=document.documentElement.style;"
        "if(document.getElementById('bezel-update')){say('shown');return}"
        "const e=(t,c)=>{const n=document.createElement(t);n.style.cssText=c;return n};"
        "const bar=e('div','position:fixed;left:0;right:0;bottom:0;z-index:2147483647;display:flex;flex-wrap:wrap;"
        "gap:8px;align-items:center;justify-content:flex-end;padding:8px 12px;box-sizing:border-box;"
        "color-scheme:light dark;background:Canvas;color:CanvasText;border-top:1px solid GrayText;"
        "font:13px/1.4 system-ui,sans-serif;letter-spacing:normal;text-transform:none;text-align:left');"
        "bar.id='bezel-update';bar.setAttribute('role','status');"
        "const text=e('span','flex:1 1 200px;margin:0');text.textContent=");
    clack_str_push_str(&js, quoted);
    clack_str_push_cstr(&js, ";bar.append(text);"
        "for(const [label,what] of [['Open release page','open'],['Later','later'],['Skip','skip']]){"
        "const b=e('button','font:inherit;margin:0;padding:3px 10px;width:auto;height:auto;border:1px solid GrayText;"
        "border-radius:6px;background:ButtonFace;color:ButtonText;cursor:pointer');"
        "b.type='button';b.textContent=label;"
        "b.onclick=()=>{bar.remove();room.removeProperty('--bezel-update-height');say(what)};bar.append(b)}"
        /* The page's CSS leaves this much room, so the line covers nothing. */
        "document.body.append(bar);"
        "const fit=()=>{if(bar.isConnected)room.setProperty('--bezel-update-height',bar.offsetHeight+'px');"
        "else room.removeProperty('--bezel-update-height')};"
        "new ResizeObserver(fit).observe(bar);fit();say('shown')})();");
    clack_str_drop(&raw);
    clack_str_drop(&quoted);
    return js;
}

static void *update_reap(void *child) {
    int status;
    if (waitpid((pid_t)(intptr_t)child, &status, 0) > 0 && (!WIFEXITED(status) || WEXITSTATUS(status)))
        fputs("bezel: could not open the release page\n", stderr);
    return NULL;
}

static void update_open(const char *url) {
#ifdef BEZEL_UPDATE_OPEN /* tests */
    BEZEL_UPDATE_OPEN(url);
#else
#ifdef __APPLE__
    const char *program = "/usr/bin/open";
#else
    const char *program = "/usr/bin/xdg-open";
#endif
    char *const argv[] = { (char *)program, (char *)url, NULL };
    pid_t pid;
    pthread_t thread;
    if (posix_spawn(&pid, program, NULL, NULL, argv, environ)) fprintf(stderr, "bezel: could not open %s\n", url);
    else if (!pthread_create(&thread, NULL, update_reap, (void *)(intptr_t)pid)) pthread_detach(thread);
#endif
}

/* The page saying the line is up, and the three buttons. Only while a notice is up, so a page cannot use them
 * to open anything by itself at another time. */
static int update_command(const char *cmd) {
    if (strncmp(cmd, "bezel-update:", 13)) return 0;
    const char *what = cmd + 13;
    pthread_mutex_lock(&up.lock);
    int done = 0;
    if (up.latest[0]) {
        if (!strcmp(what, "shown")) {
            UpdateState s = update_load();
            s.shown = (long long)time(NULL);
            up.seen = !update_save(s);
            pthread_mutex_unlock(&up.lock);
            return 1;
        }
        if (!strcmp(what, "open")) {
            char url[320];
            snprintf(url, sizeof url, "https://github.com/%s/releases/tag/%s", up.repo, up.latest);
            update_open(url);
            done = 1;
        } else if (!strcmp(what, "skip")) {
            UpdateState s = update_load();
            snprintf(s.skipped, sizeof s.skipped, "%s", up.latest);
            done = !update_save(s);
        } else {
            done = !strcmp(what, "later"); /* "shown" already waits a day */
        }
        if (done) up.latest[0] = '\0';
    }
    pthread_mutex_unlock(&up.lock);
    return done ? 1 : -1;
}

static void *update_run(void *unused) {
    (void)unused;
    char url[320], latest[32];
    snprintf(url, sizeof url, "https://api.github.com/repos/%s/releases/latest", up.repo);
    sleep(2); /* never in the way of the launch */
    if (bezel_update_setting() != 1) return NULL;
    if (!update_check(url, "=https", (long long)time(NULL), latest, sizeof latest)) return NULL;
    pthread_mutex_lock(&up.lock);
    /* It may have been switched off while the request ran. */
    if (bezel_update_setting() == 1) snprintf(up.latest, sizeof up.latest, "%s", latest);
    pthread_mutex_unlock(&up.lock);
    ClackString js = update_script(latest);
    /* There may be no page to take it yet: again until it says it has it. */
    for (int i = 0; i < 20 && bezel_update_setting() == 1; ++i, sleep(1)) {
        pthread_mutex_lock(&up.lock);
        int done = up.seen || !up.latest[0];
        pthread_mutex_unlock(&up.lock);
        if (done) break;
        bezel_eval_js(js.data);
    }
    clack_str_drop(&js);
    return NULL;
}

/* Never for a mirror or a headless run: the caller sees to that. */
static void update_start(void) {
    pthread_t thread;
    if (bezel_update_setting() != 1 || update_key(up.version) < 0 || !up.cache[0] || update_env_off()) return;
    if (!pthread_create(&thread, NULL, update_run, NULL)) pthread_detach(thread);
}
#endif
#endif
