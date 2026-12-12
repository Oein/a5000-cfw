// Engine resync after the emuNAND settings reload. See resync.h and docs/RE/settings/0005.
//
// Call chain reused (viewUnified2, all Thumb, re/ida/viewUnified2.so.c):
//   CmnViewBigModelUtil::getInstance()                      @0x1714A0  (function-static singleton)
//   CmnViewBigModelUtil::setInitForRec(this, view, mode, notify, mrload)  @0x177318
//     mode   0 -> getRecViewFromDial() = Bkup_Read(0x10708BF) (the stored current mode; the mode
//               itself is not changed)
//     notify 1 -> skip the "already initialised" check on Bkup 0x10708B9 and, at the end, store
//               0x10708B9 = 2 (the value the stock mode selector leaves there)
//     mrload 2 -> what the stock rec re-entry call passes (sub_150160); used only for MR views
//   It reads the per-mode and common properties from the store and sends them to the models
//   with requestModelExecute("model/CAMERA" | "model/STILL_REC" | ..., 0xF01 = set-init).
//   The models re-read; nothing of the models' old state is written back (measured, 0005 §5).
//
// The view argument must be a live ViewBaseProduct: it is used for ViewBase::requestModelExecute
// (view+124 utility manager, View::requestApplicationExecute -> view manager event queue). We take
// the one the stock CmnViewProcessDataMgr holds (the view every stock Element setValue uses, the
// path our UI's setting writes already go through) and accept it only if it is in the live view
// stack of the view manager (libObj dword_EEDDD8); otherwise the top valid stack view whose vtable
// lies in viewUnified2.
#include "resync.h"
#include "engine.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

namespace a5kinproc {

const char *const RESYNC_RELOAD_MARKER = "/android/a5k/bkreload.done";
const char *const RESYNC_DONE_MARKER   = "/android/a5k/resync.done";

namespace {

// viewUnified2.so
const unsigned long OFF_BMU_getInstance   = 0x1714A0;
const unsigned long OFF_BMU_setInitForRec = 0x177318;
const unsigned long OFF_BMU_object        = 0x484218;            // the singleton (.bss, unk_484218)
const unsigned long OFF_CVPDM_view        = OFF_CVPDM_obj + 4;   // CmnViewProcessDataMgr+4 = ViewBaseProduct*
// libObj.so
const unsigned long OFF_Bkup_Read_R       = 0x345A5A;            // BackupManager::Bkup_Read(id, buf) -> 0 ok
const unsigned long OFF_g_viewManager     = 0xEEDDD8;            // dword_EEDDD8: ViewManager* (count at +0, stack at +36)
// getCurrentFuncEventMode (top view's mode code) of the shooting screen, as measured in the
// emulator: 3 and 6 (earlier Track B sessions), 8 (SCN-mode card, settings/0005). Playback is 21
// and the stock menu 23. A rec set-init is only right in the shooting screen, so this is an
// allow-list: any other screen (playback, menus, dialogs, unknown) is NOT_NOW.
inline bool funcModeIsShooting(int m) { return m == 3 || m == 6 || m == 8; }
const unsigned      BK_INIT_STATE         = 0x10708B9;           // set-init state marker (written by setInitForRec)
const unsigned      BK_DIAL_MODE          = 0x10708BF;           // stored current mode (read by setInitForRec)
const unsigned      BK_EXPOSURE_MODE      = 0x1070009;

void nolog(const char *, ...) {}

void msleep(int ms) { struct timespec t = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&t, 0); }

int bkRead1(Engine *eng, unsigned id) {
    typedef int (*rd)(unsigned, void *);
    unsigned char buf[64];                          // all ids read here are 1-byte 0x107 props
    memset(buf, 0, sizeof buf);
    int r = ((rd)((eng->libObj() + OFF_Bkup_Read_R) | 1))(id, buf);
    return r == 0 ? buf[0] : -1;
}

// address inside a mapping of a shared object (vtable sanity check)
bool inSharedObject(unsigned long a) {
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return false;
    static char buf[1 << 20];
    int off = 0, r;
    while (off < (int)sizeof buf - 1 && (r = read(fd, buf + off, sizeof buf - 1 - off)) > 0) off += r;
    close(fd);
    if (off <= 0) return false;
    buf[off] = 0;
    for (char *p = buf; p; ) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        char *d = strchr(p, '-');
        unsigned long s = strtoul(p, 0, 16), e = d ? strtoul(d + 1, 0, 16) : 0;
        if (a >= s && a < e) return strstr(p, ".so") != 0;
        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

// Pick the view for setInitForRec (see header comment). 0 = none acceptable.
void *pickView(Engine *eng, ResyncLog log) {
    unsigned long vu = eng->vu(), lo = eng->libObj();
    if (!eng->cvpdmConstructed()) { log("resync: CmnViewProcessDataMgr not constructed"); return 0; }
    void *cv = *(void **)(vu + OFF_CVPDM_view);
    unsigned long *vm = *(unsigned long **)(lo + OFF_g_viewManager);
    if (!vm) { log("resync: no view manager"); return 0; }
    int n = (int)vm[0];
    unsigned long arr = vm[9];
    if (n <= 0 || n > 64 || !arr) { log("resync: view stack implausible (n=%d arr=0x%lx)", n, arr); return 0; }
    void *top = 0;
    bool cvLive = false;
    for (int i = n - 1; i >= 0; i--) {
        void *v = *(void **)(arr + 16 * i + 4);
        if (!v) continue;
        unsigned long vt = *(unsigned long *)v;
        log("resync: view stack[%d] = %p vtable 0x%lx%s", i, v, vt, eng->inVu(vt) ? " (viewUnified2)" : "");
        if (v == cv) cvLive = true;
        if (!top && eng->inVu(vt)) top = v;
    }
    if (cv && cvLive && inSharedObject(*(unsigned long *)cv)) {
        log("resync: using the CmnViewProcessDataMgr view %p (live in the view stack)", cv);
        return cv;
    }
    if (top) {
        log("resync: CmnViewProcessDataMgr view %p not in the stack -> top viewUnified2 view %p", cv, top);
        return top;
    }
    log("resync: no live view (cvpdm view %p)", cv);
    return 0;
}

void say(char *why, int n, const char *fmt, ...) {
    if (!why || n <= 0) return;
    va_list ap; va_start(ap, fmt); vsnprintf(why, n, fmt, ap); va_end(ap);
}

void touch(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    if (text) { ssize_t w = write(fd, text, strlen(text)); (void)w; }
    close(fd);
}

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // one resync at a time per process

}  // namespace

bool resyncPending() {
    return access(RESYNC_RELOAD_MARKER, F_OK) == 0 && access(RESYNC_DONE_MARKER, F_OK) != 0;
}

int engineResync(Engine *eng, ResyncLog log, char *why, int whyLen) {
    if (!log) log = nolog;
    if (!eng || !eng->ok()) { say(why, whyLen, "engine unresolved"); return RESYNC_FAIL; }
    if (!eng->viewIsNative()) { say(why, whyLen, "Android app in front"); return RESYNC_NOT_NOW; }
    int fm = eng->currentFuncEventMode();
    if (!funcModeIsShooting(fm)) { say(why, whyLen, "not in the shooting screen (funcMode %d)", fm); return RESYNC_NOT_NOW; }

    pthread_mutex_lock(&g_mu);
    void *view = pickView(eng, log);
    if (!view) { pthread_mutex_unlock(&g_mu); say(why, whyLen, "no live view"); return RESYNC_FAIL; }

    int st0 = bkRead1(eng, BK_INIT_STATE), dial = bkRead1(eng, BK_DIAL_MODE), em = bkRead1(eng, BK_EXPOSURE_MODE);
    int g1 = -1, g2 = -1, g0 = -1;
    eng->cvpdmGroupRead(1, &g1); eng->cvpdmGroupRead(2, &g2); eng->cvpdmGroupRead(0, &g0);
    log("resync: before: store 08B9=%d 08BF(mode)=%d 0009=%d; engine aspect=%d quality=%d size=%d",
        st0, dial, em, g1, g2, g0);

    typedef void *(*get_fn)(void *);
    typedef int   (*init_fn)(void *, void *, int, int, int);
    void *bmu = ((get_fn)((eng->vu() + OFF_BMU_getInstance) | 1))(0);
    if ((unsigned long)bmu != eng->vu() + OFF_BMU_object) {
        pthread_mutex_unlock(&g_mu); say(why, whyLen, "CmnViewBigModelUtil instance %p implausible", bmu); return RESYNC_FAIL;
    }
    // notify 0 marker check is skipped by notify=1; this rewrites 0x10708B9 to 2 (stock selector value).
    int r = ((init_fn)((eng->vu() + OFF_BMU_setInitForRec) | 1))(bmu, view, 0, 1, 2);
    int st1 = bkRead1(eng, BK_INIT_STATE);
    log("resync: setInitForRec(view %p, mode 0 = stored %d, notify 1, mrload 2) -> %d; 08B9 %d -> %d",
        view, dial, r, st0, st1);

    // The models apply asynchronously; log the engine read-back once it settles (diagnostic only).
    int a1 = g1, a2 = g2, a0 = g0;
    for (int i = 0; i < 30; i++) {
        msleep(100);
        eng->cvpdmGroupRead(1, &a1); eng->cvpdmGroupRead(2, &a2); eng->cvpdmGroupRead(0, &a0);
        if (i >= 10 && (a1 != g1 || a2 != g2 || a0 != g0)) break;
    }
    log("resync: after: engine aspect=%d quality=%d size=%d; store 0009=%d 08BF=%d",
        a1, a2, a0, bkRead1(eng, BK_EXPOSURE_MODE), bkRead1(eng, BK_DIAL_MODE));
    pthread_mutex_unlock(&g_mu);

    if (r != 1 || st1 != 2) {
        say(why, whyLen, "setInitForRec returned %d, 08B9=%d (did not run to its end)", r, st1);
        return RESYNC_FAIL;
    }
    char t[96];
    snprintf(t, sizeof t, "mode %d aspect %d quality %d size %d\n", dial, a1, a2, a0);
    touch(RESYNC_DONE_MARKER, t);
    say(why, whyLen, "re-initialised mode %d from the store", dial);
    return RESYNC_OK;
}

int resyncIfReloaded(Engine *eng, ResyncLog log, int waitSec) {
    if (!log) log = nolog;
    if (!resyncPending()) return -1;
    char why[128] = "";
    int r = RESYNC_FAIL;
    for (int t = 0; t <= waitSec * 2; t++) {
        r = engineResync(eng, log, why, sizeof why);
        if (r != RESYNC_NOT_NOW) break;
        if (t == 0) log("resync: pending, waiting: %s", why);
        msleep(500);
    }
    log("resync: %s: %s", r == RESYNC_OK ? "OK" : r == RESYNC_NOT_NOW ? "NOT NOW" : "FAILED", why);
    return r;
}

}  // namespace a5kinproc
