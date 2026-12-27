// Engine resync after the emuNAND settings reload. See resync.h and docs/RE/settings/0005, 0006.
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
//
// Thread: the call runs on the caller's thread (our worker), not the stock view thread. Why that is
// acceptable is argued in settings/0006 §7 (what the call touches) and stress-tested there.
#include "resync.h"
#include "engine.h"
#include "browser_settle.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <stdlib.h>

namespace a5kinproc {

const char *const RESYNC_RELOAD_MARKER = "/android/a5k/bkreload.done";
const char *const RESYNC_DONE_MARKER   = "/android/a5k/resync.done";
const char *const RESYNC_STATE_FILE    = "/android/a5k/resync.state";

namespace {

const char *const RESYNC_LOCK = "/android/a5k/resync.lock";   // shared by a5kresync.so and a5kinproc.so

// viewUnified2.so
const unsigned long OFF_BMU_getInstance   = 0x1714A0;
const unsigned long OFF_BMU_setInitForRec = 0x177318;
const unsigned long OFF_BMU_object        = 0x484218;            // the singleton (.bss, unk_484218)
const unsigned long OFF_CVPDM_view        = OFF_CVPDM_obj + 4;   // CmnViewProcessDataMgr+4 = ViewBaseProduct*
// libObj.so
const unsigned long OFF_Bkup_Read_R       = 0x345A5A;            // BackupManager::Bkup_Read(id, buf) -> 0 ok
const unsigned long OFF_clockGetDate      = 0x404FD8;            // M_CLOCK osal_get_date(date, zone)
const unsigned long OFF_clockSetDate      = 0x4050C4;            // M_CLOCK osal_set_date(date, zone)
const unsigned long OFF_g_viewManager     = 0xEEDDD8;            // dword_EEDDD8: ViewManager* (count at +0, stack at +36)
// libObj AppSystem main loop = the view thread (sub_702E3C): every view event, the models' set-init
// (requestModelExecute is queued and run there) and the timers run on it (settings/0006 §7).
const unsigned long OFF_g_timerManager    = 0xF13D90;            // .bss `timerManager` (TimerManager*, set in sub_70A1EC)
const unsigned long OFF_timer_insert      = 0x703BB2;            // sub_703BB2(list = tm+4, timespec*, cb, arg) -> calloc'd record
const unsigned long OFF_timer_unlink_free = 0x703A06;            // sub_703A06(list, rec): unlink + free (TimerManager::remove's body)
const unsigned long OFF_g_wakePipeFd      = 0xF13B00;            // dword_F13B00: write end of the loop's wake pipe (sub_702A78)
const unsigned      BK_INIT_STATE         = 0x10708B9;           // set-init state marker (written by setInitForRec)
const unsigned      BK_DIAL_MODE          = 0x10708BF;           // stored current mode (read by setInitForRec)
const unsigned      BK_EXPOSURE_MODE      = 0x1070009;

// Store watch-list: the 0x107 properties that the engine caches and stores back as part of a
// group (settings/0004 §3 footprint, 0005 §3). Read-only (Bkup_Read). A change of one of these
// between the start of the watch and the resync means something stored while the engine was stale.
struct Watch { unsigned id; unsigned char len; const char *name; };
const Watch kWatch[] = {
    { 0x1070012, 1, "aspect" },        { 0x1070013, 1, "file type" },   { 0x1070014, 1, "JPEG grade" },
    { 0x1070015, 1, "image size" },    { 0x1070AA9, 1, "file type#2" }, { 0x1070AAA, 1, "JPEG grade#2" },
    { 0x10706DB, 1, "grid line" },     { 0x1070150, 1, "colour space" },{ 0x1070052, 1, "red-eye" },
    { 0x1070103, 1, "drive" },         { 0x10700B8, 1, "exp. comp." },  { 0x1070104, 1, "DRO/HDR" },
    { 0x1070002, 1, "focus area" },    { 0x1070058, 1, "metering" },    { 0x1070152, 1, "flash comp." },
    { 0x1070091, 4, "LCD auto" },      { 0x10706C8, 4, "LCD sunny" },   { 0x1070144, 4, "wind noise" },
    { 0x10708BF, 1, "mode (dial)" },   { 0x1070009, 1, "exposure mode" },
};
const int kWatchN = sizeof kWatch / sizeof kWatch[0];

void nolog(const char *, ...) {}
bool resyncFuncModeAllowedC(int m);   // = resyncFuncModeAllowed (defined below the anonymous namespace)

void msleep(int ms) { struct timespec t = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&t, 0); }

unsigned long monoMs() {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long)ts.tv_sec * 1000UL + (unsigned long)(ts.tv_nsec / 1000000);
}

bool bkReadN(Engine *eng, unsigned id, unsigned char out[4]) {
    typedef int (*rd)(unsigned, void *);
    unsigned char buf[64];                          // watched and clock properties read here are 1..4 bytes
    memset(buf, 0, sizeof buf);
    int r = ((rd)((eng->libObj() + OFF_Bkup_Read_R) | 1))(id, buf);
    if (r != 0) return false;
    memcpy(out, buf, 4);
    return true;
}

int bkRead1(Engine *eng, unsigned id) {
    unsigned char b[4];
    return bkReadN(eng, id, b) ? b[0] : -1;
}

// address inside a mapping of a shared object (vtable sanity check)
bool inSharedObject(unsigned long a) {
    int fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return false;
    static char buf[1 << 20];
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;   // the buffer is shared by threads
    pthread_mutex_lock(&mu);
    int off = 0, r;
    while (off < (int)sizeof buf - 1 && (r = read(fd, buf + off, sizeof buf - 1 - off)) > 0) off += r;
    close(fd);
    bool hit = false;
    if (off > 0) {
        buf[off] = 0;
        for (char *p = buf; p; ) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = 0;
            char *d = strchr(p, '-');
            unsigned long s = strtoul(p, 0, 16), e = d ? strtoul(d + 1, 0, 16) : 0;
            if (a >= s && a < e) { hit = strstr(p, ".so") != 0; break; }
            if (!nl) break;
            p = nl + 1;
        }
    }
    pthread_mutex_unlock(&mu);
    return hit;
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

// Process-wide (cross-library) exclusion: a5kresync.so and a5kinproc.so are separate objects with
// separate statics, so a pthread mutex would not exclude the other one. flock on a tmpfs file does
// (the lock belongs to the open file description; each call opens its own). Waits up to ~6 s.
int lockAcquire(void (*waiting)() = 0) {
    int fd = open(RESYNC_LOCK, O_RDWR | O_CREAT, 0644);
    if (fd < 0) return -1;
    for (int i = 0; i < 60; i++) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
        if (errno != EWOULDBLOCK && errno != EINTR) break;
        msleep(100);
        if (waiting) waiting();
    }
    close(fd);
    return -1;
}
void lockRelease(int fd) { if (fd >= 0) { flock(fd, LOCK_UN); close(fd); } }

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // threads of this library (debug channel, UI, watcher)

// ---- run the set-init on the view thread (settings/0006 §7) --------------------------------------
// The stock callers of setInitForRec are the shooting views' own handlers, i.e. the AppSystem main
// loop. We hand the call to that thread through the stock TimerManager: a record due "now" is
// inserted into its list under its mutex and the loop is woken through its pipe; the loop fires due
// records at the top of every iteration (sub_70A2DA -> sub_703D0C: unlink, then cb(rec, &rec->ts,
// arg), mutex held, record not freed by the loop). TimerManager::add itself is not used: it decides
// "same thread" by getpid(), which every NPTL thread shares, so from our thread it would skip the
// lock while the loop fires timers and would not wake the loop.
struct Marshal {
    Engine *eng;
    volatile int state;          // 0 queued, 1 running on the view thread, 2 done
    int result;                  // RESYNC_*
    int ret, fm, st0, st1, dial, em, viewN;
    void *view;
    long tid;
    unsigned long tQueued, tRan;
    pthread_mutex_t mu;
    pthread_cond_t cv;
};
volatile long g_viewTid = 0;     // the AppSystem loop's thread id, learnt from the first callback
Marshal g_m = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER };

void onViewThreadBody(Marshal *m) {                              // runs on the AppSystem main loop
    Engine *eng = m->eng;
    m->state = 1;
    m->tRan = monoMs();
    m->tid = (long)syscall(SYS_gettid);
    g_viewTid = m->tid;
    m->fm = eng->currentFuncEventMode();
    m->result = RESYNC_FAIL; m->ret = -1; m->view = 0;
    if (!resyncFuncModeAllowedC(m->fm)) {
        m->result = RESYNC_NOT_NOW;          // the screen changed between the queueing and now
    } else {
        void *view = pickView(eng, nolog);   // on this thread the view cannot be closed under us
        m->view = view;
        if (view) {
            typedef void *(*get_fn)(void *);
            typedef int   (*init_fn)(void *, void *, int, int, int);
            void *bmu = ((get_fn)((eng->vu() + OFF_BMU_getInstance) | 1))(0);
            if ((unsigned long)bmu == eng->vu() + OFF_BMU_object) {
                m->st0 = bkRead1(eng, BK_INIT_STATE); m->dial = bkRead1(eng, BK_DIAL_MODE); m->em = bkRead1(eng, BK_EXPOSURE_MODE);
                // mode 0 = stored mode; notify 1 skips the 0x10708B9 state check and stores 2 at the end
                m->ret = ((init_fn)((eng->vu() + OFF_BMU_setInitForRec) | 1))(bmu, view, 0, 1, 2);
                m->st1 = bkRead1(eng, BK_INIT_STATE);
                m->result = (m->ret == 1 && m->st1 == 2) ? RESYNC_OK : RESYNC_FAIL;
            } else m->ret = -2;
        }
    }
}

void onViewThread(void *rec, struct timespec *, void *arg) {    // TimerManager callback (view thread, timer mutex held)
    Marshal *m = (Marshal *)arg;
    onViewThreadBody(m);
    free(rec);                               // the loop unlinked it before calling us and never touches it again
    pthread_mutex_lock(&m->mu);
    m->state = 2;
    pthread_cond_signal(&m->cv);
    pthread_mutex_unlock(&m->mu);
}

// Queue onViewThread and wait for it. Returns RESYNC_* ; `why` gets the reason on failure.
int runOnViewThread(Engine *eng, ResyncLog log, char *why, int whyLen) {
    unsigned long lo = eng->libObj();
    void *tm = *(void **)(lo + OFF_g_timerManager);
    if (!tm || *(int *)((char *)tm + 36) != (int)getpid()) {
        say(why, whyLen, "stock TimerManager not found (timerManager %p)", tm); return RESYNC_FAIL;
    }
    int wfd = *(int *)(lo + OFF_g_wakePipeFd);
    pthread_mutex_t *tmu = (pthread_mutex_t *)((char *)tm + 8);
    typedef void *(*ins_fn)(void *, struct timespec *, void (*)(void *, struct timespec *, void *), void *);
    typedef void  (*rm_fn)(void *, void *);
    Marshal *m = &g_m;
    if (g_viewTid && (long)syscall(SYS_gettid) == g_viewTid) {   // already on the view thread: run inline
        m->eng = eng; m->tQueued = monoMs();
        onViewThreadBody(m);
        m->state = 2;
        log("resync: ran inline (caller is the view thread, tid %ld): funcMode %d, view %p, setInitForRec -> %d; 08B9 %d -> %d",
            m->tid, m->fm, m->view, m->ret, m->st0, m->st1);
        if (m->result == RESYNC_NOT_NOW) say(why, whyLen, "not in the shooting screen (funcMode %d)", m->fm);
        else if (m->result == RESYNC_FAIL) say(why, whyLen, "set-init on the view thread failed (ret %d)", m->ret);
        return m->result;
    }
    if (m->state == 1) {                           // an earlier call gave up waiting; its callback still runs
        say(why, whyLen, "an earlier set-init is still running on the view thread"); return RESYNC_FAIL;
    }
    m->eng = eng; m->state = 0; m->result = RESYNC_FAIL; m->tQueued = monoMs();
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);     // the loop's own clock (timeGetNow)
    pthread_mutex_lock(tmu);
    void *rec = ((ins_fn)((lo + OFF_timer_insert) | 1))((char *)tm + 4, &now, onViewThread, m);
    pthread_mutex_unlock(tmu);
    if (!rec) { say(why, whyLen, "timer record not queued"); return RESYNC_FAIL; }
    if (wfd > 0) { ssize_t w = write(wfd, "x", 1); (void)w; }    // = sub_702A78 without its exit() on error
    // wait for the view thread; on a timeout take the record back if it has not started
    pthread_mutex_lock(&m->mu);
    for (int waited = 0; m->state != 2; ) {
        struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl); dl.tv_sec += 1;
        pthread_cond_timedwait(&m->cv, &m->mu, &dl);
        if (m->state == 2) break;
        if (++waited == 10 && m->state == 0) {
            pthread_mutex_unlock(&m->mu);
            pthread_mutex_lock(tmu);               // the loop holds this while it fires: no half state
            bool cancelled = (m->state == 0);
            if (cancelled) ((rm_fn)((lo + OFF_timer_unlink_free) | 1))((char *)tm + 4, rec);
            pthread_mutex_unlock(tmu);
            pthread_mutex_lock(&m->mu);
            if (cancelled) {
                pthread_mutex_unlock(&m->mu);
                say(why, whyLen, "the view thread did not run the queued resync within 10 s (cancelled)");
                return RESYNC_NOT_NOW;
            }
        }
        if (waited >= 120) {                       // started but not finished after 2 min: give up waiting
            pthread_mutex_unlock(&m->mu);
            say(why, whyLen, "resync started on the view thread but did not finish within 120 s");
            return RESYNC_FAIL;
        }
    }
    pthread_mutex_unlock(&m->mu);
    log("resync: ran on the view thread (tid %ld, %lu ms after queueing): funcMode %d, view %p, setInitForRec(mode 0 = stored %d, notify 1, mrload 2) -> %d; 08B9 %d -> %d",
        m->tid, m->tRan - m->tQueued, m->fm, m->view, m->dial, m->ret, m->st0, m->st1);
    if (m->result == RESYNC_NOT_NOW) say(why, whyLen, "not in the shooting screen on the view thread (funcMode %d)", m->fm);
    else if (m->result == RESYNC_FAIL) {
        if (!m->view) say(why, whyLen, "no live view");
        else if (m->ret == -2) say(why, whyLen, "CmnViewBigModelUtil instance implausible");
        else say(why, whyLen, "setInitForRec returned %d, 08B9=%d (did not run to its end)", m->ret, m->st1);
    }
    return m->result;
}

void writeState(const char *tag, const char *why) {
    char b[220];
    snprintf(b, sizeof b, "%s %s\n", tag, why ? why : "");
    touch(RESYNC_STATE_FILE, b);
}

// ---- generic: one call on the view thread (menu/0012 s3.8) ------------------------------------------
// Same TimerManager hand-over as runOnViewThread, for any short stock call. The stock menu runs an item's
// execProc on this thread; the Wi-Fi items (Send to Computer, View on TV) called from our own thread
// started their screen but hung for good at "checking the image database file".
enum FnState { FN_IDLE, FN_QUEUED, FN_RUNNING, FN_CANCELLED, FN_DONE };
struct FnMarshal {
    int (*fn)(void *);
    void *arg;
    FnState state;               // protected by mu
    bool waiting;
    int ret;
    pthread_mutex_t mu;
    pthread_cond_t cv;
};
FnMarshal g_fnm = { 0, 0, FN_IDLE, false, 0, PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER };

void clearFnMarshal(FnMarshal &m) {
    free(m.arg);
    m.arg = 0;
    m.waiting = false;
    m.state = FN_IDLE;
}

void onViewThreadFn(void *rec, struct timespec *, void *arg) {   // TimerManager callback (view thread)
    FnMarshal *m = (FnMarshal *)arg;
    pthread_mutex_lock(&m->mu);
    if (m->state == FN_CANCELLED) {
        clearFnMarshal(*m);
        pthread_mutex_unlock(&m->mu);
        free(rec);
        return;
    }
    m->state = FN_RUNNING;
    pthread_cond_signal(&m->cv);
    pthread_mutex_unlock(&m->mu);
    g_viewTid = (long)syscall(SYS_gettid);
    const int result = m->fn(m->arg);
    free(rec);
    pthread_mutex_lock(&m->mu);
    if (m->waiting) {
        m->ret = result;
        m->state = FN_DONE;
        pthread_cond_signal(&m->cv);
    } else clearFnMarshal(*m);
    pthread_mutex_unlock(&m->mu);
}

}  // namespace

static void noLog(const char *, ...) {}
void *liveStockView(Engine *eng, ResyncLog log) { return pickView(eng, log ? log : noLog); }

int callOnViewThread(Engine *eng, int (*fn)(void *), void *arg, size_t size, int *ret) {
    unsigned long lo = eng ? eng->libObj() : 0;
    if (!lo) return VT_NOT_RUN;
    if (g_viewTid && (long)syscall(SYS_gettid) == g_viewTid) { *ret = fn(arg); return VT_RAN; }
    void *tm = *(void **)(lo + OFF_g_timerManager);
    if (!tm || *(int *)((char *)tm + 36) != (int)getpid()) return VT_NOT_RUN;
    int wfd = *(int *)(lo + OFF_g_wakePipeFd);
    pthread_mutex_t *tmu = (pthread_mutex_t *)((char *)tm + 8);
    typedef void *(*ins_fn)(void *, struct timespec *, void (*)(void *, struct timespec *, void *), void *);
    FnMarshal *m = &g_fnm;
    if (pthread_mutex_trylock(&g_mu) != 0) return VT_BUSY;
    pthread_mutex_lock(&m->mu);
    if (m->state != FN_IDLE) {
        pthread_mutex_unlock(&m->mu);
        pthread_mutex_unlock(&g_mu);
        return VT_BUSY;
    }
    void *copy = malloc(size);
    if (!copy) {
        pthread_mutex_unlock(&m->mu);
        pthread_mutex_unlock(&g_mu);
        return VT_BUSY;
    }
    memcpy(copy, arg, size);
    m->fn = fn;
    m->arg = copy;
    m->waiting = true;
    m->state = FN_QUEUED;
    pthread_mutex_unlock(&m->mu);
    struct timespec queueDeadline, finishDeadline;
    clock_gettime(CLOCK_REALTIME, &queueDeadline);
    finishDeadline = queueDeadline;
    queueDeadline.tv_sec += 5;
    finishDeadline.tv_sec += 30;
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    const bool locked = pthread_mutex_timedlock(tmu, &queueDeadline) == 0;
    void *rec = 0;
    if (locked) {
        rec = ((ins_fn)((lo + OFF_timer_insert) | 1))((char *)tm + 4, &now, onViewThreadFn, m);
        pthread_mutex_unlock(tmu);
    }
    if (!rec) {
        pthread_mutex_lock(&m->mu);
        clearFnMarshal(*m);
        pthread_mutex_unlock(&m->mu);
        pthread_mutex_unlock(&g_mu);
        return locked ? VT_NOT_RUN : VT_BUSY;
    }
    if (wfd > 0) { ssize_t w = write(wfd, "x", 1); (void)w; }
    pthread_mutex_lock(&m->mu);
    while (m->state == FN_QUEUED &&
           pthread_cond_timedwait(&m->cv, &m->mu, &queueDeadline) == 0) {}
    while (m->state == FN_RUNNING &&
           pthread_cond_timedwait(&m->cv, &m->mu, &finishDeadline) == 0) {}
    m->waiting = false;
    int res;
    if (m->state == FN_DONE) {
        memcpy(arg, m->arg, size);
        *ret = m->ret;
        clearFnMarshal(*m);
        res = VT_RAN;
    } else if (m->state == FN_RUNNING) {
        res = VT_IN_PROGRESS;
    } else {
        m->state = FN_CANCELLED;   // the timer will release its record without running fn
        res = VT_BUSY;
    }
    pthread_mutex_unlock(&m->mu);
    pthread_mutex_unlock(&g_mu);
    return res;
}

// getCurrentFuncEventMode codes of a shooting screen (settings/0006 s5). A rec set-init is only right
// in a shooting screen, so this is an allow-list; any other screen (playback 21/22/2, the stock menu,
// Fn, mode selector and dialogs 23, focus magnifier 24, unknown) is NOT_NOW.
//   measured in the emulator: P 3, A 4, S 5, M 6, iAuto / iAuto+ 7, scenes 8, movie (P) 14;
//   static only (the views that call setInitForRec themselves): sweep panorama 12, movie A/S/M and
//   other movie variants 15/16/17/20.
bool resyncFuncModeAllowed(int m) {
    switch (m) {
        case 3: case 4: case 5: case 6: case 7: case 8:      // still shooting screens [M]
        case 14:                                            // movie [M]
        case 12: case 15: case 16: case 17: case 20:        // panorama, movie variants [C]
            return true;
        default: return false;
    }
}
namespace { bool resyncFuncModeAllowedC(int m) { return resyncFuncModeAllowed(m); } }

// ---- the stock menu's playback-model preparation (docs/RE/menu/0013) ---------------------------------
// The stock playback menu items' Elements (Delete, Image Index, Slide Show, Rotate, Enlarge, Protect,
// Specify Printing) grey themselves unless the browser model @M010 (model/BROWSER) answers
// getModelInfo(6) with 0x403 == 0 (vu sub_22883C). In a boot that never opened the stock menu that model
// does not answer at all; ViewSettingMenu brings it up when it opens: its @M010 model-prepare handler
// (sub_150160, event 36) calls CmnViewBigModelUtil::setInitForPlay(view, <stored view mode>, Notify 1,
// true) -- requestModelExecute("model/BROWSER", 0xF01) -- and the camera goes back to rec through
// setInitForRec (the stock rec re-entry, the call the resync above makes). Measured (0013 s2): after
// these two calls the Elements answer exactly as after a stock menu open/close, and stay so.
// We make the same calls if the open menu finds the browser unavailable, including a model
// prepared before the first photo whose selection is still empty.
namespace {
const unsigned long OFF_BMU_setInitForPlay   = 0x174438;   // setInitForPlay(this, view, mode, Notify, bool)
const unsigned long OFF_VM_getFromBackup     = 0x198DEC;   // CmnViewViewMode::GetViewModeFromBackup(this, int*)
struct BpCall { Engine *eng; int step; int mode; int ret; int fm; void *view; };
int bpOnView(void *p) {
    BpCall *c = (BpCall *)p;
    Engine *eng = c->eng;
    c->fm = eng->currentFuncEventMode();
    if (c->step == 0 && stillCapturing(eng)) return -1;       // asked again later
    if (!resyncFuncModeAllowedC(c->fm)) return -1;             // only from a shooting screen, as the resync
    void *view = pickView(eng, nolog);
    c->view = view;
    if (!view) return -2;
    typedef void *(*get_fn)(void *);
    void *bmu = ((get_fn)((eng->vu() + OFF_BMU_getInstance) | 1))(0);
    if ((unsigned long)bmu != eng->vu() + OFF_BMU_object) return -3;
    if (c->step == 0) {
        int mode = c->mode >= 0 ? c->mode : stockPlaybackViewMode(eng);
        c->mode = mode;
        if (mode < 0 || mode > 9) return -4;                    // 10 = no stored view mode: leave it
        typedef int (*sip_fn)(void *, void *, int, int, int);
        return ((sip_fn)((eng->vu() + OFF_BMU_setInitForPlay) | 1))(bmu, view, mode, 1, 1);
    }
    typedef int (*init_fn)(void *, void *, int, int, int);
    return ((init_fn)((eng->vu() + OFF_BMU_setInitForRec) | 1))(bmu, view, 0, 1, 2);
}
int browserAnswer(Engine *eng) {                              // 0 = ready, 1 = nothing to show, -1 = no answer yet
    int v = -1;
    return eng->readModelParam("@M010", 6, 0x403, &v) ? v : -1;
}
bool browserReady(Engine *eng) { return browserAnswer(eng) == 0; }
}  // namespace

int stockPlaybackViewMode(Engine *eng) {
    if (!eng || !eng->ok()) return -1;
    unsigned dummy = 0;                                       // CmnViewViewMode has no state
    int mode = 10;
    typedef int (*GetMode)(void *, int *);
    ((GetMode)((eng->vu() + OFF_VM_getFromBackup) | 1))(&dummy, &mode);
    return mode;
}

bool stillCapturing(Engine *eng) {
    int v = 0;
    return (eng->readModelParam("model/STILL_REC", 3, 0x103, &v) && v > 0) ||
           (eng->currentFuncEventMode() == 12 && eng->readModelParam("model/STILL_REC_PANORAMA", 3, 0x103, &v) && v > 0);
}

volatile unsigned g_shutterPress, g_moviePress;   // press counters (input_createevent.cpp)

int browserPrepare(Engine *eng, ResyncLog log, int mode, void (*waiting)()) {
    if (!log) log = nolog;
    if (!eng || !eng->ok() || !eng->cvpdmConstructed()) return -1;
    if (mode < 0 && browserReady(eng)) return 0;
    int lk = lockAcquire(waiting);                               // never next to a resync
    if (lk < 0) { log("menu-prep: resync lock busy"); return -2; }
    BpCall c = { eng, 0, mode, 0, 0, 0 };
    BrowserSettle settle(!browserReady(eng));
    int r = -9, vr = callOnViewThread(eng, bpOnView, &c, sizeof c, &r);
    if (mode == 2 && vr == VT_NOT_RUN) {
        // A cold AVCHD handoff may need another prep after assigning the
        // first focus. A failed timer insertion leaves the call unscheduled.
        log("menu-prep: retrying unscheduled AVCHD setInitForPlay");
        msleep(100);
        vr = callOnViewThread(eng, bpOnView, &c, sizeof c, &r);
    }
    if (vr != VT_RAN || r != 1) {
        log("menu-prep: setInitForPlay not made (vt %d ret %d fm %d mode %d)", vr, r, c.fm, c.mode);
        lockRelease(lk);
        return (vr == VT_RAN && r == -1) || vr != VT_RAN ? -2 : -1;   // -2: not a shooting screen now / view thread busy
    }
    if (waiting) waiting();                                       // the view thread answered
    // Between the two calls the stock is initialised for playback. A shutter or MOVIE press ends the wait at
    // once. When MOVIE has moved the stock to its movie screen, that screen made its own rec init, and a second
    // one during the start left the engine in Movie standby after the recording (menu/0013 s1.4).
    const int fm0 = c.fm;
    const unsigned shutter = g_shutterPress, movie = g_moviePress;
    // Each round is one engine answer. `waiting` tells the caller's heartbeat that the thread is alive.
    int ms = 0;
    bool pressed = false, up = false;
    while (!(up = settle.step(browserAnswer(eng))) && ms < 4000 &&
           !(pressed = g_shutterPress != shutter || g_moviePress != movie)) {
        msleep(SETTLE_STEP_MS); ms += SETTLE_STEP_MS;
        if (waiting) waiting();
    }
    for (int w = 0; w < 1500 && g_moviePress != movie && eng->currentFuncEventMode() == fm0; w += 100) {
        msleep(100);
        if (waiting) waiting();
    }
    int r2 = 1, vr2 = VT_RAN;
    const bool moved = g_moviePress != movie && eng->currentFuncEventMode() != fm0;
    c.step = 1;
    if (!moved) { r2 = -9; vr2 = callOnViewThread(eng, bpOnView, &c, sizeof c, &r2); }
    else log("menu-prep: funcMode %d -> %d on a key, no rec init from us", fm0, eng->currentFuncEventMode());
    if (waiting) waiting();
    int st = bkRead1(eng, BK_INIT_STATE);
    lockRelease(lk);
    // The model can go down once more for the rec init. Wait for its answer, but not over a key.
    int ans = browserAnswer(eng), after = 0;
    for (; up && !moved && ans != 0 && after < 3000 && g_shutterPress == shutter && g_moviePress == movie; after += 100) {
        msleep(100);
        if (waiting) waiting();
        ans = browserAnswer(eng);
    }
    bool ok = ans == 0;
    log("menu-prep: setInitForPlay(mode %d) -> @M010 %s (%d) after %d ms%s + %d ms; setInitForRec vt %d ret %d, 0x10708B9 = %d",
        c.mode, ok ? "up" : "still down", ans, ms, pressed ? " (key)" : settle.sawDown ? "" : " (never down)", after, vr2, r2, st);
    return ok && vr2 == VT_RAN && r2 == 1 ? 1 : -1;
}

bool resyncPending() {
    return access(RESYNC_RELOAD_MARKER, F_OK) == 0 && access(RESYNC_DONE_MARKER, F_OK) != 0;
}

int resyncStateLine(Engine *eng, char *out, int n) {
    if (!eng || !eng->ok()) return snprintf(out, n, "engine not ready");
    int g0 = -1, g1 = -1, g2 = -1;
    eng->cvpdmGroupRead(0, &g0); eng->cvpdmGroupRead(1, &g1); eng->cvpdmGroupRead(2, &g2);
    return snprintf(out, n, "funcMode=%d native=%d allowed=%d store 08B9=%d 08BF=%d 0009=%d engine size=%d aspect=%d quality=%d pending=%d",
                    eng->currentFuncEventMode(), eng->viewIsNative() ? 1 : 0,
                    resyncFuncModeAllowed(eng->currentFuncEventMode()) ? 1 : 0,
                    bkRead1(eng, BK_INIT_STATE), bkRead1(eng, BK_DIAL_MODE), bkRead1(eng, BK_EXPOSURE_MODE),
                    g0, g1, g2, resyncPending() ? 1 : 0);
}

int engineResync(Engine *eng, ResyncLog log, char *why, int whyLen, unsigned flags) {
    if (!log) log = nolog;
    if (!eng || !eng->ok()) { say(why, whyLen, "engine unresolved"); return RESYNC_FAIL; }
    if (!(flags & RS_RERUN) && access(RESYNC_DONE_MARKER, F_OK) == 0) { say(why, whyLen, "already re-synced (resync.done)"); return RESYNC_OK; }
    if (!eng->viewIsNative()) { say(why, whyLen, "Android app in front"); return RESYNC_NOT_NOW; }
    int fm = eng->currentFuncEventMode();
    if (!resyncFuncModeAllowed(fm)) { say(why, whyLen, "not in the shooting screen (funcMode %d)", fm); return RESYNC_NOT_NOW; }

    pthread_mutex_lock(&g_mu);
    int lk = lockAcquire();
    if (lk < 0) { pthread_mutex_unlock(&g_mu); say(why, whyLen, "another resync is running (lock busy)"); return RESYNC_NOT_NOW; }
    // re-check under the lock: the other library may have finished while we waited
    if (!(flags & RS_RERUN) && access(RESYNC_DONE_MARKER, F_OK) == 0) {
        lockRelease(lk); pthread_mutex_unlock(&g_mu);
        say(why, whyLen, "already re-synced (resync.done)"); return RESYNC_OK;
    }
    fm = eng->currentFuncEventMode();                // the screen may have changed while we waited
    if (!resyncFuncModeAllowed(fm)) {
        lockRelease(lk); pthread_mutex_unlock(&g_mu);
        say(why, whyLen, "not in the shooting screen (funcMode %d)", fm); return RESYNC_NOT_NOW;
    }
    int st0 = bkRead1(eng, BK_INIT_STATE), dial = bkRead1(eng, BK_DIAL_MODE), em = bkRead1(eng, BK_EXPOSURE_MODE);
    int g1 = -1, g2 = -1, g0 = -1;
    eng->cvpdmGroupRead(1, &g1); eng->cvpdmGroupRead(2, &g2); eng->cvpdmGroupRead(0, &g0);
    log("resync: before: funcMode %d store 08B9=%d 08BF(mode)=%d 0009=%d; engine aspect=%d quality=%d size=%d",
        fm, st0, dial, em, g1, g2, g0);
    int res = runOnViewThread(eng, log, why, whyLen);
    if (res != RESYNC_OK) { lockRelease(lk); pthread_mutex_unlock(&g_mu); return res; }

    // The models apply asynchronously; log the engine read-back once it settles (diagnostic only).
    int a1 = g1, a2 = g2, a0 = g0;
    for (int i = 0; i < 30; i++) {
        msleep(100);
        eng->cvpdmGroupRead(1, &a1); eng->cvpdmGroupRead(2, &a2); eng->cvpdmGroupRead(0, &a0);
        if (i >= 10 && (a1 != g1 || a2 != g2 || a0 != g0)) break;
    }
    log("resync: after: engine aspect=%d quality=%d size=%d; store 0009=%d 08BF=%d funcMode %d",
        a1, a2, a0, bkRead1(eng, BK_EXPOSURE_MODE), bkRead1(eng, BK_DIAL_MODE), eng->currentFuncEventMode());

    char t[96];
    snprintf(t, sizeof t, "mode %d aspect %d quality %d size %d\n", dial, a1, a2, a0);
    touch(RESYNC_DONE_MARKER, t);                    // under the lock: the other library sees it next
    lockRelease(lk);
    pthread_mutex_unlock(&g_mu);
    say(why, whyLen, "re-initialised mode %d from the store", dial);
    return RESYNC_OK;
}

// ---- repair of a stale write-back in the still-format group (settings/0006 s4) --------------------
// Measured: while the engine is stale, a stock menu change of one of image size / aspect / quality
// stores the engine's (NAND boot) values of the other two over the card values (the stock Element
// writes the whole group). After the resync the engine equals the store, so the reverted siblings
// look like ordinary values. A group is repaired when its value after the resync equals the engine's
// stale value from the start of the watch AND differs from the card value: the stock menu shows the
// stale value, so a user choice always moves away from it -- a group that still has the stale value
// was not chosen by the user. The repair is the stock Element write (same path as our menu).
namespace {
int cardAspectRaw(const unsigned char *v) { return v[0] == 1 ? 0 : v[0] == 2 ? 1 : -1; }     // 0x1070012
int cardQualityRaw(const unsigned char *ft, const unsigned char *gr) {                       // 0x1070013/14
    if (ft[0] == 2) return 1;                      // RAW+JPEG
    if (ft[0] == 1) return 0;                      // RAW
    if (ft[0] == 0) return gr[0] == 1 ? 3 : gr[0] == 0 ? 4 : -1;   // JPEG Fine / Standard
    return -1;
}
int sizeClass(int raw) { return (raw >= 21 && raw <= 26) ? (raw - 21) % 3 : -1; }           // L0 M1 S2
int sizeRaw(int aspectRaw, int cls) { return cls < 0 ? -1 : aspectRaw == 0 ? 21 + cls : aspectRaw == 1 ? 24 + cls : -1; }

int writeChecked(Engine *eng, int g, int v) {
    if (!eng->cvpdmGroupWrite(g, v)) return -1;
    int rb = -1;
    for (int i = 0; i < 30; i++) { msleep(100); if (eng->cvpdmGroupRead(g, &rb) && rb == v) break; }
    return rb;
}

// snap: watch snapshot (kWatch order: aspect, file type, JPEG grade, image size first);
// st0/st1/st2: engine group 0/1/2 at the start of the watch (stale). Returns the number repaired.
int repairStillFormat(Engine *eng, ResyncLog log, unsigned char snap[][4], const bool *have, int st0, int st1, int st2) {
    if (!have[0] || !have[1] || !have[2] || !have[3]) return 0;
    int cA = cardAspectRaw(snap[0]), cQ = cardQualityRaw(snap[1], snap[2]), cS = (int)snap[3][0];
    int n = 0, a = -1, q = -1, z = -1;
    eng->cvpdmGroupRead(1, &a); eng->cvpdmGroupRead(2, &q); eng->cvpdmGroupRead(0, &z);
    if (cA >= 0 && a >= 0 && a != cA && a == st1) {
        int rb = writeChecked(eng, 1, cA);
        log("resync: REPAIR aspect: %d is the stale engine value (card %d) -> stock write %d, read-back %d", a, cA, cA, rb);
        n++; a = rb;
    }
    if (cQ >= 0 && q >= 0 && q != cQ && q == st2) {
        int rb = writeChecked(eng, 2, cQ);
        log("resync: REPAIR quality: %d is the stale engine value (card %d) -> stock write %d, read-back %d", q, cQ, cQ, rb);
        n++;
    }
    eng->cvpdmGroupRead(0, &z);
    if (cS <= 2 && z >= 0 && sizeClass(z) != cS && sizeClass(z) == sizeClass(st0)) {
        int want = sizeRaw(a, cS);
        int rb = want < 0 ? -1 : writeChecked(eng, 0, want);
        log("resync: REPAIR image size: class %d is the stale engine value (card class %d) -> stock write %d, read-back %d",
            sizeClass(z), cS, want, rb);
        n++;
    }
    return n;
}
// ---- settings whose stock model caches the store only at boot (menu/0013 s7, s9) ------------------
// setInitForRec re-initialises the shooting models, not every model that read its property at boot.
// Measured (emulator, guarded card sessions, sweep of every wired value row, menu/0013 s9): after the
// reload the store holds the card value while these stock Elements still answer the NAND boot value:
// Folder Name, File Number (file model: libObj sub_4640EC reads 0x01070020/21 only in its init),
// HDMI Resolution, CTRL FOR HDMI, Language. Stock keeps them across a power cycle (stock-only twin,
// FN1), so the Element must follow the store: when the store bytes map to a different option than the
// Element reads, that option is written through the stock Element (the path of our menu and the stock
// menu; it stores the same bytes again and hands the value to the model, as the boot init does).
// The value <-> bytes maps are MEASURED (run m1: every option applied through the stock Element, store
// read back) and keyed by the group's RAW value (what cvpdmGroupRead returns and writeChecked writes),
// not by the row index of our option list. Store bytes outside a map are left alone (logged).
struct OptBytes { short opt; unsigned char b[4]; };
struct Cached { short group; unsigned id; unsigned char len; const char *name; const OptBytes *map; unsigned char n; };
const OptBytes kMapFile01[]   = { { 0, { 0x00 } }, { 1, { 0x01 } } };                       // 0x01070020 / 0x01070021
const OptBytes kMapHdmiRes[]  = { { 0, { 0x00 } }, { 1, { 0x05 } }, { 2, { 0x03 } } };     // 0x010700B1 (4 B)
const OptBytes kMapHdmiCtl[]  = { { 0, { 0x01 } }, { 1, { 0x00 } } };                      // 0x01070046 (4 B)
// Language: the group raw value is the stock language code (1 English, 2 French, 3 Spanish, 8 Portuguese,
// 6 Chinese Traditional, 19 Arabic, 18 Korean, ...), not the row index of our list; the store byte is
// a different code again. Measured pairs (menu/0014, including the Thai cold replay):
const OptBytes kMapLanguage[] = { { 1, { 0x00 } }, { 2, { 0x02 } }, { 3, { 0x04 } }, { 8, { 0x06 } },
                                  { 5, { 0x07 } }, { 6, { 0x08 } }, { 19, { 0x09 } }, { 18, { 0x0A } },
                                  { 21, { 0x0D } }, { 20, { 0x0E } }, { 24, { 0x17 } } }; // 0x01070076
// Airplane Mode (boot/0029 s2): not a 0x107 property. libInfraAirplaneMode.so keeps it in Backup id
// 0x014D0000 (1 byte, 01 = On): infra_airplane_mode_init reads it once at boot, infra_airplane_mode_sus
// writes it only at the power-off (suspend). The reloaded store therefore holds the card value written by
// the previous session's power-off while the model still answers the NAND boot value. Group 181 raw value:
// 0 = On, 1 = Off (menu/0011 S60, menu/0014 sw4); store bytes from the stock-only twin FN4 (On -> 01).
const OptBytes kMapAirplane[] = { { 0, { 0x01 } }, { 1, { 0x00 } } };                      // 0x014D0000
// Type01 PlaybackDisplay (menu/0014): Manual = 0, Off = 1 in Backup.
const OptBytes kMapDisplayRotation[] = { { 1, { 0x00 } }, { 2, { 0x01 } } };               // 0x01070092 (4 B)
// Volume (boot/0029): @M008 reads its level at boot only. Level 1..16 in the store is raw 15..0.
const OptBytes kMapVolume[] = {
    { 15, { 1 } }, { 14, { 2 } }, { 13, { 3 } }, { 12, { 4 } }, { 11, { 5 } }, { 10, { 6 } }, { 9, { 7 } }, { 8, { 8 } },
    { 7, { 9 } }, { 6, { 10 } }, { 5, { 11 } }, { 4, { 12 } }, { 3, { 13 } }, { 2, { 14 } }, { 1, { 15 } }, { 0, { 16 } } };   // 0x0107004A
#define A5K_N(a) (unsigned char)(sizeof a / sizeof a[0])
const Cached kCached[] = {
    { 151, 0x01070021, 1, "folder name",     kMapFile01,   A5K_N(kMapFile01) },
    { 146, 0x01070020, 1, "file number",     kMapFile01,   A5K_N(kMapFile01) },
    { 136, 0x010700B1, 4, "HDMI resolution", kMapHdmiRes,  A5K_N(kMapHdmiRes) },
    { 137, 0x01070046, 4, "CTRL FOR HDMI",   kMapHdmiCtl,  A5K_N(kMapHdmiCtl) },
    { 142, 0x01070076, 1, "language",        kMapLanguage, A5K_N(kMapLanguage) },
    { 181, 0x014D0000, 1, "airplane mode",   kMapAirplane, A5K_N(kMapAirplane) },
    { 112, 0x01070092, 4, "display rotation", kMapDisplayRotation, A5K_N(kMapDisplayRotation) },
    { 123, 0x0107004A, 1, "volume",          kMapVolume,   A5K_N(kMapVolume) },
};
#undef A5K_N
int repairModelCached(Engine *eng, ResyncLog log) {
    int n = 0;
    for (unsigned i = 0; i < sizeof kCached / sizeof kCached[0]; i++) {
        const Cached &c = kCached[i];
        if (c.map == kMapDisplayRotation) {
            int model = bkRead1(eng, 0x01070316);
            if (model != 0x10 && model != 0x17) continue;
        }
        unsigned char b[4]; int g = -1, want = -1;
        if (!bkReadN(eng, c.id, b) || !eng->cvpdmGroupRead(c.group, &g)) continue;
        for (unsigned k = 0; k < c.n; k++) if (!memcmp(c.map[k].b, b, c.len)) { want = c.map[k].opt; break; }
        if (want < 0) { log("resync: %s: store 0x%08x = %02x%02x%02x%02x not in the measured map -> left alone",
                            c.name, c.id, b[0], b[1], b[2], b[3]); continue; }
        if (g == want) continue;
        int rb = writeChecked(eng, c.group, want);
        log("resync: REPAIR %s: engine group %d reads %d, store 0x%08x -> option %d -> stock write, read-back %d",
            c.name, c.group, g, c.id, want, rb);
        n++;
    }
    return n;
}

bool guardIsUp() {
    FILE *guard = fopen("/proc/a5k_emunand", "r");
    if (!guard) return false;
    char state[64];
    bool up = fgets(state, sizeof state, guard) && !strncmp(state, "state=UP sub=- ", 15);
    fclose(guard);
    return up;
}

// The stock Area and Summer Time actions pass a null date and a six-byte zone
// record. This updates udate's cached zone without changing the UTC clock.
void repairClockZone(Engine *eng, ResyncLog log) {
    if (!guardIsUp()) return;

    unsigned char area[4], summer[4];
    if (!bkReadN(eng, 0x00900001, area) || !bkReadN(eng, 0x00900000, summer)) return;
    struct Zone { short minutes; short summerMinutes; short type; };
    Zone desired = {
        (short)(area[0] | (area[1] << 8)),
        (short)(summer[0] | (summer[1] << 8)),
        0,
    };
    if (desired.minutes < -720 || desired.minutes > 840 ||
        (desired.summerMinutes != 0 && desired.summerMinutes != 60)) return;

    typedef int (*ClockDate)(void *, Zone *);
    ClockDate get = (ClockDate)((eng->libObj() + OFF_clockGetDate) | 1);
    ClockDate set = (ClockDate)((eng->libObj() + OFF_clockSetDate) | 1);
    Zone current = { 0, 0, -1 };
    if (get(0, &current) || current.type != 0) return;
    if (current.minutes == desired.minutes && current.summerMinutes == desired.summerMinutes) return;
    int rc = set(0, &desired);
    int readback = get(0, &current);
    log("resync: clock zone requested %d/%d min, stock set rc %d, read-back %d/%d min type %d rc %d",
        desired.minutes, desired.summerMinutes, rc, current.minutes, current.summerMinutes, current.type, readback);
}
}  // namespace

void repairReplacementClockZone(Engine *eng, ResyncLog log) {
    FILE *handoff = fopen("/android/a5k/early-sd.ready", "r");
    if (!handoff) return;
    char nonce[18];
    bool valid = fgets(nonce, sizeof nonce, handoff) &&
                 strspn(nonce, "0123456789abcdef") == 16 &&
                 nonce[16] == '\n' && fgetc(handoff) == EOF;
    fclose(handoff);
    if (!valid) return;

    FILE *guard = fopen("/proc/a5k_emunand", "r");
    if (!guard) return;
    char status[512], token[32];
    bool ready = fgets(status, sizeof status, guard);
    fclose(guard);
    if (!ready) return;
    char *reason = strstr(status, " why=");
    if (!reason) return;
    reason[1] = '\0';
    snprintf(token, sizeof token, " nonce=%.16s ", nonce);
    if (strncmp(status, "state=UP sub=- ", 15) || !strstr(status, token) ||
        !strstr(status, " usb=idle ") || !strstr(status, " format=idle ")) return;

    repairClockZone(eng, log);
}

bool guardedInitialClockPending(Engine *eng) {
    // Without a reload marker the engine started from the card's settings (im.elf-free host): nothing to wait for.
    if ((access(RESYNC_RELOAD_MARKER, F_OK) == 0 && access(RESYNC_DONE_MARKER, F_OK) != 0) || !guardIsUp()) return false;
    return bkRead1(eng, 0x0090000D) == 1 &&    // initial clock setup pending
           bkRead1(eng, 0x00900010) == 0 &&    // stock date-set flag cleared
           bkRead1(eng, 0x01070140) == 1;      // CLOCK_FORCE_SETTLED
}

int resyncWatch(Engine *eng, ResyncLog log, char *why, int whyLen, int maxFails, bool wstate) {
    if (!log) log = nolog;
    if (!resyncPending()) return -1;
    char w[160] = "", last[160] = "";
#ifdef A5K_DEBUG
    // debug builds only: hold the watch while the marker exists, so the emulator harness can measure
    // the stale state (reload done, resync not done) with the probe libraries injected (settings/0006)
    if (access("/android/a5k/rs_hold", F_OK) == 0) {
        log("resync: HOLD marker /android/a5k/rs_hold present (debug build) -> watch held");
        if (wstate) writeState("WAIT", "held by the debug marker rs_hold");
        while (access("/android/a5k/rs_hold", F_OK) == 0) msleep(500);
        log("resync: HOLD marker removed -> watch continues");
    }
#endif
    // snapshot of the watched store properties at the start of the watch (= the card values when
    // the watch starts right after the reload, as a5kresync.so does)
    unsigned char snap[kWatchN][4]; bool have[kWatchN];
    for (int i = 0; i < kWatchN; i++) have[i] = bkReadN(eng, kWatch[i].id, snap[i]);
    int st0 = -1, st1 = -1, st2 = -1;                // the engine's values now (stale until the resync)
    eng->cvpdmGroupRead(0, &st0); eng->cvpdmGroupRead(1, &st1); eng->cvpdmGroupRead(2, &st2);
    int fails = 0, backoff = 1000, r = RESYNC_FAIL;
    unsigned long tw = monoMs();
    for (;;) {
        if (!resyncPending()) { r = RESYNC_OK; say(w, sizeof w, "already re-synced (resync.done)"); break; }
        r = engineResync(eng, log, w, sizeof w);
        if (r == RESYNC_OK) break;
        if (r == RESYNC_FAIL) {
            fails++;
            log("resync: attempt failed (%d/%d): %s", fails, maxFails, w);
            if (fails >= maxFails) break;
            if (wstate) { char s[200]; snprintf(s, sizeof s, "retrying after a failure (%d/%d): %s", fails, maxFails, w); writeState("WAIT", s); }
            msleep(backoff); if (backoff < 8000) backoff *= 2;
            continue;
        }
        // NOT_NOW: wait, no time limit; log and publish only when the reason changes
        if (strcmp(w, last)) {
            log("resync: waiting (%lu s): %s", (monoMs() - tw) / 1000, w);
            if (wstate) writeState("WAIT", w);
            strncpy(last, w, sizeof last - 1); last[sizeof last - 1] = 0;
        }
        msleep(250);
    }
    // what changed in the watched store properties while the engine was stale
    int nch = 0;
    for (int i = 0; i < kWatchN; i++) {
        unsigned char now[4];
        if (!have[i] || !bkReadN(eng, kWatch[i].id, now)) continue;
        if (memcmp(now, snap[i], kWatch[i].len)) {
            nch++;
            log("resync: store CHANGED while the engine was stale: 0x%08x %s %02x%02x%02x%02x -> %02x%02x%02x%02x",
                kWatch[i].id, kWatch[i].name, snap[i][0], snap[i][1], snap[i][2], snap[i][3], now[0], now[1], now[2], now[3]);
        }
    }
    if (r == RESYNC_OK && nch) {
        int nr = repairStillFormat(eng, log, snap, have, st0, st1, st2);
        if (nr) log("resync: %d stale write-back%s in the still-format group repaired", nr, nr == 1 ? "" : "s");
    }
    if (r == RESYNC_OK) {
        int nc = repairModelCached(eng, log);
        if (nc) log("resync: %d boot-cached model value%s re-applied from the store", nc, nc == 1 ? "" : "s");
        repairClockZone(eng, log);
    }
    if (r == RESYNC_OK) log("resync: watch done after %lu s; %d watched store propert%s changed since the watch began%s",
                            (monoMs() - tw) / 1000, nch, nch == 1 ? "y" : "ies",
                            nch ? " (0x10708B9 aside: see the lines above)" : "");
    if (wstate) writeState(r == RESYNC_OK ? "OK" : "FAIL", w);
    say(why, whyLen, "%s", w);
    return r;
}

void restorePowerSaveTimer(Engine *eng, ResyncLog log) {
    // Let the launcher report resync and finish USBX/UI startup before
    // arming a restored interval as short as ten seconds.
    while (access("/android/a5k/launch.lock", F_OK) == 0) {
        if (!guardIsUp()) return;
        msleep(250);
    }
    int lock = lockAcquire();
    if (lock < 0) return;
    const char *done = "/android/a5k/power-save.done";
    const int group = 132;
    int raw = -1;
    // The getter already sees the reloaded Backup. The stock setter
    // replaces the timer that was created from the boot-time value.
    if (access(done, F_OK) != 0 && guardIsUp() &&
        eng->cvpdmGroupRead(group, &raw) && raw >= 0 && raw <= 5) {
        int accepted = eng->cvpdmGroupWrite(group, raw);
        if (accepted) touch(done, "");
        log("resync: power save timer group %d raw %d, stock write %s",
            group, raw, accepted ? "accepted" : "refused");
    }
    lockRelease(lock);
}

namespace {
struct WatchArgs { Engine *eng; ResyncLog log; };
void *watchThread(void *vp) {
    WatchArgs *a = (WatchArgs *)vp;
    char why[160] = "";
    int r = resyncWatch(a->eng, a->log, why, sizeof why, 10, false);
    a->log("resync: UI watcher: %s: %s", r == RESYNC_OK ? "OK" : r == RESYNC_NOT_NOW ? "NOT NOW" : "FAILED", why);
    if (r == RESYNC_OK) restorePowerSaveTimer(a->eng, a->log);
    return 0;
}
}  // namespace

void startResyncWatcher(Engine *eng, ResyncLog log) {
    if (!resyncPending()) return;
    static WatchArgs args; args.eng = eng; args.log = log ? log : nolog;
    pthread_t t;
    pthread_attr_t at; pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&t, &at, watchThread, &args) != 0) args.log("resync: UI watcher thread not started");
    pthread_attr_destroy(&at);
}

}  // namespace a5kinproc
