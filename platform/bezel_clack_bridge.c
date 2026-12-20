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
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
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
static bool plugin_permits(const char *cmd) {
    size_t len = strlen(cmd);
    const char *line = native_commands.data, *end;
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

extern ClackString bezel_clack_ipc_dispatch(ClackString, ClackString);
static char *on_ipc(const char *cmd, const char *payload, void *ctx) {
    (void)ctx;
#ifdef BEZEL_HAS_APP_PLUGIN
    /* The platform has already validated the payload and dispatches built-ins
     * separately. Ungranted native commands fall through to the default deny. */
    if (!strncmp(cmd, "native.", 7) && plugin_permits(cmd)) {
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

int64_t bezel_bridge_run(ClackString title, int64_t w, int64_t h, int64_t flags,
                         ClackString eval, ClackString shot, int64_t timeout) {
    BezelWindowConfig cfg = BEZEL_WINDOW_CONFIG_DEFAULT;
    cfg.title = title.data;
    cfg.width = (int32_t)w;
    cfg.height = (int32_t)h;
    cfg.resizable = !!(flags & 1);
    cfg.frameless = !!(flags & 2);
    cfg.transparent = !!(flags & 4);
    cfg.vibrancy = !!(flags & 8);
    cfg.devtools = !!(flags & 16);
    cfg.headless = !!(flags & 32);
#ifdef BEZEL_HAS_APP_PLUGIN
    if (atexit(bezel_app_shutdown)) return BEZEL_EXIT_FAILED;
#endif
    bezel_set_ipc_handler(on_ipc, NULL);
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
int64_t bezel_write_bundle(ClackString dst, ClackString config, ClackString manifest) { return -1; }
#else
ClackString bezel_embedded_config(void) { return clack_str_new(); }
ClackString bezel_embedded_manifest(void) { return clack_str_new(); }
int64_t bezel_load_embedded(void) { return -1; }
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
