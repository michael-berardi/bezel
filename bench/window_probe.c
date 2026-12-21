// SPDX-License-Identifier: Apache-2.0
// window_probe <settle_ms> <binary>
// Launches a macOS app and prints one line of JSON: the time until its window
// is on screen, then the memory footprint (the number Activity Monitor shows)
// of the app plus the WebKit helper processes macOS runs on its behalf. A sample
// with anything missing is an error, never a smaller number.
// clang -O2 -framework ApplicationServices -o window_probe window_probe.c
#include <ApplicationServices/ApplicationServices.h>
#include <fcntl.h>
#include <libproc.h>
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

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static int window_visible(pid_t pid) {
    CFArrayRef list = CGWindowListCopyWindowInfo(
        kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
    if (!list) return 0;
    int found = 0;
    for (CFIndex i = 0; i < CFArrayGetCount(list) && !found; i++) {
        CFDictionaryRef w = CFArrayGetValueAtIndex(list, i);
        int owner = 0;
        CGRect r;
        CFNumberGetValue(CFDictionaryGetValue(w, kCGWindowOwnerPID), kCFNumberIntType, &owner);
        found = owner == pid &&
                CGRectMakeWithDictionaryRepresentation(CFDictionaryGetValue(w, kCGWindowBounds), &r) &&
                r.size.width > 300 && r.size.height > 300;
    }
    CFRelease(list);
    return found;
}

// Returns 0 and prints the sample, or prints the reason and returns 1.
static int measure(pid_t app, double shown) {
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
    printf("{\"window_ms\":%.1f,\"processes\":%d,\"webkit_helpers\":%d,\"footprint_bytes\":%llu}\n", shown, count, helpers, total);
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 3) { fputs("usage: window_probe <settle_ms> <binary>\n", stderr); return 2; }
    posix_spawnattr_t attr;
    posix_spawn_file_actions_t files;
    posix_spawnattr_init(&attr);
    posix_spawn_file_actions_init(&files);
    if (responsibility_spawnattrs_setdisclaim(&attr, 1)) { fputs("cannot detach app from the shell\n", stderr); return 1; }
    posix_spawn_file_actions_addopen(&files, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);

    char *args[] = {argv[2], NULL};
    pid_t app;
    double start = now_ms(), shown = -1;
    if (posix_spawn(&app, argv[2], &files, &attr, args, environ)) { perror("spawn"); return 1; }
    while (shown < 0 && now_ms() - start < 15000) {
        if (window_visible(app)) shown = now_ms() - start;
        else usleep(2000);
    }
    int rc = shown < 0;
    if (rc) fputs("no window after 15 s\n", stderr);
    else {
        usleep((useconds_t)atoi(argv[1]) * 1000);
        rc = measure(app, shown);
    }
    kill(app, SIGTERM);
    for (int i = 0; i < 100; i++) {
        if (waitpid(app, NULL, WNOHANG) == app) return rc;
        usleep(20000);
    }
    kill(app, SIGKILL);
    waitpid(app, NULL, 0);
    return rc;
}
