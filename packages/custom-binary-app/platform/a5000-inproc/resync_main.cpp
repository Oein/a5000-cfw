// a5kresync.so: one-shot engine resync, injected into im.elf by the card launcher right after the
// emuNAND settings reload (emunand/launcher/LAUNCH.SH, docs/RE/settings/0005).
//
// The constructor runs inside a5kinject's dlopen on a hijacked im.elf thread, so it only starts a
// detached worker and returns. The worker resolves the engine, waits (up to 60 s) for the shooting
// screen, calls engineResync() once and records the outcome:
//   /android/a5k/resync.log   log lines (tmpfs)
//   /android/a5k/resync.res   one line: "OK <reason>" | "NOTNOW <reason>" | "FAIL <reason>"
//   /android/a5k/resync.done  written by engineResync on success (read by a5kinproc and the launcher)
// The library then stays mapped and idle (it is never dlclose'd from inside itself).
#include "resync.h"
#include "engine.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

namespace {

const char *LOG_PATH = "/android/a5k/resync.log";
const char *RES_PATH = "/android/a5k/resync.res";

void rlog(const char *fmt, ...) {
    char b[512];
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    int n = snprintf(b, sizeof b, "%5ld.%03ld ", (long)ts.tv_sec, ts.tv_nsec / 1000000L);
    va_list ap; va_start(ap, fmt); n += vsnprintf(b + n, sizeof b - n - 1, fmt, ap); va_end(ap);
    if (n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n';
    int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) { ssize_t w = write(fd, b, n); (void)w; close(fd); }
}

void result(const char *tag, const char *why) {
    char b[200];
    int n = snprintf(b, sizeof b, "%s %s\n", tag, why);
    int fd = open(RES_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { ssize_t w = write(fd, b, n); (void)w; close(fd); }
}

bool isImElf() {
    char path[32], c[32] = "";
    snprintf(path, sizeof path, "/proc/%d/comm", (int)getpid());
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    int r = read(fd, c, sizeof c - 1); close(fd);
    if (r < 0) r = 0;
    while (r && (c[r - 1] == '\n' || c[r - 1] == ' ')) r--;
    c[r] = 0;
    return !strcmp(c, "im.elf");
}

void *worker(void *) {
    static a5kinproc::Engine eng;
    for (int i = 0; i < 20 && !eng.resolve(); i++) { struct timespec t = { 0, 200000000L }; nanosleep(&t, 0); }
    rlog("a5kresync: start (pid %d) libObj=0x%lx vu=0x%lx", (int)getpid(), eng.libObj(), eng.vu());
    if (!eng.ok()) { rlog("a5kresync: engine NOT resolved -> nothing done"); result("FAIL", "engine not resolved"); return 0; }
    char why[160] = "";
    int r = a5kinproc::RESYNC_FAIL;
    for (int t = 0; t <= 120; t++) {                  // up to 60 s for the shooting screen
        r = a5kinproc::engineResync(&eng, rlog, why, sizeof why);
        if (r != a5kinproc::RESYNC_NOT_NOW) break;
        if (t == 0) rlog("a5kresync: waiting: %s", why);
        struct timespec s = { 0, 500000000L }; nanosleep(&s, 0);
    }
    const char *tag = r == a5kinproc::RESYNC_OK ? "OK" : r == a5kinproc::RESYNC_NOT_NOW ? "NOTNOW" : "FAIL";
    rlog("a5kresync: %s: %s", tag, why);
    result(tag, why);
    return 0;
}

__attribute__((constructor))
void a5kresync_ctor() {
    if (!isImElf()) return;
    mkdir("/android/a5k", 0777);
    unlink(RES_PATH);
    pthread_t t;
    pthread_attr_t a; pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, worker, 0) != 0) result("FAIL", "pthread_create failed");
    pthread_attr_destroy(&a);
}

}  // namespace
