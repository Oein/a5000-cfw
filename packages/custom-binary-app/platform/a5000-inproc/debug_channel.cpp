// In-app debug command channel (DEBUG BUILD ONLY).
//
// Whole body is gated by A5K_DEBUG (make DEBUG=1). In the default build only the
// empty startDebugChannel() stub below is compiled, so nothing ships in release.
//
// Mechanism: a detached thread polls /android/a5k/dbgcmd (RAM tmpfs) every ~200ms,
// executes each line, appends results to /android/a5k/dbgout, then truncates dbgcmd.
// Only brick-safe backends are called (SDCom 0x1003 / engine vtable set / reads).
#include "engine.h"
#include "resync.h"
#include "emunand_session.h"
#include <errno.h>
#include "dbg_vcall.h"
#include "uicore/platform.h"
#include "uicore/menu_gen.h"

namespace a5kinproc {
#ifdef A5K_DEBUG
SdcomClient *debugSdcom(uicore::CameraControl *cam);   // camera_inproc.cpp (A5K_DEBUG only)
#endif
void startDebugChannel(uicore::CameraControl *cam, Engine *eng);
void stopDebugChannel();
int vdfStatus(char *buf, int n);   // display_rigel.cpp
}

#ifdef A5K_DEBUG
#include "uicore/log.h"
#include <pthread.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>

namespace a5kinproc {
namespace {

const char *kCmd = "/android/a5k/dbgcmd";
const char *kOut = "/android/a5k/dbgout";

struct Ctx { uicore::CameraControl *cam; Engine *eng; SdcomClient *sdc; };
pthread_t debugThread;
bool debugRunning;
int debugStop;

void out(const char *fmt, ...) {
    char buf[320];
    va_list ap; va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    uicore::logf("dbg: %s", buf);
    int fd = open(kOut, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) return;
    size_t n = strlen(buf);
    if (write(fd, buf, n) < 0) {}
    if (write(fd, "\n", 1) < 0) {}
    close(fd);
}

// parse int (dec or 0x hex); false on junk
bool num(const char *s, int *v) {
    if (!s || !*s) return false;
    char *e = 0;
    long x = strtol(s, &e, 0);
    if (e == s || *e) return false;
    *v = (int)x;
    return true;
}

const char *srName(int r) {
    switch (r) {
    case SR_OK: return "SR_OK"; case SR_REJECT: return "SR_REJECT";
    case SR_NOCONN: return "SR_NOCONN"; case SR_NOLIB: return "SR_NOLIB";
    case SR_DRYRUN: return "SR_DRYRUN"; default: return "SR_?";
    }
}

void exec(Ctx *c, char *line) {
    char *tok[40]; int n = 0;
    char *sp = 0;
    for (char *t = strtok_r(line, " \t\r\n", &sp); t && n < 40; t = strtok_r(0, " \t\r\n", &sp)) tok[n++] = t;
    if (n == 0 || tok[0][0] == '#') return;
    const char *cmd = tok[0];
    int a = 0, b = 0;

    if (!strcmp(cmd, "help")) {
        out("cmds: setparam <id> <val> | setsetting <catalogId> <val> | getparam <id> [selector=15] | "
            "getgroup <group> | apply <item|key> <opt> | readopt <item|key> | "
            "sysaction <kind> [arg] | usb-revision | usb-watch | usb-port-epoch | "
            "usb-msc-gate-test | usb-msc-media-test | usb-watch-storage-test | usb-arm-storage-test 01|02 | "
            "usb-prepare-test 03|04 [revision] | usb-prepare-attached-test 03|04 [revision] | "
            "avail <group> [v...] | menu <item|key> | help");
    } else if (!strcmp(cmd, "usb-revision") && n == 1) {
        out("usb-revision: %llu", debugUsbSettingRevision());
    } else if (!strcmp(cmd, "usb-watch") && n == 1) {
        out("usb-watch: %s", debugWatchUsbPort(c->eng) ? "active" : "unavailable");
    } else if (!strcmp(cmd, "usb-port-epoch") && n == 1) {
        out("usb-port-epoch: %u", debugUsbPortEpoch());
    } else if (!strcmp(cmd, "usb-msc-gate-test") && n == 1) {
        out("usb-msc-gate-test: %s", debugInstallMscStartGate() ? "active" : "unavailable");
    } else if (!strcmp(cmd, "usb-msc-media-test") && n == 1) {
        out("usb-msc-media-test: %s", debugInstallMscMediaGate() ? "active" : "unavailable");
    } else if (!strcmp(cmd, "usb-watch-storage-test") && n == 1) {
        out("usb-watch-storage-test: %s", debugWatchFirstMscOwner() ? "active" : "unavailable");
    } else if (!strcmp(cmd, "usb-arm-storage-test") && n == 2 &&
               (!strcmp(tok[1], "01") || !strcmp(tok[1], "02"))) {
        out("usb-arm-storage-test: %s", debugArmMscStorage(c->eng, tok[1][1] - '0'));
    } else if (!strcmp(cmd, "usb-prepare-test") || !strcmp(cmd, "usb-prepare-attached-test")) {
        const bool attached = !strcmp(cmd, "usb-prepare-attached-test");
        unsigned long long revision = 0;
        if (n == 3 && tok[2][0] >= '1' && tok[2][0] <= '9') {
            char *end;
            errno = 0;
            revision = strtoull(tok[2], &end, 10);
            if (*end || errno) revision = 0;
        }
        if ((n != 2 && (n != 3 || !revision)) || (strcmp(tok[1], "03") && strcmp(tok[1], "04"))) {
            out("%s: usage 03|04 [revision] (ends card ownership)", cmd);
            return;
        }
        out("%s: %s", cmd, debugUsbPrepare(c->eng, tok[1][1] - '0', revision, attached));
    } else if (!strcmp(cmd, "setparam")) {
        if (n < 3 || !num(tok[1], &a) || !num(tok[2], &b)) { out("setparam: usage <id> <val>"); return; }
        if (!c->sdc) { out("setparam %d %d -> no SdcomClient", a, b); return; }
        int r = c->sdc->setParam(a, b);
        out("setparam %d %d -> %s (%d)", a, b, srName(r), r);
    } else if (!strcmp(cmd, "setsetting")) {
        if (n < 3 || !num(tok[1], &a) || !num(tok[2], &b)) { out("setsetting: usage <catalogId> <val>"); return; }
        if (!c->cam) { out("setsetting -> no camera"); return; }
        bool ok = c->cam->setSetting(a, b);
        out("setsetting %d %d -> %s", a, b, ok ? "true" : "false");
    } else if (!strcmp(cmd, "getparam")) {
        int sel = 15;
        if (n < 2 || !num(tok[1], &a) || (n >= 3 && !num(tok[2], &sel))) { out("getparam: usage <id> [selector]"); return; }
        if (!c->eng || !c->eng->ok()) { out("getparam -> engine not ready"); return; }
        int v = 0;
        bool ok = c->eng->readModelParam("model/CAMERA", (unsigned long)sel, (unsigned)a, &v);
        if (ok) out("getparam 0x%x sel=%d -> %d (0x%x)", a, sel, v, v);
        else    out("getparam 0x%x sel=%d -> read failed", a, sel);
    } else if (!strcmp(cmd, "getgroup")) {
        if (n < 2 || !num(tok[1], &a)) { out("getgroup: usage <group>"); return; }
        if (!c->eng || !c->eng->ok()) { out("getgroup -> engine not ready"); return; }
        int v = 0;
        bool ok = c->eng->cvpdmGroupRead(a, &v);
        if (ok) out("getgroup %d -> %d (0x%x)", a, v, v);
        else    out("getgroup %d -> read failed", a);
    } else if (!strcmp(cmd, "apply")) {             // = our menu's commit entry (whitelist-gated)
        if (n >= 2 && !num(tok[1], &a)) a = uicore::menuItemIndex(tok[1]);   // <item> = index or row key
        if (n < 3 || a < 0 || !num(tok[2], &b)) { out("apply: usage <item|key> <opt>"); return; }
        if (!c->cam) { out("apply -> no camera"); return; }
        int r = c->cam->applySetting(a, b);
        out("apply %d %d -> %d", a, b, r);
    } else if (!strcmp(cmd, "readopt")) {
        if (n >= 2 && !num(tok[1], &a)) a = uicore::menuItemIndex(tok[1]);
        if (n < 2 || a < 0) { out("readopt: usage <item|key>"); return; }
        if (!c->cam) { out("readopt -> no camera"); return; }
        out("readopt %d -> %d", a, c->cam->readSettingOption(a));
    } else if (!strcmp(cmd, "resync")) {            // engine resync after the reload (settings/0005)
        if (!c->eng || !c->eng->ok()) { out("resync -> engine not ready"); return; }
        char why[160] = "";
        int r = engineResync(c->eng, uicore::logf, why, sizeof why, RS_RERUN);
        char st[300]; resyncStateLine(c->eng, st, sizeof st);
        out("resync -> %d (%s) | %s", r, why, st);
    } else if (!strcmp(cmd, "st")) {                // view/store state line (settings/0006)
        char st[300]; resyncStateLine(c->eng, st, sizeof st);
        out("st: %s", st);
    } else if (!strcmp(cmd, "avail")) {             // raw stock availability queries (menu/0012 s2)
        if (n < 2 || !num(tok[1], &a)) { out("avail: usage <group> [v...]"); return; }
        if (!c->eng || !c->eng->ok()) { out("avail -> engine not ready"); return; }
        bool k1, k2, k3;
        int dis = c->eng->cvpdmCall(Engine::CVPDM_DIS, a, 0, &k1);
        int gr  = c->eng->cvpdmCall(Engine::CVPDM_GREY, a, 0, &k2);
        int ci  = c->eng->cvpdmCall(Engine::CVPDM_CURINV, a, 0, &k3);
        int cur = -1; bool rd = c->eng->cvpdmGroupRead(a, &cur);
        char buf[300]; int o = snprintf(buf, sizeof buf, "avail %d: cur %d%s dis %d grey %d curinv %d (ok %d%d%d) |", a, cur,
                                         rd ? "" : "(x)", dis, gr, ci, k1, k2, k3);
        for (int i = 2; i < n && o < (int)sizeof buf - 24; i++) {
            if (!num(tok[i], &b)) continue;
            int vd = c->eng->cvpdmCall(Engine::CVPDM_VDIS, a, b), vg = c->eng->cvpdmCall(Engine::CVPDM_VGREY, a, b);
            int vi = c->eng->cvpdmCall(Engine::CVPDM_VINV, a, b);
            o += snprintf(buf + o, sizeof buf - o, " %d:%d%d%d", b, vd, vg, vi);
        }
        out("%s", buf);
    } else if (!strcmp(cmd, "menu") || !strcmp(cmd, "find")) {   // a menu row as our UI sees it
        if (n < 2) { out("menu: usage <item|key>"); return; }
        if (!num(tok[1], &a)) a = uicore::menuItemIndex(tok[1]);
        if (a < 0 || a >= uicore::MENU_ITEMS || !c->cam) { out("menu %s -> no such row", tok[1]); return; }
        const uicore::MenuItem &mi = uicore::kMenuItems[a];
        if (!strcmp(cmd, "find")) { out("find %s -> item %d S%02d group %d", mi.key, a, mi.stock, mi.group); return; }
        char buf[300]; int o = snprintf(buf, sizeof buf, "menu %d S%02d %s g%d route%d: opt %d avail %d |", a, mi.stock,
                                         mi.key, mi.group, mi.route, c->cam->readSettingOption(a), c->cam->itemAvail(a, -1));
        for (int i = 0; i < mi.nOpts && o < (int)sizeof buf - 16; i++)
            o += snprintf(buf + o, sizeof buf - o, " %d=%d", mi.opts[i].eng, c->cam->itemAvail(a, i));
        out("%s", buf);
    } else if (!strcmp(cmd, "sysaction")) {
        if (n < 2 || !num(tok[1], &a)) { out("sysaction: usage <kind> [arg]"); return; }
        if (!c->cam) { out("sysaction -> no camera"); return; }
        int r = c->cam->systemAction(a, n >= 3 ? tok[2] : 0);
        out("sysaction %d %s -> %d", a, n >= 3 ? tok[2] : "", r);
    } else if (!strcmp(cmd, "vdfst")) {            // detour-swap / hand-off state (boot/0029 item 1)
        char buf[300]; vdfStatus(buf, sizeof buf); out("%s", buf);
    } else if (dbgv::exec(c->eng, tok, n, out)) {
    } else {
        out("unknown: %s", cmd);
    }
}

void *dbgThread(void *arg) {
    Ctx *c = (Ctx *)arg;
    out("debug channel up (%s)", kCmd);
    while (!__sync_val_compare_and_swap(&debugStop, 0, 0)) {
        usleep(200 * 1000);
        if (__sync_val_compare_and_swap(&debugStop, 0, 0)) break;
        debugRevokeUsbClaim();
        debugRevokeMscStorage();
        int fd = open(kCmd, O_RDWR);
        if (fd < 0) continue;
        char buf[2048];
        ssize_t r = read(fd, buf, sizeof buf - 1);
        if (r > 0) {
            buf[r] = 0;
            if (ftruncate(fd, 0) < 0) {}          // consume first -> never re-run
            close(fd);
            char *sp = 0;
            for (char *ln = strtok_r(buf, "\n", &sp); ln; ln = strtok_r(0, "\n", &sp)) exec(c, ln);
        } else {
            close(fd);
        }
    }
    return 0;
}

} // namespace

void startDebugChannel(uicore::CameraControl *cam, Engine *eng) {
    static Ctx ctx;
    ctx.cam = cam; ctx.eng = eng; ctx.sdc = debugSdcom(cam);
    __sync_lock_test_and_set(&debugStop, 0);
    debugRunning = pthread_create(&debugThread, 0, dbgThread, &ctx) == 0;
}

void stopDebugChannel() {
    if (!debugRunning) return;
    __sync_lock_test_and_set(&debugStop, 1);
    pthread_join(debugThread, 0);
    debugRevokeUsbClaim(true);
    debugRevokeMscStorage(true);
    debugRemoveMscStartGate();
    debugRemoveMscMediaGate();
    debugStopWatchingUsbPort();
    debugRunning = false;
}
} // namespace a5kinproc

#else  // !A5K_DEBUG : release stub, links to nothing
namespace a5kinproc {
void startDebugChannel(uicore::CameraControl *, Engine *) {}
void stopDebugChannel() {}
}
#endif
