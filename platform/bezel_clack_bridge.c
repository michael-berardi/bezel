/* SPDX-License-Identifier: Apache-2.0
 * FFI boundary. Clack borrows string arguments and owns string results.
 * Only this file needs to know both the Clack runtime and Bezel ABIs. */
#if !defined(_WIN32) && !defined(BEZEL_BUNDLE)
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#endif
#include "clack_rt.h"
#include "bezel_platform.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define str clack_str_from_cstr
static bool clean(ClackString s) { return s.data && !memchr(s.data, 0, s.len); }

ClackString bezel_quote(ClackString s) {
    ClackJson *value = clack_json_str(s);
    ClackString json = clack_json_stringify(value);
    clack_json_free(value);
    return json;
}

/* The backend retains bytes, but copies the path and MIME type. Keep our
 * snapshot for the process lifetime, also for use by the bundle writer. */
typedef struct Asset {
    ClackString path, bytes;
    struct Asset *next;
} Asset;
static Asset *assets;
int64_t bezel_bridge_register_asset(ClackString path, ClackString bytes) {
    Asset *a = clack_alloc(sizeof *a);
    a->path = clack_str_clone(path);
    a->bytes = clack_str_clone(bytes);
    if (!clean(path) || bezel_register_asset(path.data, (uint8_t *)a->bytes.data,
                                             bytes.len, NULL)) {
        clack_str_drop(&a->bytes);
        clack_str_drop(&a->path);
        clack_free(a);
        return -1;
    }
    a->next = assets;
    assets = a;
    return 0;
}

#ifdef BEZEL_HAS_APP_PLUGIN
/* Return bezel_alloc'd JSON or bezel_ipc_error(), NULL if unhandled. */
extern char *bezel_app_ipc(const char *cmd, const char *payload_json);
extern void bezel_app_shutdown(void);
static ClackString native_commands;

/* The parser emits one canonical dotted command per line. Match the whole
 * command, never just its prefix or a colon/dot alias. */
static bool listed(ClackString list, const char *cmd) {
    size_t len = strlen(cmd);
    const char *line = list.data, *end;
    while (line && (end = strchr(line, '\n'))) {
        if ((size_t)(end - line) == len && !memcmp(line, cmd, len)) return true;
        line = end + 1;
    }
    return false;
}
#endif

static int64_t grants;
static ClackString app_dir, roots, info;
void bezel_bridge_set_capabilities(int64_t mask, ClackString dir,
                                   ClackString allowed, ClackString metadata,
                                   ClackString commands) {
#ifdef BEZEL_HAS_APP_PLUGIN
    native_commands = clack_str_clone(commands);
#else
    (void)commands;
#endif
    grants = mask;
    bezel_set_capabilities((uint32_t)mask & BEZEL_CAP_ALL);
    app_dir = clack_str_clone(dir);
    roots = clack_str_clone(allowed);
    info = clack_str_clone(metadata);
}
int64_t bezel_grants(void) { return grants; }
ClackString bezel_roots(void) { return clack_str_clone(roots); }
ClackString bezel_info(void) { return clack_str_clone(info); }
int64_t bezel_bridge_set_csp(ClackString s) { return bezel_set_csp(s.data); }
int64_t bezel_bridge_window_set_title(ClackString s) { return bezel_window_set_title(s.data); }
int64_t bezel_bridge_tray_set(ClackString s, ClackString tip) {
    return bezel_tray_set(s.len ? s.data : NULL, tip.len ? tip.data : NULL);
}
BEZEL_API int bezel_plugin_emit_event(const char *name, const char *json) {
    return bezel_emit_event(name, json);
}
int64_t bezel_bridge_emit_event(ClackString name, ClackString json) {
    return bezel_emit_event(name.data, json.data);
}
int64_t bezel_bridge_eval_js(ClackString s) { return bezel_eval_js(s.data); }
void bezel_bridge_quit(int64_t code) { bezel_quit((int)code); }

/* Mirror mode: a hidden, non-persistent, effect-denied twin of the app. The
 * policy is bezel_clack_mirror_gate in src/main.cl; every page command asks
 * it before anything else runs. Nothing here runs in a normal launch. */
extern int64_t bezel_clack_mirror_gate(ClackString);
static bool mirror, mirror_json;
static int64_t mirror_denied, want_w, want_h;
static ClackString hot_css, hot_js;
static ClackString mirror_allow; /* native commands the operator calls read-only */
static ClackString mirror_page; /* what the prelude saw: url and viewport */

/* Run options the Clack parser passes on. Returns the number of arguments
 * used, or less than 1 after reporting an unknown option or a bad value. */
int64_t bezel_bridge_option(ClackString arg, ClackString value) {
    static const char *const names[] = { "--mirror", "--json", "--width", "--height",
                                         "--hot-css", "--hot-js", "--allow-mirror-read" };
    const char *a = arg.data, *problem = "unknown option";
    int which = 0;
    while (which < 7 && strcmp(a, names[which])) ++which;
    if (which == 0) mirror = true;
    if (which == 1) mirror_json = true;
    if (which < 2) return 1;
    if (which == 7) goto bad;
    problem = "missing or invalid value";
    if (!value.len || !clean(value)) goto bad;
    if (which < 4) {
        char *end;
        long n = strtol(value.data, &end, 10);
        if (*end || n < 1 || n > 16384) goto bad;
        if (which == 2) want_w = n; else want_h = n;
    } else if (which < 6) {
        *(which == 4 ? &hot_css : &hot_js) = clack_str_clone(value);
    } else {
        if (!mirror_allow.data) mirror_allow = clack_str_new();
        for (size_t i = 0; i < value.len; ++i)
            clack_str_push_char(&mirror_allow, value.data[i] == ':' ? '.' : value.data[i]);
        clack_str_push_char(&mirror_allow, '\n');
    }
    return 2;
bad:
    fprintf(stderr, "bezel: %s: %s\n", problem, a);
    return 0;
}

extern ClackString bezel_clack_ipc_dispatch(ClackString, ClackString);
#ifdef BEZEL_UPDATE_NOTICE
static ClackString member(const char *json, const char *key);
#include "bezel_update.h"
#endif
static char *on_ipc(const char *cmd, const char *payload, void *ctx) {
    (void)ctx;
    if (mirror) {
        if (!strcmp(cmd, "bezel.mirror.page")) { /* sent by the prelude */
            if (mirror_page.data) clack_str_drop(&mirror_page);
            mirror_page = str(payload);
            return NULL;
        }
        ClackString name = str(cmd);
        bool permitted = bezel_clack_mirror_gate(name) == 1;
        clack_str_drop(&name);
#ifdef BEZEL_HAS_APP_PLUGIN
        if (!strncmp(cmd, "native.", 7) && listed(mirror_allow, cmd)) permitted = true;
#endif
        if (!permitted) { /* command names are at most 128 safe ASCII bytes */
            char denial[192];
            snprintf(denial, sizeof denial,
                     "{\"ok\":false,\"denied_by\":\"mirror\",\"command\":\"%s\"}", cmd);
            ++mirror_denied;
            return bezel_ipc_error(denial);
        }
    }
#ifdef BEZEL_UPDATE_NOTICE
    int update = update_command(cmd);
    if (update) return update > 0 ? NULL : bezel_ipc_error("no update notice to act on");
#endif
#ifdef BEZEL_HAS_APP_PLUGIN
    /* The platform has already validated the payload and dispatches built-ins
     * separately. Ungranted native commands fall through to the default deny. */
    if (!strncmp(cmd, "native.", 7) && listed(native_commands, cmd)) {
        char *reply = bezel_app_ipc(cmd, payload);
        return reply ? reply : bezel_ipc_error("unknown command");
    }
#endif
    ClackString c = str(cmd), p = str(payload);
    ClackString result = bezel_clack_ipc_dispatch(c, p);
    clack_str_drop(&c);
    clack_str_drop(&p);
    char *out;
    if (!result.len || result.data[0] == '!') {
        out = bezel_ipc_error(result.len ? result.data + 1 : "empty IPC result");
    } else {
        out = bezel_alloc(result.len + 1);
        if (out) memcpy(out, result.data, result.len + 1);
    }
    clack_str_drop(&result);
    return out;
}

/* One member of a JSON object as JSON text, or "null". */
static ClackString member(const char *json, const char *key) {
    ClackString text = str(json ? json : ""), name = str(key), error = clack_str_new();
    ClackJson *root = clack_json_parse(text, &error);
    ClackJson *value = root ? clack_json_object_get(root, name) : NULL;
    ClackString out = value ? clack_json_stringify(value) : str("null");
    if (root) clack_json_free(root);
    clack_str_drop(&text);
    clack_str_drop(&name);
    clack_str_drop(&error);
    return out;
}

/* The prelude hot-swaps CSS and JS after the page has loaded, before the eval
 * and the screenshot, then reports the page it sees. A mirror always ends:
 * with its work, or at a deadline. */
static bool hot_file(ClackString path, ClackString *text) {
    ClackString error = clack_str_new();
    if (clack_fs_read_to_string(path, text, &error) && clean(*text)) return true;
    fprintf(stderr, "bezel: cannot read %s\n", path.data);
    return false;
}
static int64_t mirror_run(BezelWindowConfig *cfg, ClackString eval, ClackString shot, int64_t timeout) {
    ClackString pre = clack_str_new(), text = clack_str_new();
    if (hot_css.len) {
        if (!hot_file(hot_css, &text)) return BEZEL_EXIT_FAILED;
        ClackString css = bezel_quote(text);
        clack_str_push_cstr(&pre, "{let s=document.getElementById('__bezel_mirror_hot_css');"
            "if(!s){s=document.createElement('style');s.id='__bezel_mirror_hot_css';"
            "(document.head||document.documentElement).appendChild(s)}s.textContent=");
        clack_str_push_str(&pre, css);
        clack_str_push_cstr(&pre, "}\n");
    }
    if (hot_js.len) {
        if (!hot_file(hot_js, &text)) return BEZEL_EXIT_FAILED;
        clack_str_push_cstr(&pre, "await (async function(){\n");
        clack_str_push_str(&pre, text);
        clack_str_push_cstr(&pre, "\n})();\n");
    }
    clack_str_push_cstr(&pre, "await window.bezel.invoke('bezel.mirror.page',{url:location.href,"
        "viewport:{width:innerWidth,height:innerHeight}});");
    bezel_set_capabilities(0);
    bezel_set_mirror(pre.data);
    cfg->headless = 1;
    int64_t code = bezel_run(cfg, NULL, eval.len ? eval.data : "null",
                             shot.len ? shot.data : NULL, timeout ? (int)timeout : 30000);
    const char *value = eval.len ? bezel_mirror_result() : NULL;
    if (!mirror_json) {
        if (value) puts(value);
        return code;
    }
    ClackString app = member(info.data, "name"), url = member(mirror_page.data, "url");
    ClackString view = member(mirror_page.data, "viewport"), png = bezel_quote(shot);
    printf("{\"ok\":%s,\"mirror\":true,\"app\":%s,\"url\":%s,\"viewport\":%s,\"eval\":%s,"
           "\"screenshot\":%s,\"denied_count\":%lld,\"effect_denied\":true}\n",
           code ? "false" : "true", app.data, url.data, view.data, value ? value : "null",
           shot.len && !code ? png.data : "null", (long long)mirror_denied);
    return code;
}

/* The [updates] section of an app's bezel.toml. */
void bezel_bridge_set_updates(ClackString name, ClackString repo, ClackString version) {
#ifdef BEZEL_UPDATE_NOTICE
    update_setup(name.data, repo.data, version.data);
#else
    (void)name; (void)repo; (void)version;
#endif
}

int64_t bezel_bridge_run(ClackString title, int64_t w, int64_t h, int64_t flags,
                         ClackString eval, ClackString shot, int64_t timeout) {
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.title = title.data;
    cfg.width = (int32_t)(want_w ? want_w : w);
    cfg.height = (int32_t)(want_h ? want_h : h);
    cfg.resizable = !!(flags & 1);
    cfg.frameless = !!(flags & 2);
    cfg.transparent = !!(flags & 4);
    cfg.vibrancy = !!(flags & 8);
    cfg.devtools = !!(flags & 16);
    cfg.headless = !!(flags & 32);
    if (!mirror && (mirror_json || hot_css.len || hot_js.len || mirror_allow.len)) {
        fputs("bezel: mirror options need --mirror\n", stderr);
        return BEZEL_EXIT_FAILED;
    }
#ifdef BEZEL_HAS_APP_PLUGIN
    if (atexit(bezel_app_shutdown)) return BEZEL_EXIT_FAILED;
#endif
    bezel_set_ipc_handler(on_ipc, NULL);
    if (mirror) return mirror_run(&cfg, eval, shot, timeout);
#ifdef BEZEL_UPDATE_NOTICE
    if (!cfg.headless) update_start();
#endif
    return bezel_run(&cfg, NULL, eval.len ? eval.data : NULL,
                     shot.len ? shot.data : NULL, (int)timeout);
}

/* Reject symlinks before walking web/ or loading a config. */
int64_t bezel_file_kind(ClackString path) {
    if (!clean(path)) return -1;
#ifdef _WIN32
    DWORD a = GetFileAttributesA(path.data);
    if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_REPARSE_POINT)) return -1;
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? 2 : 1;
#else
    struct stat st;
    if (lstat(path.data, &st)) return -1;
    return S_ISDIR(st.st_mode) ? 2 : S_ISREG(st.st_mode) ? 1 : -1;
#endif
}

static int compare_names(const void *a, const void *b) {
    return strcmp(((const ClackString *)a)->data, ((const ClackString *)b)->data);
}
static ClackString sorted_names(ClackVec *names) {
    if (names->len) qsort(names->data, names->len, sizeof(ClackString), compare_names);
    ClackString s = str("[");
    for (size_t i = 0; i < names->len; ++i) {
        ClackString *name = (ClackString *)names->data + i;
        ClackString item = bezel_quote(*name);
        if (i) clack_str_push_char(&s, ',');
        clack_str_push_str(&s, item);
        clack_str_drop(&item);
        clack_str_drop(name);
    }
    clack_vec_drop(names);
    clack_str_push_char(&s, ']');
    return s;
}

#ifndef _WIN32
/* The policy engine has already required a segment-boundary root match.
 * Canonicalize the existing parent (including for new files), and *also*
 * walk from the app descriptor with O_NOFOLLOW, never following links
 * even if somebody replaces a component after realpath. */
static ClackString list_files(int fd) {
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return str("!directory unavailable"); }
    ClackVec names = clack_vec_new(sizeof(ClackString));
    struct dirent *ent;
    while ((ent = readdir(dir))) {
        struct stat st;
        if (fstatat(fd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) ||
            !S_ISREG(st.st_mode) || st.st_nlink != 1) continue;
        ClackString name = str(ent->d_name);
        clack_vec_push_raw(&names, &name);
    }
    closedir(dir);
    return sorted_names(&names);
}

ClackString bezel_scoped_file(int64_t op, ClackString path, ClackString content) {
    const char *denied = "!capability denied: unsafe or unavailable path";
    if (!clean(path) || !path.len || *path.data == '/' || (op != 16 && op != 32 && op != 64)) return str(denied);
    char *rel = strdup(path.data);
    if (!rel) return str(denied);
    char *leaf = strrchr(rel, '/');
    if (op != 64) {
        if (!leaf) { free(rel); return str(denied); }
        *leaf++ = 0;
    }
    char full[PATH_MAX], canonical[PATH_MAX];
    int n = snprintf(full, sizeof full, "%s/%s", app_dir.data, rel);
    if (n < 0 || (size_t)n >= sizeof full || !realpath(full, canonical) || strcmp(full, canonical)) {
        free(rel);
        return str(denied);
    }
    int dir = open(app_dir.data, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    char *state = NULL;
    for (char *p = strtok_r(rel, "/", &state); p && dir >= 0; p = strtok_r(NULL, "/", &state)) {
        int child = openat(dir, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(dir);
        dir = child;
    }
    if (dir < 0) { free(rel); return str(denied); }
    if (op == 64) { free(rel); return list_files(dir); }
    int flags = op == 32 ? O_WRONLY | O_CREAT : O_RDONLY;
    int fd = openat(dir, leaf, flags | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600);
    close(dir);
    free(rel);
    if (fd < 0) return str(denied);
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1) {
        close(fd);
        return str(denied);
    }
    FILE *f = fdopen(fd, op == 32 ? "wb" : "rb");
    if (!f) { close(fd); return str(denied); }
    if (op == 32) {
        bool ok = !ftruncate(fd, 0) && fwrite(content.data, 1, content.len, f) == content.len;
        return str(!fclose(f) && ok ? "true" : "!write failed");
    }
    ClackString data = clack_str_new();
    char buf[8192];
    size_t len;
    while ((len = fread(buf, 1, sizeof buf, f))) clack_str_push_len(&data, buf, len);
    ClackString result = ferror(f) ? str("!read failed") : bezel_quote(data);
    fclose(f);
    clack_str_drop(&data);
    return result;
}
#else
/* Pin every directory without FILE_SHARE_DELETE and never traverse a reparse
 * point. Reject Win32 path aliases, alternate streams and device handles. */
ClackString bezel_scoped_file(int64_t op, ClackString path, ClackString content) {
    ClackString out = str("!capability denied: unsafe or unavailable path");
    if (!clean(path) || !path.len || (op != 16 && op != 32 && op != 64) || strpbrk(path.data, ":\\*?")) return out;
    HANDLE locks[128];
    int count = 0;
    ClackString full = clack_str_clone(app_dir), rel = clack_str_clone(path);
    char *p = rel.data;
    while (p) {
        char *next = strchr(p, '/');
        if (next) *next++ = 0;
        if (!*p || count == 128 || strchr(". ", p[strlen(p)-1])) goto end;
        clack_str_push_char(&full, '\\');
        clack_str_push_cstr(&full, p);
        bool dir = next || op == 64;
        HANDLE h = CreateFileA(full.data, dir ? FILE_LIST_DIRECTORY : op == 32 ? GENERIC_WRITE : GENERIC_READ,
            FILE_SHARE_READ, NULL, !dir && op == 32 ? OPEN_ALWAYS : OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h == INVALID_HANDLE_VALUE) goto end;
        locks[count++] = h;
        BY_HANDLE_FILE_INFORMATION st;
        if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &st) ||
            (st.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            dir != !!(st.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (!dir && st.nNumberOfLinks != 1)) goto end;
        p = next;
    }
    HANDLE h = locks[count-1];
    if (op == 64) {
        bool ok;
        ClackVec names = clack_fs_read_dir(full, &ok);
        if (ok) { clack_str_drop(&out); out = sorted_names(&names); }
    } else if (op == 32) {
        DWORD len;
        if (content.len <= MAXDWORD && SetEndOfFile(h) && WriteFile(h, content.data, (DWORD)content.len, &len, NULL) && len == content.len) {
            clack_str_drop(&out); out = str("true");
        }
    } else {
        ClackString data = clack_str_new();
        char buf[8192]; DWORD len;
        while (ReadFile(h, buf, sizeof buf, &len, NULL)) {
            if (!len) { clack_str_drop(&out); out = bezel_quote(data); break; }
            clack_str_push_len(&data, buf, len);
        }
        clack_str_drop(&data);
    }
end:
    while (count) CloseHandle(locks[--count]);
    clack_str_drop(&full); clack_str_drop(&rel);
    return out;
}
#endif

#ifdef BEZEL_BUNDLE
ClackString bezel_embedded_config(void) { return clack_str_from_len((const char *)config_bytes, sizeof config_bytes - 1); }
ClackString bezel_embedded_manifest(void) { return clack_str_from_len((const char *)manifest_bytes, sizeof manifest_bytes - 1); }
int64_t bezel_load_embedded(void) { return register_bundle(); }
ClackString bezel_stage(void) { return clack_str_new(); }
ClackString bezel_self(void) { return clack_str_new(); }
int64_t bezel_write_bundle(ClackString dst, ClackString config, ClackString manifest) { return -1; }
#else
ClackString bezel_embedded_config(void) { return clack_str_new(); }
ClackString bezel_embedded_manifest(void) { return clack_str_new(); }
int64_t bezel_load_embedded(void) { return -1; }
/* Real path of this program. argv[0] is just "bezel" when found on PATH. */
ClackString bezel_self(void) {
#ifdef _WIN32
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
    return n && n < MAX_PATH ? str(path) : clack_str_new();
#else
#ifdef __APPLE__
    char link[4096];
    uint32_t size = sizeof link;
    if (_NSGetExecutablePath(link, &size)) return clack_str_new();
#else
    const char *link = "/proc/self/exe";
#endif
    char *path = realpath(link, NULL);
    ClackString out = path ? str(path) : clack_str_new();
    free(path);
    return out;
#endif
}
ClackString bezel_stage(void) {
#ifdef _WIN32
    char base[MAX_PATH], name[MAX_PATH];
    if (GetTempPathA(MAX_PATH, base) && GetTempFileNameA(base, "bzl", 0, name) &&
        DeleteFileA(name) && CreateDirectoryA(name, NULL)) return str(name);
    return clack_str_new();
#else
    char dir[] = "/tmp/bezel.XXXXXX";
    return mkdtemp(dir) ? str(dir) : clack_str_new();
#endif
}

/* The rest of this block serves `bezel update` in src/update.cl; built apps
 * have none of it. Windows has no terminal notice and no background check. */
int64_t bezel_tty(int64_t fd) {
#ifdef _WIN32
    (void)fd;
    return 0;
#else
    return isatty((int)fd) != 0;
#endif
}
/* Start a low-priority helper that outlives this command and its terminal. */
int64_t bezel_detach(ClackString program, ClackString a, ClackString b) {
#ifdef _WIN32
    (void)program; (void)a; (void)b;
    return -1;
#else
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid) {
        int status;
        return waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status) ? 0 : -1;
    }
    if (setsid() < 0) _exit(1);
    pid = fork();
    if (pid) _exit(pid < 0);
    int null = open("/dev/null", O_RDWR);
    if (null < 0 || dup2(null, 0) < 0 || dup2(null, 1) < 0 || dup2(null, 2) < 0 || chdir("/")) _exit(1);
    for (int fd = 3; fd < 256; ++fd) close(fd);
    setpriority(PRIO_PROCESS, 0, 10);
    execl(program.data, "bezel", a.data, b.data, (char *)NULL);
    _exit(127);
#endif
}
/* Lock a folder until bezel_unlock or the end of this process; two at most.
 * Tries are a tenth of a second apart. */
static int locks[2] = {-1, -1};
int64_t bezel_lock(ClackString dir, int64_t tries) {
#ifdef _WIN32
    (void)dir; (void)tries;
    return 0;
#else
    int *fd = locks[0] < 0 ? &locks[0] : &locks[1];
    if (!clean(dir) || *fd >= 0) return -1;
    *fd = open(dir.data, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    while (*fd >= 0 && flock(*fd, LOCK_EX | LOCK_NB)) {
        struct timespec pause = {0, 100000000};
        if (--tries < 1) { close(*fd); *fd = -1; }
        else nanosleep(&pause, NULL);
    }
    return *fd < 0 ? -1 : 0;
#endif
}
int64_t bezel_unlock(void) {
#ifndef _WIN32
    for (int i = 1; i >= 0; --i) {
        if (locks[i] >= 0) close(locks[i]);
        locks[i] = -1;
    }
#endif
    return 0;
}
/* Two paths trade places in one step, or nothing changes. */
int64_t bezel_exchange(ClackString a, ClackString b) {
#ifdef __APPLE__
    return clean(a) && clean(b) ? renamex_np(a.data, b.data, RENAME_SWAP) : -1;
#else
    (void)a; (void)b;
    return -1;
#endif
}
/* A new folder that only its owner can open. */
int64_t bezel_private_dir(ClackString path) {
#ifdef _WIN32
    (void)path;
    return -1;
#else
    return clean(path) ? mkdir(path.data, 0700) : -1;
#endif
}
/* 1 only if nothing is there; 0 also when we are not allowed to look. */
int64_t bezel_missing(ClackString path) {
    struct stat st;
    return clean(path) && stat(path.data, &st) && errno == ENOENT;
}
/* Seconds since the file changed, or -1. */
int64_t bezel_age(ClackString path) {
    struct stat st;
    return clean(path) && !stat(path.data, &st) ? (int64_t)(time(NULL) - st.st_mtime) : -1;
}
/* At most `limit` bytes without C0, DEL and UTF-8 C1 control codes. Line
 * breaks stay, and a character is never cut in half. */
ClackString bezel_plain(ClackString s, int64_t limit) {
    ClackString out = clack_str_new();
    for (size_t i = 0; i < s.len; ++i) {
        unsigned char c = (unsigned char)s.data[i];
        if ((int64_t)out.len >= limit || ((c & 0xC0) != 0x80 && (int64_t)out.len + 4 > limit)) break;
        if (c == 0xC2 && i + 1 < s.len && ((unsigned char)s.data[i + 1] & 0xE0) == 0x80) { ++i; continue; }
        if ((c >= 32 && c != 127) || c == '\n') clack_str_push_char(&out, (char)c);
    }
    return out;
}

/* Generate numeric literals only: no app-controlled strings enter C syntax. */
static void array(FILE *f, const char *name, ClackString data) {
    fprintf(f, "static const unsigned char %s[] = {", name);
    for (size_t i = 0; i < data.len; ++i) {
        if (!(i % 32)) fputc('\n', f);
        fprintf(f, "%u,", (unsigned char)data.data[i]);
    }
    fputs("0};\n", f);
}
int64_t bezel_write_bundle(ClackString dst, ClackString config, ClackString manifest) {
    FILE *f = fopen(dst.data, "wb");
    if (!f) return -1;
    fputs("#define BEZEL_BUNDLE 1\n#ifndef _WIN32\n#define _DARWIN_C_SOURCE\n"
          "#define _POSIX_C_SOURCE 200809L\n#define _XOPEN_SOURCE 700\n#endif\n#include \"bezel_platform.h\"\n", f);
    array(f, "config_bytes", config);
    array(f, "manifest_bytes", manifest);
    int i = 0;
    for (Asset *a = assets; a; a = a->next, ++i) {
        char name[40];
        snprintf(name, sizeof name, "path_%d", i);
        array(f, name, a->path);
        snprintf(name, sizeof name, "data_%d", i);
        array(f, name, a->bytes);
    }
    fputs("static int register_bundle(void) {\n", f);
    for (int j = 0; j < i; ++j)
        fprintf(f, "if (bezel_register_asset((const char *)path_%d, data_%d, sizeof data_%d - 1, NULL)) return -1;\n", j, j, j);
    fputs("return 0; }\n#include \"bridge_impl.h\"\n", f);
    int bad = ferror(f);
    return fclose(f) || bad ? -1 : 0;
}
#endif
