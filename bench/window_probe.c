// SPDX-License-Identifier: Apache-2.0
// window_probe <settle_ms> <window_shim.dylib> <binary> [arguments]
// Launches a macOS app without showing it and prints one line of JSON: the time
// until its window is on screen, the time until the page's first contentful
// paint, then the memory footprint (the number Activity Monitor shows) of the
// app plus the WebKit helper processes macOS runs on its behalf. A sample with
// anything missing is an error, never a smaller number.
// The shim makes the window fully transparent. The probe will not start an app
// that macOS would not load the shim into, and stops it if a window that is not
// fully transparent is ever listed on a display.
// clang -O2 -framework ApplicationServices -o window_probe window_probe.c
#include <ApplicationServices/ApplicationServices.h>
#include <fcntl.h>
#include <libproc.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
// WebKit helpers are children of launchd, so parent pids cannot tie them to an
// app. macOS tracks the owner as the "responsible" process instead.
extern pid_t responsibility_get_pid_responsible_for_pid(pid_t);
extern int responsibility_spawnattrs_setdisclaim(posix_spawnattr_t *, int);
extern int csops(pid_t, unsigned, void *, size_t);

#define SHIM_FD 3
static const char *shim;
static char marks[4096]; // "name ms" lines from the shim
static size_t marks_len;

static double now_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }

static int on_a_display(CGRect r) {
    CGDirectDisplayID ids[16];
    uint32_t n = 0;
    if (CGGetActiveDisplayList(16, ids, &n)) return 1;
    for (uint32_t i = 0; i < n; i++)
        if (CGRectIntersectsRect(r, CGDisplayBounds(ids[i]))) return 1;
    return 0;
}

// 1 on screen, 0 not yet, -1 when a window of the app could be seen.
static int window_state(pid_t pid) {
    CFArrayRef list = CGWindowListCopyWindowInfo(
        kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
    if (!list) return 0;
    int found = 0;
    for (CFIndex i = 0; i < CFArrayGetCount(list) && found >= 0; i++) {
        CFDictionaryRef w = CFArrayGetValueAtIndex(list, i);
        int owner = 0;
        double alpha = 1;
        CGRect r;
        CFNumberGetValue(CFDictionaryGetValue(w, kCGWindowOwnerPID), kCFNumberIntType, &owner);
        if (owner != pid) continue;
        CFNumberRef a = CFDictionaryGetValue(w, kCGWindowAlpha);
        if (a) CFNumberGetValue(a, kCFNumberDoubleType, &alpha);
        if (!CGRectMakeWithDictionaryRepresentation(CFDictionaryGetValue(w, kCGWindowBounds), &r)) continue;
        if (alpha > 0 && on_a_display(r)) found = -1;
        else if (r.size.width > 300 && r.size.height > 300) found = 1;
    }
    CFRelease(list);
    return found;
}

// Returns 0 with the numbers, or prints the reason and returns 1.
static int measure(pid_t app, int *processes, int *webkit, unsigned long long *bytes) {
    int cap = proc_listallpids(NULL, 0) + 512, count = 0, helpers = 0, saw_app = 0;
    pid_t *pids = calloc((size_t)cap, sizeof *pids);
    int n = pids ? proc_listallpids(pids, cap * (int)sizeof *pids) : 0;
    unsigned long long total = 0;
    if (n <= 0 || n >= cap) { free(pids); fputs("cannot list processes\n", stderr); return 1; }
    for (int i = 0; i < n; i++) {
        struct rusage_info_v4 ri;
        char name[256] = "";
        if (pids[i] != app && responsibility_get_pid_responsible_for_pid(pids[i]) != app) continue;
        proc_name(pids[i], name, sizeof name);
        if (proc_pid_rusage(pids[i], RUSAGE_INFO_V4, (rusage_info_t *)&ri)) {
            fprintf(stderr, "cannot measure process %d (%s)\n", pids[i], name);
            free(pids);
            return 1;
        }
        total += ri.ri_phys_footprint;
        count++;
        saw_app |= pids[i] == app;
        helpers += strstr(name, "WebKit") != NULL;
    }
    free(pids);
    // Every page needs its WebContent, GPU and Networking processes.
    if (!saw_app || helpers < 3) {
        fprintf(stderr, "incomplete sample: app %s, %d WebKit helpers\n", saw_app ? "running" : "gone", helpers);
        return 1;
    }
    *processes = count, *webkit = helpers, *bytes = total;
    return 0;
}

static pid_t launch(char **args, short flags, int out) {
    posix_spawnattr_t attr;
    posix_spawn_file_actions_t files;
    pid_t app = -1;
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_init(&files);
    if (responsibility_spawnattrs_setdisclaim(&attr, 1)) { fputs("cannot detach app from the shell\n", stderr); return -1; }
    posix_spawnattr_setflags(&attr, flags);
    posix_spawn_file_actions_addopen(&files, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
    if (out >= 0) posix_spawn_file_actions_adddup2(&files, out, SHIM_FD);
    if (posix_spawn(&app, args[0], &files, &attr, args, environ)) { perror("spawn"); app = -1; }
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    return app;
}

static void stop(pid_t app, int sig) {
    kill(app, sig);
    for (int i = 0; i < 100; i++) {
        if (waitpid(app, NULL, WNOHANG) == app) return;
        usleep(20000);
    }
    kill(app, SIGKILL);
    waitpid(app, NULL, 0);
}

// Starts the app suspended, so none of it runs, and asks the kernel whether
// dyld would ignore DYLD_INSERT_LIBRARIES.
static int accepts_shim(char **args) {
    unsigned flags = 0;
    pid_t app = launch(args, POSIX_SPAWN_START_SUSPENDED, -1);
    if (app < 0) return 0;
    int known = csops(app, 0, &flags, sizeof flags) == 0;
    stop(app, SIGKILL);
    return known && !(flags & (0x800 | 0x2000 | 0x10000)); // restrict, library validation, hardened runtime
}

// Reads what the shim has said so far. Returns 0 once the app has closed it.
static int listen_shim(int fd, int wait_ms) {
    struct pollfd p = {fd, POLLIN, 0};
    if (poll(&p, 1, wait_ms) <= 0) return 1;
    ssize_t n = read(fd, marks + marks_len, sizeof marks - 1 - marks_len);
    if (n > 0) marks[marks_len += (size_t)n] = 0;
    return n > 0;
}

static double mark(const char *name) {
    size_t n = strlen(name);
    for (char *p = marks; *p; p = strchr(p, '\n') + 1) {
        if (!strncmp(p, name, n) && p[n] == ' ') return atof(p + n);
        if (!strchr(p, '\n')) break;
    }
    return -1;
}

int main(int argc, char **argv) {
    if (argc < 4) { fputs("usage: window_probe <settle_ms> <window_shim.dylib> <binary> [arguments]\n", stderr); return 2; }
    char number[8];
    int page = !getenv("BEZEL_PROBE_NO_PAGE"); // set when no page will be drawn: skips paint and memory
    int out[2], state = 0, rc = 1, status = 0, gone = 0, processes = 0, helpers = 0;
    unsigned long long bytes = 0;
    shim = argv[2];
    if (access(shim, R_OK)) { perror(shim); return 2; }
    setenv("DYLD_INSERT_LIBRARIES", shim, 1);
    snprintf(number, sizeof number, "%d", SHIM_FD);
    setenv("BEZEL_SHIM_FD", number, 1);
    if (!accepts_shim(argv + 3)) { fputs("refused: the shim would not load, so the window would be visible\n", stderr); return 1; }
    if (pipe(out)) { perror("pipe"); return 1; }
    fcntl(out[0], F_SETFD, FD_CLOEXEC);
    if (out[1] != SHIM_FD) fcntl(out[1], F_SETFD, FD_CLOEXEC);

    double start = now_ms(), shown = -1;
    pid_t app = launch(argv + 3, 0, out[1]);
    if (app < 0) return 1;
    close(out[1]);
    // The shim reports before the app's main runs.
    while (mark("shim") < 0 && now_ms() - start < 10000 && listen_shim(out[0], 1000)) {}
    if (mark("shim") < 0) { fputs("refused: the shim did not load\n", stderr); stop(app, SIGKILL); return 1; }
    while (shown < 0 && now_ms() - start < 15000) {
        state = window_state(app);
        if (state < 0) break;
        if (state) shown = now_ms() - start;
        else if ((gone = waitpid(app, &status, WNOHANG) == app)) break;
        else usleep(1000);
    }
    if (shown >= 0) {
        while (page && mark("paint") < 0 && mark("no_paint") < 0 && now_ms() - start < 20000 && listen_shim(out[0], 1000)) {}
        double left = shown + atoi(argv[1]) - (now_ms() - start);
        if (left > 0) usleep((useconds_t)(left * 1000));
        state = window_state(app);
        while (listen_shim(out[0], 0) && poll(&(struct pollfd){out[0], POLLIN, 0}, 1, 0) > 0) {}
        gone = waitpid(app, &status, WNOHANG) == app;
    }
    if (state < 0) fputs("stopped: a window could be seen\n", stderr);
    else if (shown < 0) fputs(gone ? "the app ended without a window\n" : "no window after 15 s\n", stderr);
    else if (!page) rc = 0;
    else if (gone) fputs("the app ended early\n", stderr);
    else if (mark("paint") < 0) fputs("the page never painted\n", stderr);
    else rc = measure(app, &processes, &helpers, &bytes);
    if (!gone) stop(app, state < 0 ? SIGKILL : SIGTERM);
    if (rc) return rc;
    printf("{\"window_ms\":%.1f,", shown);
    if (page) printf("\"paint_ms\":%.1f,\"processes\":%d,\"webkit_helpers\":%d,\"footprint_bytes\":%llu,",
                     mark("paint") - start, processes, helpers, bytes);
    if (gone) printf("\"exit\":%d,", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    printf("\"marks\":{");
    for (char *p = marks, *sep = ""; *p; sep = ",") {
        char name[64];
        double at;
        if (sscanf(p, "%63s %lf", name, &at) == 2) printf("%s\"%s\":%.1f", sep, name, at - start);
        if (!(p = strchr(p, '\n'))) break;
        p++;
    }
    puts("}}");
    return 0;
}
