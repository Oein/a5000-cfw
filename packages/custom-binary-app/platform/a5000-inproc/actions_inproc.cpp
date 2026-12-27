// a5000 in-process executor for the menu's NON-SETTING items (app launch + stock action views).
// This is the route-b counterpart of menu_actions.cpp (uicore, platform-agnostic): the UI matches a
// row and calls CameraControl::systemAction(kind,arg); InprocCamera::systemAction forwards here.
// Kept OUT of camera_inproc.cpp (settings/apply code) on purpose.
//
// Spec + the 43-item map: re/menu/app_launch_and_actions.md. Brick-0 (CLAUDE.md s1): everything here
// is RAM/mount only -- NOTHING writes Backup.bin / flash / NAND. The destructive gating already ran
// UI-side (confirm modal + EXPERIMENTAL gate in menu_actions.cpp); this layer only performs the
// (RAM-only) hand-off and never second-guesses it into a flash write.
#include "engine.h"
#include "emunand_session.h"
#include "handoff_watch.h"
#include "resync.h"                 // callOnViewThread
#include "uicore/platform.h"       // SysAction / SysActionResult
#include "uicore/log.h"
#include <unistd.h>
#include <sys/wait.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

namespace a5kinproc {

using uicore::logf;
using uicore::SYS_OPEN_VIEW;
using uicore::SYS_MODEL_EXEC;
using uicore::SYS_LAUNCH_APP;
using uicore::SYS_STOCK_ITEM;
using uicore::SYS_STOCK_PB;
using uicore::SA_DONE;
using uicore::SA_DEVICE_SEAL;
using uicore::SA_NOT_AVAILABLE;
using uicore::SA_UNSUPPORTED;

// HAND-TO-STOCK (display_rigel.cpp): step our route-b overlay back + release input so
// an opened stock view is visible and interactive; it auto-resumes when the view closes.
void handToStock_begin(Engine *eng, HandoffExit exit = EXIT_MENU);
void handToStock_cancel();

void handToStock_expectPosition(int group, int item);

// Playback/0003. These structures are passed by value by the camera's ARM ABI.
struct PlaybackCondition { unsigned words[14]; };
struct PlaybackEntryId { unsigned words[4]; };

static unsigned galleryManager(Engine *eng, unsigned long ctrl) {
    unsigned media = 0;
    typedef int (*GetMedia)(int, unsigned *);
    ((GetMedia)((eng->libObj() + 0x2FAF3C) | 1))(1, &media);
    typedef unsigned (*GetManager)(unsigned);
    return media ? ((GetManager)((ctrl + 0x10EC4) | 1))(media) : 0;
}

static int setGalleryFocus(Engine *eng, int mode, int group, int item, bool *emptyAvchd) {
    unsigned long mpr = find_base("libmpr.so"), ctrl = find_base("libmprctrl.so");
    if (!mpr || !ctrl) return -1;

    const unsigned masks[] = { 1, 4, 8 };
    PlaybackCondition cond = {{ masks[mode], mode == 2 ? 1u : 3u }};
    PlaybackEntryId id = {{ mode == 2 ? 1u : 0u, 0, (unsigned)group, (unsigned)item }};
    *emptyAvchd = false;
    if (mode == 2) {
        void *self = *(void **)(ctrl + 0x3DD1C);
        unsigned manager = galleryManager(eng, ctrl);
        if (!self || !manager) return -1;
        typedef int (*GetFocus)(void *, unsigned, PlaybackCondition, PlaybackEntryId,
                                unsigned, unsigned *, unsigned *, PlaybackEntryId *, unsigned *);
        PlaybackEntryId query = {{ 1, 0, ~0u, ~0u }}, out = {};
        unsigned found[2] = {}, kind = 0, resume[32] = {};
        int r = ((GetFocus)((mpr + 0x21BF88) | 1))(self, manager, cond, query, 8, found, &kind, &out, resume);
        if (r != 0 && r != 8) return r;
        *emptyAvchd = r == 8;
    }
    void *self = *(void **)(ctrl + 0x3DD1C);
    unsigned manager = galleryManager(eng, ctrl);
    if (!self || !manager) return -1;
    typedef int (*SetFocus)(void *, unsigned, PlaybackCondition, PlaybackEntryId);
    return ((SetFocus)((mpr + 0x21C014) | 1))(self, manager, cond, id);
}

// Position the stock browser opens at. prepAgain: the browser models were not prepared for this call.
int galleryFocus(Engine *eng, int mode, int group, int item, bool prepAgain) {
    bool emptyAvchd;
    uicore::beat();
    int focus = setGalleryFocus(eng, mode, group, item, &emptyAvchd);
    uicore::beat();
    if (focus == 0xA && prepAgain && browserPrepare(eng, logf, mode, uicore::beat) == 1)
        focus = setGalleryFocus(eng, mode, group, item, &emptyAvchd);
    logf("action: gallery focus mode %d position %d/%d -> %d", mode, group, item, focus);
    if (focus == 0 && emptyAvchd && browserPrepare(eng, logf, mode, uicore::beat) != 1) return -1;
    return focus;
}

// Launch an Android PMCA app (OM Tweak etc.) through the chroot ActivityManager CLI. `am` runs in
// RAM and writes nothing to flash (brick-0). component = "pkg/.Class"; 0 = fall through to the Sony
// launcher path (handled by the caller). Returns 0 if `am` was spawned, -1 on fork/exec failure.
//
// [device-seal] `am start` brings the ACTIVITY up but NOT the display/input: the Android-world
// hand-off needs the Sony ABT arbiter (ABT_set_state(... ANDROID ...)) + SyncAndroid_act/_res, whose
// exact arg sequence must be captured on device (strace / ABT dump around stock Application tab).
// The route-b Rigel overlay teardown + that ABT sequence belong RIGHT HERE once observed
// (app_launch_and_actions.md §1.3/§4). Until then the activity may start behind our overlay.
static int spawn_am_start(const char *component) {
    if (!component || !*component) return -1;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        // child: chroot /android /system/bin/am start -n <component>
        execl("/usr/bin/chroot", "chroot", "/android",
              "/system/bin/am", "start", "-n", component, (char *)0);
        _exit(127);
    }
    // parent: reap non-blocking-ish (am returns quickly); don't hang the UI thread
    int st = 0; waitpid(pid, &st, WNOHANG);
    return 0;
}

// Default OM-Tweak component (memory + app_launch_and_actions.md §1.2). The DIRECT launch is gated:
// only taken when the experimental marker is present (A5K_LAUNCH_DIRECT / the UI's own gate already
// bounded the destructive set; app-launch itself is brick-0 so it always runs the launcher path).
static const char *OM_TWEAK_COMPONENT =
    "com.github.ma1co.openmemories.tweak/.MainActivity";

// ---- stock playback list options (docs/RE/menu/0013) -------------------------------------------------
// The stock menu's "type 5" playback items (Delete, View Mode, Image Index, Protect, Specify Printing)
// have no Element execProc of their own: ViewSettingMenu (view/SETTINGMENUX) shows a 2-4 button list and
// each button makes one call, all static RE of viewUnified2.so (offsets = load base 0):
//   CmnViewPbOpenUtil::openPlayback(ViewBaseProduct*, OpenInfo)   0x193B18
//       from shooting it opens view/SINGLEPB (@V07B) with a boot element; the SinglePb boot handler
//       then opens the item's own screen (multi-select delete, index, protect, DPOF, ...).
//   Image Index: the stock option handler 0x14DCA4(view, twelve): it stores the index size through the
//       view's own ViewBaseForMR::Bkup_Write (12 -> 2, 30 -> 1 at 0x1070042; on a change it also resets
//       0x1070B71/72) and calls openPlayback(view, 19 / 18). We call that stock handler, not Bkup_Write.
//   View Mode: CmnViewBigModelUtil::getInstance() 0x1714A0, setInitForPlay(inst, view, mode, Notify 1,
//       true) 0x174438 (stores the view mode through model/BROWSER), then openPlayback(view, 8..11).
//   Print Setting: the stock option handler 0x14FE6C(view, 2) = ViewBase::openView(view, "@V024", 0, 0).
// `code` = the OpenInfo the stock button passes (a5000_menu.py P rows); 100 = Print Setting.
// The view argument: the item Element's ViewBaseProduct (Element +4) -- the view the stock Elements'
// own execProc opens their screens from (menu/0012) -- checked to be a live viewUnified2 object.
namespace {
enum : unsigned long {
    OFF_getElement   = 0x1942FC,   // CmnViewProcessDataMgr::getElement(group)
    OFF_openPlayback = 0x193B18,   // CmnViewPbOpenUtil::openPlayback(ViewBaseProduct*, OpenInfo)
    OFF_indexOption  = 0x14DCA4,   // ViewSettingMenu Image Index option (view, 1 = 12 images / 0 = 30)
    OFF_dpofOption   = 0x14FE6C,   // ViewSettingMenu Specify Printing option (view, 0/1/2)
    OFF_bigModelInst = 0x1714A0,   // CmnViewBigModelUtil::getInstance()
    OFF_setInitForPlay = 0x174438, // CmnViewBigModelUtil::setInitForPlay(this, view, mode, Notify, bool)
};
struct PbCall { Engine *eng; void *view; int code; int how; };
int pbOnView(void *p) {
    PbCall *c = (PbCall *)p;
    unsigned long vu = c->eng->vu();
    typedef int (*f2)(void *, int);
    switch (c->code) {
        case 0: case 1: case 2: case 3: case 4: case 5: case 6:          // Delete / Protect / DPOF lists
            c->how = 0; return ((f2)((vu + OFF_openPlayback) | 1))(c->view, c->code);
        case 18: case 19:                                                // Image Index 30 / 12
            c->how = 1; return ((f2)((vu + OFF_indexOption) | 1))(c->view, c->code == 19 ? 1 : 0);
        case 8: case 9: case 10: case 11: {                              // View Mode Date / Folder / MP4 / AVCHD
            static const int mode[4] = { 3, 0, 1, 2 };                   // OpenInfo 8..11 -> setInitForPlay mode
            typedef void *(*gi)(void);
            typedef int (*sip)(void *, void *, int, int, int);
            void *inst = ((gi)((vu + OFF_bigModelInst) | 1))();
            if (!inst) { c->how = -1; return 0; }
            ((sip)((vu + OFF_setInitForPlay) | 1))(inst, c->view, mode[c->code - 8], 1, 1);
            c->how = 2; return ((f2)((vu + OFF_openPlayback) | 1))(c->view, c->code);
        }
        case 100:                                                        // Print Setting
            c->how = 3; return ((f2)((vu + OFF_dpofOption) | 1))(c->view, 2);
        case 101: {                                                      // Enlarge: the item's own execProc
            bool called = false;
            int r = c->eng->cvpdmCall(Engine::CVPDM_EXEC, 115, 0, &called);
            c->how = called && r ? 4 : -2; return r;
        }
    }
    c->how = -2; return 0;
}
bool pbCodeKnown(int g, int code) {
    switch (g) {
        case 109: return code == 0 || code == 1;
        case 110: return code >= 8 && code <= 11;
        case 111: return code == 18 || code == 19;
        case 115: return code == 101;
        case 116: return code == 2 || code == 3 || code == 4;
        case 117: return code == 5 || code == 6 || code == 100;
    }
    return false;
}
// The item Element's ViewBaseProduct, only when it is a live object with a viewUnified2 vtable.
void *pbView(Engine *eng, int g) {
    if (!eng->cvpdmConstructed()) return 0;
    typedef void *(*ge)(void *, unsigned);
    void *el = ((ge)((eng->vu() + OFF_getElement) | 1))((void *)(eng->vu() + 0x47FFF8), (unsigned)g);
    if (!el) return 0;
    void *v = *(void **)((char *)el + 4);
    if (!v) return 0;
    unsigned long vt = *(unsigned long *)v;
    return eng->inVu(vt) ? v : 0;
}
} // namespace

// Forwarded from InprocCamera::systemAction (camera_inproc.cpp). eng may be 0.
int runSystemAction(Engine *eng, int kind, const char *arg) {
    switch (kind) {
        case SYS_LAUNCH_APP: {
            // App-launch needs the Sony ABT world hand-off (ANDROID state) which is NOT yet verified
            // on device: openStockView("ALAUNCHER")+am-start DISPATCH (device log openView=0 am=0) but
            // the display/input hand-off never completes, so stepping OUR overlay back just dumps the
            // user into stock shooting with no launcher until the 60s hand-to-stock timeout (device
            // 2026-11-19, issue 5). handToStock_begin() ALSO suspends our present, so even the
            // "device-seal" toast never shows. => By DEFAULT do NOT hand to stock: report device-seal
            // so the menu shows a toast and the user STAYS in our UI (no drop to stock). The real
            // hand-off (handToStock + openView + ABT) is gated behind an explicit experimental marker
            // (A5K_LAUNCH_DIRECT env, or the /android/a5k/launch_direct file for the ptrace-inject path
            // where env cannot be set) until the ABT sequence is captured and wired.
            const char *comp = (arg && *arg) ? arg : OM_TWEAK_COMPONENT;
            const char *ld = getenv("A5K_LAUNCH_DIRECT");
            bool tryLaunch = (ld && *ld && *ld != '0') ||
                             (::access("/android/a5k/launch_direct", F_OK) == 0);
            if (!tryLaunch) {
                logf("action: launch-app %s -> device-seal (ABT world hand-off not wired; staying in UI)", comp);
                return SA_DEVICE_SEAL;                            // UI shows toast, NO drop to stock
            }
            if (eng) handToStock_begin(eng);                      // step our overlay back + release input
            int sv = eng ? eng->openStockView("ALAUNCHER") : 1;   // ScalarALauncher view (device-seal)
            int am = spawn_am_start(comp);
            logf("action: launch-app comp=%s openView=%d am=%d (DIRECT gated)", comp, sv, am);
            // am spawned = we did something, but the WORLD hand-off (ABT) is unverified -> device-seal.
            return SA_DEVICE_SEAL;
        }
        case SYS_MODEL_EXEC: {
            // AIRPLANE toggle -- STATIC RE-PROVEN WRITE (2026-11-18, re/menu/app_launch_and_actions.md
            // sec.2.2 + re/scalar/settings_readwrite_full.md). The stock AirplaneMode menu item is a
            // CmnViewProcessDataMgr GROUP setting: settings_tree.txt `AirplaneMode 13=181` and the
            // `13=` field is the data-mgr eventId (PROVEN: Flash 13=8, DRO 13=24, Metering 13=22,
            // Drive 13=7, Focus 13=13, ExpComp 13=20 all match the disassembled Wrapper getters that
            // call mgr->vtable[3](mgr, eventId, &raw)). Leaf raws: On=`15=0`, Off=`15=1`. So the
            // airplane toggle write == cvpdmGroupWrite(181, raw) -- the SAME proven route-B W1 path
            // metering/drive/focus-area already use, read-back guarded. RAM/engine state (the engine
            // persists it exactly as the stock menu toggle does = "menu-write equivalent", NOT a raw
            // Backup/flash write) -> brick-0, safe action (CLAUDE.md sec.1 airplane = safe set). This
            // is a toggle (the action carries no value): read group 181, flip, write, read-back.
            if (eng && eng->ok() && arg && strstr(arg, "AIRPLANE")) {
                int cur = -1;
                if (eng->cvpdmGroupRead(181, &cur)) {
                    int nv = (cur == 0) ? 1 : 0;            // flip: raw 0 = ON, raw 1 = OFF
                    eng->cvpdmGroupWrite(181, nv);
                    usleep(200 * 1000);                     // let the appFw pump apply
                    int rb = -1;
                    bool ok = eng->cvpdmGroupRead(181, &rb) && rb == nv;
                    logf("action: airplane toggle group181 raw %d->%d read-back %d => %s",
                         cur, nv, rb, ok ? (nv == 0 ? "ON" : "OFF") : "device-seal(no read-back)");
                    return ok ? SA_DONE : SA_DEVICE_SEAL;
                }
                logf("action: airplane group181 read failed (CVPDM not constructed?) -> device-seal");
                return SA_DEVICE_SEAL;
            }
            // Other stock toggles: the exact `cmd`/eventId is still device-seal (not yet RE'd); we do
            // NOT fire a guessed cmd (that could nudge engine state) -> report staged.
            logf("action: model-exec %s -> cmd device-seal (no blind enqueue)", arg ? arg : "?");
            return SA_DEVICE_SEAL;
        }
        case SYS_OPEN_VIEW: {
            // arg = full stock view id ("view/SETUP_CUSTOM_FUNCTION"); a bare id gets the prefix (bare
            // names open nothing, menu/0011 s6).
            if (!arg || !*arg) return SA_UNSUPPORTED;
            char id[64];
            if (strncmp(arg, "view/", 5)) snprintf(id, sizeof id, "view/%s", arg);
            else snprintf(id, sizeof id, "%s", arg);
            if (eng) handToStock_begin(eng);        // step our overlay back + release input so the view shows
            int r = eng ? eng->openStockView(id) : 1;
            logf("action: open-view %s -> %s", id, r == 0 ? "dispatched" : "device-seal");
            if (r != 0 && eng) handToStock_cancel();
            return r == 0 ? SA_DONE : SA_DEVICE_SEAL;
        }
        case SYS_STOCK_ITEM: {
            // The stock item itself: CmnViewProcessDataMgr::execProc(group) -- what the stock menu runs
            // when the item is pressed (its Element opens the item's own view with its boot element, or
            // runs the item's own handler: e.g. FaceRegistration, Introduction, ApplicationList).
            // menu/0012 s2. Enqueue-class call; the stock screen confirms destructive items itself.
            int g = arg ? atoi(arg) : -1;
            const bool checkedPicker = g == 29 || g == 32;
            if (!eng || !eng->ok() || g < 0 || g > 0xE3)
                return checkedPicker ? SA_NOT_AVAILABLE : SA_UNSUPPORTED;
            if (checkedPicker) {
                bool disableKnown = false, greyKnown = false;
                const int disabled = eng->cvpdmCall(Engine::CVPDM_DIS, g, 0, &disableKnown);
                const int grey = eng->cvpdmCall(Engine::CVPDM_GREY, g, 0, &greyKnown);
                if (!disableKnown || !greyKnown || disabled || grey) return SA_NOT_AVAILABLE;
            }
            if (g == 145 && !stockFormatReady()) {
                logf("action: Format waiting for the guard and ownership checker to release the card");
                return SA_NOT_AVAILABLE;
            }
            // Send to Computer, View on TV and Focus Magnifier close to shooting. The full-screen pickers
            // do so when a value is confirmed (measured in stock, menu/0012 s8).
            const bool picker = g == 193 /*Shoot Mode*/ || g == 7 /*Drive*/ || g == 187 /*Focus Area*/ ||
                                g == 23 /*White Balance*/ || g == 25 /*Creative Style*/ ||
                                g == 26 /*Picture Effect*/ || g == 31 /*Smile/Face Det.*/ ||
                                g == 29 /*Lock-on AF*/ || g == 32 /*Soft Skin*/;
            handToStock_begin(eng, g == 174 || g == 175 || g == 184 ? EXIT_SHOOTING : picker ? EXIT_PICKER : EXIT_MENU);
            // On the view thread, like the stock menu (menu/0012 s3.8: Send to Computer / View on TV
            // called from our thread hung at "checking the image database file"). Direct call only
            // when the view thread cannot take it.
            struct Ex { Engine *eng; int g; bool called; };
            Ex ex = { eng, g, false };
            int r = 0, vr = callOnViewThread(eng, [](void *a) -> int {
                Ex *e = (Ex *)a; return e->eng->cvpdmCall(Engine::CVPDM_EXEC, e->g, 0, &e->called); }, &ex, sizeof ex, &r);
            const char *how = "view thread";
            if (vr == VT_NOT_RUN) { how = "direct (view thread unavailable)"; r = eng->cvpdmCall(Engine::CVPDM_EXEC, g, 0, &ex.called); }
            else if (vr == VT_IN_PROGRESS) { logf("action: stock item group %d execProc still running on the view thread", g); return SA_DONE; }
            else if (vr != VT_RAN) {
                logf("action: stock item group %d waiting for the view thread", g);
                handToStock_cancel();
                return SA_NOT_AVAILABLE;
            }
            bool called = ex.called;
            logf("action: stock item group %d execProc -> %d%s [%s]", g, r, called ? "" : " (not called)", how);
            if (!called || r == 0) {
                handToStock_cancel();
                return called || checkedPicker ? SA_NOT_AVAILABLE : SA_UNSUPPORTED;
            }
            return SA_DONE;
        }
        case uicore::SYS_FOCUS_VIEW: {
            if (!eng || !eng->ok() || !arg) return SA_NOT_AVAILABLE;
            int r = 0;
            if (!strcmp(arg, "review-end")) return eng->modelExec0("@M00F", 9) == 0 ? SA_DONE : SA_NOT_AVAILABLE;
            if (!strcmp(arg, "magnifier")) {
                const int g = 184;
                bool known = false;
                if (eng->cvpdmCall(Engine::CVPDM_GREY, g, 0, &known) || !known) return SA_NOT_AVAILABLE;
                const int vr = callOnViewThread(eng, [](void *a) -> int {
                    bool called = false; const int ok = (*(Engine **)a)->cvpdmCall(Engine::CVPDM_EXEC, 184, 0, &called);
                    return called && ok; }, &eng, sizeof eng, &r);
                logf("action: focus magnifier, view thread %d ret %d", vr, r);
                return vr == VT_RAN && r ? SA_DONE : SA_NOT_AVAILABLE;
            }
            // The stock list opens the same view after Zone (raw 11) or Flexible Spot (4) was confirmed.
            int area = 0;
            if (!eng->readModelParam("@M00B", 24, 0x155, &area) || (area != 4 && area != 11)) return SA_NOT_AVAILABLE;
            r = eng->openStockView("view/FOCUSAREA_C", area == 11 ? 7 : 6);
            logf("action: AF frame placing for area %d -> %d", area, r);
            return r == 0 ? SA_DONE : SA_NOT_AVAILABLE;
        }
        case uicore::SYS_END_CARD_SESSION:
            return requestFormatDetach() ? SA_DONE : SA_NOT_AVAILABLE;
        case uicore::SYS_USB_STORAGE:
            if (!arg || (strcmp(arg, "auto") && strcmp(arg, "msc"))) return SA_UNSUPPORTED;
            return requestUsbStorage(eng, !strcmp(arg, "auto") ? 1 : 2) ? SA_DONE : SA_NOT_AVAILABLE;
        case SYS_STOCK_PB: {
            // Menu rows supply group:code. A gallery request appends mode:group:item.
            int g = -1, code = -1, mode = -1, folder = 0, item = 0;
            int fields = arg ? sscanf(arg, "%d:%d:%d:%d:%d", &g, &code, &mode, &folder, &item) : 0;
            bool gallery = fields == 5 && mode >= 0 && mode <= 2 && folder > 0 && item > 0;
            bool single = gallery && g == 0 && code == 0;
            if (!eng || !eng->ok() || !(single || pbCodeKnown(g, code)) || (fields != 2 && !gallery))
                return SA_UNSUPPORTED;
            if (gallery) {
                int prep = browserPrepare(eng, logf, stockPlaybackViewMode(eng) == mode ? -1 : mode, uicore::beat);
                if (prep < 0) return SA_NOT_AVAILABLE;
                if (galleryFocus(eng, mode, folder, item, prep == 0)) return SA_NOT_AVAILABLE;
                uicore::beat();
            }
            bool okg = false;
            int grey = single ? 0 : eng->cvpdmCall(Engine::CVPDM_GREY, g, 0, &okg);
            // The stock menu refuses a greyed item with its caution (menu/0013 s2) -- same here.
            if (okg && grey) {
                logf("action: pb list group %d code %d -> greyed in stock", g, code);
                return SA_NOT_AVAILABLE;
            }
            if (single) {
                handToStock_begin(eng);
                handToStock_expectPosition(folder, item);
                if (eng->openStockView("view/SINGLEPB") == 0) return SA_DONE;
                handToStock_cancel();
                return SA_NOT_AVAILABLE;
            }
            void *view = pbView(eng, g);
            if (!view) { logf("action: pb list group %d: no live Element view", g); return SA_UNSUPPORTED; }
            handToStock_begin(eng);
            if (gallery) handToStock_expectPosition(folder, item);
            PbCall pc = { eng, view, code, -3 };
            int r = 0, vr = callOnViewThread(eng, pbOnView, &pc, sizeof pc, &r);
            if (vr == VT_IN_PROGRESS) { logf("action: pb list group %d code %d still running on the view thread", g, code); return SA_DONE; }
            if (vr != VT_RAN) {   // the view thread did not take it: never open views from our own thread
                logf("action: pb list group %d code %d -> view thread unavailable (%d)", g, code, vr);
                handToStock_cancel();
                return vr == VT_BUSY ? SA_NOT_AVAILABLE : SA_UNSUPPORTED;
            }
            static const char *hows[] = { "openPlayback", "image-index option", "setInitForPlay+openPlayback", "print-setting option", "execProc" };
            logf("action: pb list group %d code %d view %p -> %s ret %d", g, code, view,
                 pc.how >= 0 && pc.how <= 4 ? hows[pc.how] : "refused", r);
            if (pc.how < 0) { handToStock_cancel(); return SA_UNSUPPORTED; }
            return SA_DONE;
        }
        default:
            return SA_UNSUPPORTED;
    }
}

} // namespace a5kinproc
