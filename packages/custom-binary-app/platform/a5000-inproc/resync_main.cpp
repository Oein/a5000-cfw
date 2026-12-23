// a5kresync.so: engine resync after the emuNAND settings reload, injected into im.elf by the card
// launcher right after the reload (emunand/launcher/LAUNCH.SH, docs/RE/settings/0005, 0006).
//
// The constructor runs inside a5kinject's dlopen on a hijacked im.elf thread, so it only starts a
// detached worker and returns. The worker resolves the engine and runs resyncWatch(): it attempts
// the resync whenever the camera shows a shooting screen and waits -- with no time limit -- while
// it does not (an Android app in front, playback, the stock menu), so the resync happens the moment
// the user is back in the shooting screen. A failed attempt is retried (back-off, at most 10).
//   /android/a5k/resync.log    log lines (tmpfs)
//   /android/a5k/resync.state  "WAIT <reason>" while waiting, then "OK|FAIL <reason>" (rewritten)
//   /android/a5k/resync.res    one line, written ONCE at the end: "OK <reason>" | "FAIL <reason>"
//                              (the launcher waits for this file; settings/0006 §6 for the launcher
//                              side of a resync that is still waiting when the launcher finishes)
//   /android/a5k/resync.done   written by engineResync on success (read by a5kinproc and the launcher)
// The library then stays mapped and idle (it is never dlclose'd from inside itself). Debug builds
// keep a small command channel (/android/a5k/rscmd -> rsout) for the emulator measurements.
//
// Because it stays mapped for the whole guarded session, it also owns the session's refuse-all
// USB storage start gate (docs/RE/usb/0005 §8-§9, msc_gate.h). The launcher injects it in its
// checks phase, BEFORE it loads the guard, and refuses to load the guard unless the constructor
// logged the gate as installed. The constructor swaps the libUsbControl.so StartGadget slot to
// residentStartGate() when no guard is loaded yet, or when the guard is UP or AWAY. The gate
// refuses every Auto / Mass Storage start while the guard owns the card, whichever menu chose the
// mode, and passes everything while there is no guard or once it is DETACHED or LATCHED. The UI
// takes the slot over while it runs and hands it back when it stops. Log lines "usb-gate: ..."
// go to resync.log.
//
// Injected that early, the worker first waits (no time limit) for the launcher's reload marker
// (bkreload.done), and while /android/a5k/resync.hold exists (test knob A5K_FAULT=resync, released
// by a later launcher run). Then it runs the resync as before.
#include "resync.h"
#include "engine.h"
#include "dbg_vcall.h"
#include "msc_gate.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

namespace {

const char *LOG_PATH = "/android/a5k/resync.log";
const char *RES_PATH = "/android/a5k/resync.res";
const char *HOLD_PATH = "/android/a5k/resync.hold";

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

// One line in the launcher's progress file (resync.h RESYNC_STATE_FILE), as resyncWatch writes it.
void stateLine(const char *tag, const char *why) {
    char b[200];
    int n = snprintf(b, sizeof b, "%s %s\n", tag, why);
    int fd = open(a5kinproc::RESYNC_STATE_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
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

a5kinproc::Engine g_eng;

// ---- resident USB storage start gate (msc_gate.h) ----
const char *GUARD_NODE = "/proc/a5k_emunand";
a5kinproc::mscgate::StartGadget g_nativeStart;

// First line of the guard node into `line`; false when it cannot be read.
bool guardLine(char *line, int size) {
    FILE *f = fopen(GUARD_NODE, "r");
    if (!f) return false;
    bool ok = fgets(line, size, f) != 0;
    fclose(f);
    return ok;
}

bool guardModuleLoaded() {
    FILE *f = fopen("/proc/modules", "r");
    if (!f) return true;   // unknown: fail closed
    char line[200]; bool hit = false;
    while (!hit && fgets(line, sizeof line, f))
        hit = !strncmp(line, "a5k_emunand ", 12) || !strncmp(line, "a5k_nandguard ", 14);
    fclose(f);
    return hit;
}

// Called by libUsbControl.so instead of StartGadget. Mask bit 0 = the mass-storage function
// (Mass Storage mask 1, Auto mask 3); MTP and PC Remote do not set it.
int residentStartGate(void *wrapper, int mask, int option) {
    if (mask & 1) {
        char line[512];
        const bool read = guardLine(line, sizeof line);
        if (a5kinproc::mscgate::guardOwnsCard(read ? line : 0, read || guardModuleLoaded())) {
            char *sp = read ? strchr(line, ' ') : 0;
            if (sp) *sp = 0;
            rlog("usb-gate: refused native start mask=%d (%s)", mask, read ? line : "guard state unreadable");
            return -EPERM;   // UsbControl sends the normal failed StartGadget completion
        }
        rlog("usb-gate: passed native start mask=%d (the guard does not own the card)", mask);
    }
    return g_nativeStart(wrapper, mask, option);
}

// Constructor time, before the resync worker: install the gate when no guard is loaded yet (the
// launcher's checks phase) or when the guard owns the card. The launcher requires the
// "installed" line before it loads the guard.
void installResidentStartGate() {
    char line[512];
    const bool read = guardLine(line, sizeof line);
    if (!read && guardModuleLoaded()) {
        rlog("usb-gate: guard module loaded without a readable state node -> NO resident storage gate");
        return;
    }
    if (read && strncmp(line, "state=UP ", 9) && strncmp(line, "state=AWAY ", 11)) {
        char *sp = strchr(line, ' ');
        if (sp) *sp = 0;
        rlog("usb-gate: guard %s -> no resident storage gate", line);
        return;
    }
    unsigned long end = 0;
    const unsigned long base = a5kinproc::find_base("libUsbControl.so", &end);
    a5kinproc::mscgate::StartSlot s;
    if (!a5kinproc::mscgate::findStartSlot(base, end, &s)) {
        rlog("usb-gate: libUsbControl.so StartGadget slot not verified (base 0x%lx) -> NO resident storage gate", base);
        return;
    }
    a5kinproc::mscgate::StartGadget current = *s.slot;
    if (current != s.native && current != s.lazy) {
        rlog("usb-gate: StartGadget slot already redirected (0x%lx) -> resident storage gate not installed",
             (unsigned long)current);
        return;
    }
    g_nativeStart = s.native;
    if (!__sync_bool_compare_and_swap(s.slot, current, &residentStartGate)) {
        rlog("usb-gate: StartGadget slot changed during install -> NO resident storage gate");
        return;
    }
    rlog("usb-gate: resident storage start gate installed (slot was %s, %s)", current == s.native ? "native" : "lazy",
         read ? "guard owns the card" : "no guard yet: passes until the guard is UP");
}

#ifdef A5K_DEBUG
// Debug channel (emulator measurements, settings/0006): one command per line in /android/a5k/rscmd,
// answers appended to /android/a5k/rsout. Lets the harness read the view state and run the resync
// while the stock UI keeps every key (a5kinproc is not injected in those runs).
//   st        state line (funcMode, native, store 08B9/08BF/0009, engine groups 0/1/2)
//   resync    engineResync with RS_RERUN (the same gate as the shipped path)
//   loop N    N x resync with RS_RERUN, one per ~1.5 s (thread-safety stress, settings/0006 §7)
void dout(const char *fmt, ...) {
    char b[400];
    va_list ap; va_start(ap, fmt); int n = vsnprintf(b, sizeof b - 1, fmt, ap); va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n';
    int fd = open("/android/a5k/rsout", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) { ssize_t w = write(fd, b, n); (void)w; close(fd); }
    b[n - 1] = 0; rlog("dbg: %s", b);
}
void dexec(char *line) {
    {   // shared read probes (dbg_vcall.h): vcall / vrd / pbdiag / greys
        char cp[512]; strncpy(cp, line, sizeof cp - 1); cp[sizeof cp - 1] = 0;
        char *tok[16]; int n = 0; char *s2 = 0;
        for (char *t = strtok_r(cp, " \t\r\n", &s2); t && n < 16; t = strtok_r(0, " \t\r\n", &s2)) tok[n++] = t;
        if (n > 0 && a5kinproc::dbgv::exec(&g_eng, tok, n, dout)) return;
    }
    char *sp = 0, *cmd = strtok_r(line, " \t\r\n", &sp), *arg = strtok_r(0, " \t\r\n", &sp);
    if (!cmd) return;
    char s[300];
    if (!strcmp(cmd, "st")) { a5kinproc::resyncStateLine(&g_eng, s, sizeof s); dout("st: %s", s); }
    else if (!strcmp(cmd, "resync") || !strcmp(cmd, "loop")) {
        int n = (!strcmp(cmd, "loop") && arg) ? atoi(arg) : 1;
        if (n < 1) n = 1;
        if (n > 200) n = 200;
        int ok = 0, nn = 0, fl = 0;
        for (int i = 0; i < n; i++) {
            char why[160] = "";
            int r = a5kinproc::engineResync(&g_eng, rlog, why, sizeof why, a5kinproc::RS_RERUN);
            if (r == a5kinproc::RESYNC_OK) ok++; else if (r == a5kinproc::RESYNC_NOT_NOW) nn++; else fl++;
            a5kinproc::resyncStateLine(&g_eng, s, sizeof s);
            dout("%s %d/%d -> %d (%s) | %s", cmd, i + 1, n, r, why, s);
            if (n > 1) { struct timespec t = { 1, 500000000L }; nanosleep(&t, 0); }
        }
        if (n > 1) dout("loop done: ok %d notnow %d fail %d", ok, nn, fl);
    } else if (!strcmp(cmd, "gw") && arg) {        // test prep: stock Element group write (= our UI's apply path)
        char *a2 = strtok_r(0, " \t\r\n", &sp);
        int g = atoi(arg), v = a2 ? atoi(a2) : -1;
        static const int ok[] = { 0, 1, 2, 7, 9, 12, 20, 22, 24, 41, 49, 120, 187 };   // measured 0x107-only (0004 §3)
        bool allowed = false;
        for (unsigned i = 0; i < sizeof ok / sizeof ok[0]; i++) if (ok[i] == g) allowed = true;
        if (!allowed || v < 0) { dout("gw %d %d -> refused (not a measured group)", g, v); return; }
        int r = g_eng.cvpdmGroupWrite(g, v), rb = -1;
        for (int i = 0; i < 20; i++) { struct timespec t = { 0, 100000000L }; nanosleep(&t, 0); if (g_eng.cvpdmGroupRead(g, &rb) && rb == v) break; }
        dout("gw %d %d -> ret %d read-back %d", g, v, r, rb);
    } else if (!strcmp(cmd, "gr") && arg) {
        int g = atoi(arg), v = -1; bool k = g_eng.cvpdmGroupRead(g, &v);
        dout("gr %d -> %s %d", g, k ? "ok" : "fail", v);
    } else if (!strcmp(cmd, "ep") && arg) {        // menu/0012 s3.8: a stock item's execProc without our UI
        char *a2 = strtok_r(0, " \t\r\n", &sp);
        int g = atoi(arg), r = -1; bool called = false;
        if (a2 && !strcmp(a2, "direct")) r = g_eng.cvpdmCall(a5kinproc::Engine::CVPDM_EXEC, g, 0, &called);
        else {
            struct ExecArgs { int group; bool called; };
            ExecArgs args = { g, false };
            int vr = a5kinproc::callOnViewThread(&g_eng, [](void *p) -> int {
                ExecArgs *a = static_cast<ExecArgs *>(p);
                return g_eng.cvpdmCall(a5kinproc::Engine::CVPDM_EXEC, a->group, 0, &a->called);
            }, &args, sizeof args, &r);
            if (vr != a5kinproc::VT_RAN) { dout("ep %d -> view thread %d", g, vr); return; }
            called = args.called;
        }
        dout("ep %d -> %d%s [%s]", g, r, called ? "" : " (not called)", a2 ? a2 : "view thread");
    } else dout("unknown: %s (st | resync | loop N | gw G V | gr G | ep G [direct])", cmd);
}
void *dbgThread(void *) {
    for (;;) {
        struct timespec t = { 0, 200000000L }; nanosleep(&t, 0);
        int fd = open("/android/a5k/rscmd", O_RDWR);
        if (fd < 0) continue;
        char buf[512];
        ssize_t r = read(fd, buf, sizeof buf - 1);
        if (r > 0) { if (ftruncate(fd, 0) < 0) {} }
        close(fd);
        if (r <= 0) continue;
        buf[r] = 0;
        char *sp = 0;
        for (char *ln = strtok_r(buf, "\n", &sp); ln; ln = strtok_r(0, "\n", &sp)) dexec(ln);
    }
    return 0;
}
#endif

void *worker(void *) {
    for (int i = 0; i < 20 && !g_eng.resolve(); i++) { struct timespec t = { 0, 200000000L }; nanosleep(&t, 0); }
    rlog("a5kresync: start (pid %d) libObj=0x%lx vu=0x%lx", (int)getpid(), g_eng.libObj(), g_eng.vu());
    if (!g_eng.ok()) { rlog("a5kresync: engine NOT resolved -> nothing done"); result("FAIL", "engine not resolved"); return 0; }
#ifdef A5K_DEBUG
    { pthread_t t; if (pthread_create(&t, 0, dbgThread, 0) == 0) pthread_detach(t); }
#endif
    // Injected before the guard: wait for the settings reload, and for a test hold to be released.
    for (int waited = 0; access(a5kinproc::RESYNC_RELOAD_MARKER, F_OK) != 0 || access(HOLD_PATH, F_OK) == 0; ) {
        const int now = access(a5kinproc::RESYNC_RELOAD_MARKER, F_OK) != 0 ? 1 : 2;
        if (now != waited) {
            waited = now;
            const char *why = now == 1 ? "waiting for the settings reload" : "held by the launcher (A5K_FAULT=resync)";
            rlog("a5kresync: %s", why);
            stateLine("WAIT", why);
        }
        struct timespec t = { 0, 300000000L }; nanosleep(&t, 0);
    }
    char why[160] = "";
    int r = a5kinproc::resyncWatch(&g_eng, rlog, why, sizeof why, 10, true);
    if (r < 0) { rlog("a5kresync: no settings reload recorded in this boot (no %s) -> nothing to do", a5kinproc::RESYNC_RELOAD_MARKER);
                 result("FAIL", "no settings reload recorded (bkreload.done absent)"); return 0; }
    const char *tag = r == a5kinproc::RESYNC_OK ? "OK" : "FAIL";
    rlog("a5kresync: %s: %s", tag, why);
    result(tag, why);
    if (r == a5kinproc::RESYNC_OK) a5kinproc::restorePowerSaveTimer(&g_eng, rlog);
    return 0;
}

__attribute__((constructor))
void a5kresync_ctor() {
    if (!isImElf()) return;
    mkdir("/android/a5k", 0777);
    unlink(RES_PATH);
    installResidentStartGate();
    pthread_t t;
    pthread_attr_t a; pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &a, worker, 0) != 0) result("FAIL", "pthread_create failed");
    pthread_attr_destroy(&a);
}

}  // namespace
