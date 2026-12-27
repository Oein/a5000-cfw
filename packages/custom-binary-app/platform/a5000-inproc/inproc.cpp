// a5000 route-(b) in-process entry: THE custom uicore UI running inside im.elf.
//
// Loaded into im.elf by the stock loader via /setting/env.txt LD_PRELOAD
// (TRACKB_INPROCESS.md §17, a5kpreload path -- NO ptrace, every cold boot,
// reversible by deleting the /setting files). The constructor self-gates to
// im.elf (the preload maps into every init child) and spawns a detached worker
// so the engine's main thread is never blocked.
//
// The worker wires uicore's platform-agnostic App to the in-process backends:
//   Display  = OSD double-buffer blit (display_osd.cpp, RGBA8888 -> RGBA4444)
//   Input    = /dev/input/event0 (input_event0.cpp) + a5000 keymap (data)
//   Camera   = getModelInfo READ / aspect-vtable SET (camera_inproc.cpp)
//   Clock/Log= generic libc (reused a5000 sys)
// then suppresses the stock UI (gate 2b, §15, detach-reversible) so OUR OSD owns
// the panel, and runs the uicore loop. On loop end it restores the stock gate.
//
// RAM-only. No flash writes. Reboot (or deleting the /setting files) restores
// pure stock -> brick risk 0, recovery invariant intact.
#include "uicore/app.h"
#include "uicore/platform.h"
#include "uicore/log.h"
#include "engine.h"
#include "cautions.h"
#include "stock_ops.h"
#include "resync.h"
#include "emunand_session.h"
#include "../../usb/remote_panel.h"
#include <errno.h>

#include <pthread.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>

// ---- backend factories (this backend) ----
namespace a5kinproc {
void runApplyTest(uicore::CameraControl *cam, Engine *eng, int aspProbe);
void runFocusTest(uicore::CameraControl *cam, Engine *eng);   // focus SET self-test (marker /android/a5k/focustest)
uicore::Display       *createOsdDisplay();
uicore::Display       *createRigelDisplay(Engine *eng);       // A5K_UI_RIGEL=1: Rigel/GPU backend (fail-safe)
uicore::Display       *createVdfDisplay(Engine *eng);         // A5K_UI_VDF=1: stock VDF OSD present (sub_5D99D0 replica)
uicore::Display       *createFbcDisplay(Engine *eng);         // A5K_UI_FBC=1: stock FbContainer/UpdateManager OSD present (general path)
void                   rigelVdfProbe(Engine *eng);            // RE probe: dump stock FbContainer->VDF OSD state
void                   handToStock_end();                     // force-resume our overlay if we quit mid hand-off
void                   stockShooting_begin(Engine *eng);      // route-b: hand shooting (live-view/OSD+input) to stock
void                   stockShooting_end();                   // route-b: re-engage our UI (menu)
void                   setOurScreenOpen(bool open);           // display_rigel.cpp: read by the capture hold
bool                   stockOwnsScreen();
uicore::Input         *createCreateEventInput(Engine *eng);   // §21 engine-input hook
uicore::CameraControl *createInprocCamera(Engine *eng, bool replacement);
void                   startDebugChannel(uicore::CameraControl *cam, Engine *eng);   // no-op unless A5K_DEBUG
void                   stopDebugChannel();
void                   handToStock_forceReleaseInput();      // release key claim without touching native hooks
void                   setPlaybackStopPredicate(bool (*stopping)());
uicore::Media         *createInprocMedia(Engine *eng);        // M3 playback: DCF card gallery
}
// ---- reused a5000 platform pieces (data + generic sys) ----
namespace a5000 {
const uicore::Binding *bindings(int *count);
uicore::Clock *createClock();
uicore::Log   *createLog(const char *path);
uicore::ShootKeymapStore *createKeymapStore(const char *path, const char *legacy);
}

namespace {

// Production log path. /android/<...> is the RAM tmpfs that s_start_android.sh
// mounts; it is RAM-only (no flash wear, brick-safe) and -- unlike /setting/a5k,
// whose directory does not exist unless the autostart created it -- is reliably
// writable from im.elf for BOTH the LD_PRELOAD and the manual-ptrace-inject path
// (the minimal inj.so proved /android/a5k writable on device + emulator). The
// worker mkdir()s the directory before opening, so a bare manual inject also logs.
const char *LOG_PATH   = "/android/a5k/ui.log";
const char *LOG_DIR    = "/android/a5k";

enum { SHUTDOWN_REQUESTED = 1, WORKER_EXITED = 2 };
unsigned workerState;

bool shutdownRequested() {
    return (__sync_fetch_and_or(&workerState, 0) & SHUTDOWN_REQUESTED) != 0;
}

struct PublishWorkerExit {
    ~PublishWorkerExit() { a5kinproc::earlyHoldEnd(); __sync_fetch_and_or(&workerState, WORKER_EXITED); }
};

pthread_mutex_t panelLock = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t panelDone = PTHREAD_COND_INITIALIZER;
bool panelRunning = false;
int panelInput = -1;
bool panelExecuting = false;
int panelResult = -EAGAIN;

void panelTick(uicore::App &app) {
    pthread_mutex_lock(&panelLock);
    int input = panelInput;
    if (input < 0 || shutdownRequested()) {
        pthread_mutex_unlock(&panelLock);
        return;
    }
    panelExecuting = true;
    pthread_mutex_unlock(&panelLock);

    static const uicore::Action actions[] = {
        uicore::ACT_NONE, uicore::ACT_MENU, uicore::ACT_NAV_UP, uicore::ACT_NAV_DOWN,
        uicore::ACT_NAV_LEFT, uicore::ACT_NAV_RIGHT, uicore::ACT_CONFIRM, uicore::ACT_BACK
    };
    char guard[256];
    FILE *status = fopen("/proc/a5k_emunand", "r");
    bool up = status && fgets(guard, sizeof guard, status) &&
              strncmp(guard, "state=UP sub=- ", 15) == 0;
    if (status) fclose(status);
    int result = -EPERM;
    if (up) {
        // Keep the stock USB view and its input ownership. The host can
        // navigate the CFW drawing surface while the USB view is in front.
        if (app.remotePanel(actions[input], A5K_PANEL_TEMP, !a5kinproc::stockOwnsScreen())) {
            result = rename(A5K_PANEL_TEMP, A5K_PANEL_FRAME) == 0 ? 0 : -EIO;
        }
        unlink(A5K_PANEL_TEMP);
    }
    pthread_mutex_lock(&panelLock);
    panelResult = result;
    panelInput = -1;
    panelExecuting = false;
    pthread_cond_signal(&panelDone);
    pthread_mutex_unlock(&panelLock);
}

int env_int(const char *name, int def) {
    const char *v = getenv(name);
    if (!v || !*v) return def;
    return (int)strtol(v, 0, 0);
}

// Resolve the baked-asset directory WITHOUT relying on env. The manual ptrace-inject
// path (the real-device deploy) does not propagate env into im.elf, so A5K_UI_ASSETS
// is typically unset there; without a default the UI silently falls back to the built-in
// 5x7 font. Probe A5K_UI_ASSETS first, then the two fixed on-device locations (the SD card
// A5K/ dir, and the RAM tmpfs the inject path can push to) -- never the internal NAND /setting,
// using icons.bin as the marker. Returns a static path or 0 (then uicore uses the 5x7
// fallback, which is now X0.75 pre-squeezed so it still fits the panel).
const char *resolve_assets_dir() {
    static const char *cands[] = {
        0,                          // [0] replaced by env below
        "/android/mnt/sdcard/A5K/assets",   // removable SD card (persistent home for our files)
        "/android/a5k/assets",              // RAM tmpfs (pushed per session)
    };
    cands[0] = getenv("A5K_UI_ASSETS");
    for (unsigned i = 0; i < sizeof cands / sizeof cands[0]; i++) {
        const char *d = cands[i];
        if (!d || !*d) continue;
        char marker[256];
        snprintf(marker, sizeof marker, "%s/icons.bin", d);
        if (access(marker, R_OK) == 0) return cands[i];
    }
    return 0;
}

void comm_of_self(char *o, int n) {
    o[0] = 0;
    /* process (main-thread) comm, so manual ptrace-inject into any thread also
     * self-gates correctly (not the hijacked thread's name). */
    char path[32]; snprintf(path, sizeof path, "/proc/%d/comm", (int)getpid());
    int fd = open(path, O_RDONLY); if (fd < 0) return;
    int r = read(fd, o, n - 1); close(fd); if (r < 0) r = 0;
    while (r && (o[r-1] == '\n' || o[r-1] == ' ')) r--;
    o[r] = 0;
}

void wait_osd_on() {
    for (int i = 0; i < 1500 && !shutdownRequested(); i++) {    // up to ~150 s
        int s = a5kinproc::osd_on();
        if (s == 1) return;
        if (s < 0 && i > 100) return;
        struct timespec t = { 0, 100 * 1000000L }; nanosleep(&t, 0);
    }
}

// route-b stock-shooting passthrough hook: the uicore App calls this (plat.setStockShooting)
// when the screen stack enters (on=true -> stock OSD + input) / leaves (on=false -> our UI) the
// shooting root. Bridges to the platform hand-to-stock primitive with the resolved engine.
static a5kinproc::Engine *g_hookEng = 0;
static void setStockShootingHook(bool on) {
    if (!g_hookEng) return;
    if (on) a5kinproc::stockShooting_begin(g_hookEng);
    else    a5kinproc::stockShooting_end();
}

// Hide the engine's face frames while a screen of ours covers the live view. The stock shooting view
// turns them on whenever it comes back from a stock screen, so the state is set again shortly after that.
static void coverLiveViewHook(bool shooting) {
    a5kinproc::setOurScreenOpen(!shooting);                     // a menu of ours ends the capture hold
    static bool shown = true;
    static long backAt = 0;                                     // when the stock shooting view came back, 0 = not waiting
    if (!g_hookEng) return;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    long now = ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
    static long ours = 0, sent = 0;                             // a screen of ours let the engine draw them: keep hiding for 2.5 s
    if (a5kinproc::g_liveFramesOn) { a5kinproc::g_liveFramesOn = 0; shown = true; ours = now; }
    if (a5kinproc::stockOwnsScreen()) { shown = true; backAt = now; return; }
    if (backAt && now - backAt < 700) return;
    backAt = 0;
    if (ours && now - ours > 2500) ours = 0;
    if (ours && !shooting && now - sent >= 250) { shown = true; sent = now; }
    if (shooting == shown) return;
    if (g_hookEng->setLiveFrames(shooting)) shown = shooting;
    if (!ours) uicore::logf("inproc: face frames %s", shooting ? "on" : "off");
}

void *worker(void *) {
    PublishWorkerExit publishExit;
    { int fd = ::open("/android/a5k/ctor_ran", O_WRONLY|O_CREAT|O_APPEND, 0644);
      if (fd>=0){ ::write(fd,"worker enter\n",13); ::close(fd);} }   // DIAGNOSTIC §8.8
    wait_osd_on();
    if (shutdownRequested()) return 0;
    { int fd = ::open("/android/a5k/ctor_ran", O_WRONLY|O_CREAT|O_APPEND, 0644);
      if (fd>=0){ ::write(fd,"past wait_osd_on\n",17); ::close(fd);} }   // DIAGNOSTIC §8.8

    // Resolve im.elf internals (libObj / viewUnified2 bases, per-boot).
    static a5kinproc::Engine eng;
    for (int i = 0; i < 20 && !shutdownRequested() && !eng.resolve(); i++) {
        struct timespec t = { 0, 200 * 1000000L }; nanosleep(&t, 0);
    }
    if (shutdownRequested()) return 0;
    mkdir("/android", 0777);        // RAM tmpfs; harmless (EEXIST) if already there
    mkdir(LOG_DIR, 0777);           // ensure the log dir exists for a bare manual inject
    uicore::Log *log = a5000::createLog(LOG_PATH);
    uicore::log_set(log);
    if (!eng.ok()) { uicore::logf("inproc: engine symbols NOT resolved -> abort (stock untouched)"); return 0; }
    uicore::logf("inproc: engine resolved libObj=0x%lx vu=0x%lx", eng.libObj(), eng.vu());
    // emuNAND: if the launcher reloaded the settings store and no resync is recorded (a5kresync.so
    // absent, still waiting or failed), watch on a background thread and re-initialise the engine
    // from the store as soon as the camera shows a shooting screen (docs/RE/settings/0005, 0006 §6).
    // Our setting writes are refused until then (groupSetChecked). No-op without the reload marker.
    if (!shutdownRequested()) a5kinproc::startResyncWatcher(&eng, uicore::logf);
    char comm[32];
    comm_of_self(comm, sizeof comm);
    const bool replacement = strcmp(comm, "engine_host") == 0;
    if (replacement && !shutdownRequested())
        a5kinproc::repairReplacementClockZone(&eng, uicore::logf);

    // RE probe (file-gated; writes persistent /setting/rprobe.log). Read-only dump
    // of the stock FbContainer -> VDF OSD scanout state, for the GPU/VDF present
    // RE. Does not touch the UI; returns to normal flow after.
    // Trigger: the tmpfs marker /android/a5k/rprobe, OR A5K_UI_PROBE=1 in env.txt
    // (persistent through the autostart reboot, where tmpfs markers do not survive).
    // The gen_struct_for_update call inside is further gated by /android/a5k/rprobe2
    // or A5K_UI_PROBE=2 (it can _assert_fail->abort if the element BMP is invalid).
    if (access("/android/a5k/rprobe", F_OK) == 0 || env_int("A5K_UI_PROBE", 0) >= 1) {
        uicore::logf("inproc: VDF/FbContainer probe (marker or A5K_UI_PROBE)");
        a5kinproc::rigelVdfProbe(&eng);
    }

    // Optional visible SET self-test (§18 image aspect). Off by default; enable with A5K_UI_SETTEST=1.
    // NOT RAM-only: the group write runs the stock Element, which stores the aspect in Backup
    // (settings/0004). It therefore toggles only between the a5000 menu's aspects (3:2 = 0,
    // 16:9 = 1) -- the old 2/4 values stored aspects the a5000 menu does not offer -- and reverts.
    if (env_int("A5K_UI_SETTEST", 0)) {
        int cur = -1;
        if (eng.cvpdmRead(&cur) && (cur == 0 || cur == 1)) {
            int nv = cur ? 0 : 1;
            uicore::logf("inproc: aspect self-test %d -> %d", cur, nv);
            eng.cvpdmWrite(nv);
            struct timespec t = { 2, 0 }; nanosleep(&t, 0);
            eng.cvpdmWrite(cur);            // revert
            uicore::logf("inproc: aspect self-test reverted to %d", cur);
        } else uicore::logf("inproc: aspect self-test skipped (global not bound)");
    }

    // Build the platform bundle.
    uicore::Platform plat;
    memset(&plat, 0, sizeof plat);
    // Display backend select (A5K_UI_RIGEL=1 -> Rigel/GPU compositor backend,
    // display_rigel.cpp; default/fallback -> software OSD blit, display_osd.cpp).
    // The Rigel backend is init()'d HERE so a failure (expected on stock fw --
    // see display_rigel.cpp: the in-proc libObj client cannot register an overlay
    // window) cleanly falls back to software with zero regression. The software
    // backend is init()'d below by the platform-main block (displayInited_ guards
    // against a double init of a backend already brought up here).
    bool displayInited = false;
    // A5K_UI_RIGEL=1 env, OR the /android/a5k/rigel marker file (the manual
    // ptrace-inject path does not propagate env into im.elf, same reason
    // resolve_assets_dir() probes fixed dirs -- the file lets the Rigel backend
    // be exercised by a bare inject on emulator or device).
    bool wantRigel = env_int("A5K_UI_RIGEL", 0) || access("/android/a5k/rigel", F_OK) == 0;
    if (wantRigel) {
        uicore::Display *rd = a5kinproc::createRigelDisplay(&eng);
        if (rd && rd->init()) {
            plat.display = rd;
            displayInited = true;
            uicore::logf("inproc: display backend = %s (Rigel requested)", rd->name());
        } else {
            if (rd) { rd->shutdown(); delete rd; }
            uicore::logf("inproc: Rigel requested but init failed -> software OSD fallback");
        }
    }
    // VDF OSD present backend -- DETOUR-AND-SWAP (the DEFAULT route-b present path):
    // utilGetMemory -> own 16bpp OSD buffer; present() fills it; a hook on the stock
    // vdf_if_port_send_update swaps the panel-OSD record's phys to our buffer so the
    // STOCK submit (correct OSD-pin context) carries our pixels -- VDF composites them
    // over the live-view YUV plane. DEFAULT ON (A5K_UI_VDF defaults to 1); force the
    // old software /dev/mem OSD blit with A5K_UI_SOFT=1 or the /android/a5k/soft
    // marker (comparison/safety). On ANY VDF init failure it cleanly falls back to
    // the software blit below (zero regression, brick risk 0). NOTE: double-buffering
    // is not applied yet, so fast value changes may tear -- known limitation.
    bool softForce = env_int("A5K_UI_SOFT", 0) || access("/android/a5k/soft", F_OK) == 0;
    bool wantVdf = !plat.display && !softForce && env_int("A5K_UI_VDF", 1) != 0;
    if (wantVdf) {
        // NOTE: VDF detour-and-swap MODE must NOT suppress stock draw -- the hook
        // only fires while the stock OSD present keeps submitting (we swap its
        // record's buffer to ours). So no suppressStock here, and the later
        // suppression block is skipped for the vdf-inproc backend.
        uicore::Display *vd = a5kinproc::takeHeldDisplay();   // on the panel since before the stock view opened
        const bool held = vd != 0;
        if (!vd) vd = a5kinproc::createVdfDisplay(&eng);
        if (held || (vd && vd->init())) {
            plat.display = vd;
            displayInited = true;
            uicore::logf("inproc: display backend = %s (VDF requested)", vd->name());
        } else {
            if (vd) { vd->shutdown(); delete vd; }
            uicore::logf("inproc: VDF requested but init failed -> software OSD fallback");
        }
    }
    // FbContainer/UpdateManager OSD present backend (the GENERAL stock OSD path:
    // FbContainer panel element -> gen_struct_for_update -> UpdateManager::send).
    // Gated by A5K_UI_FBC / /android/a5k/fbc; engages only when the stock panel
    // compositor has a bound buffer (real-device/live-view), else software fallback.
    bool wantFbc = !plat.display &&
                   (env_int("A5K_UI_FBC", 0) || access("/android/a5k/fbc", F_OK) == 0);
    if (wantFbc) {
        if (eng.ok() && eng.suppressStock())
            uicore::logf("inproc: stock-draw suppressed for FBC backend");
        uicore::Display *fd = a5kinproc::createFbcDisplay(&eng);
        if (fd && fd->init()) {
            plat.display = fd;
            displayInited = true;
            uicore::logf("inproc: display backend = %s (FBC requested)", fd->name());
        } else {
            if (fd) { fd->shutdown(); delete fd; }
            eng.restoreStock();
            uicore::logf("inproc: FBC requested but init failed -> software OSD fallback");
        }
    }
    if (!plat.display) {
        plat.display = a5kinproc::createOsdDisplay();
        uicore::logf("inproc: display backend = %s", plat.display->name());
    }
    plat.input   = a5kinproc::createCreateEventInput(&eng);   // live keys via createEvent hook
    plat.camera  = a5kinproc::createInprocCamera(&eng, replacement);
    if (replacement) a5kinproc::setPlaybackStopPredicate(shutdownRequested);
    plat.media   = a5kinproc::createInprocMedia(&eng);        // M3 playback gallery (DCF card)
    if (shutdownRequested()) {
        delete plat.media;
        return 0;
    }

    // Optional apply-path self-test (A5K_UI_APPLYTEST=1): drives the generic applySetting() path
    // (uicore/apply.h conversion table) and logs result + engine read-back. Reversible, RAM-only.
    // A5K_UI_ASPPROBE=<v> additionally writes that raw internal aspect value (probe only), then reverts.
    if (env_int("A5K_UI_APPLYTEST", 0)) a5kinproc::runApplyTest(plat.camera, &eng, env_int("A5K_UI_ASPPROBE", 0));
    // Focus-mode SET self-test (issue-(1) device proof): toggles AF<->MF via setSetting and
    // logs the group-13 read-back, then reverts. Env OR the tmpfs marker (inject path has no
    // env), so a bare manual inject can prove the SET->engine route. RAM-only, reversible.
    if (env_int("A5K_UI_FOCUSTEST", 0) || access("/android/a5k/focustest", F_OK) == 0)
        a5kinproc::runFocusTest(plat.camera, &eng);
    plat.clock   = a5000::createClock();
    plat.log     = log;
    plat.storage = 0;
    plat.keymapStore = a5000::createKeymapStore("/android/mnt/sdcard/A5K/keymap.cfg",
                                                     "/android/mnt/sdcard/A5K/keymap.conf");   // persistent Custom Key map: SD card, never the internal NAND
    plat.bindings = a5000::bindings(&plat.bindingCount);
    // Stock-shooting passthrough is OPT-IN (env A5K_STOCK_SHOOTING or /android/a5k/stock_shooting):
    // default = OUR UI draws both the shooting OSD and the menu (user: "osd도 우리껄 써"), made
    // responsive by Path A (A5K_VDF_PATHA / vdf_patha marker). With the marker set instead,
    // shooting hands off to the stock Sony OSD and our UI shows only for the MENU.
    g_hookEng = &eng;
    bool wantStockShooting = env_int("A5K_STOCK_SHOOTING", 0) ||
                             access("/android/a5k/stock_shooting", F_OK) == 0;
    plat.setStockShooting = wantStockShooting ? &setStockShootingHook : 0;
    plat.coverLiveView = wantStockShooting ? 0 : &coverLiveViewHook;
    uicore::logf("inproc: shooting OSD = %s", wantStockShooting ? "STOCK (passthrough; our UI = menu only)" : "OURS (Path A full-rate)");

    // Platform main owns display/input init (App::init only drives camera).
    // Skip if the backend was already brought up by the A5K_UI_RIGEL select above.
    if (!displayInited && !plat.display->init()) { uicore::logf("inproc: display init FAILED -> abort"); return 0; }
    plat.input->init();

    uicore::Options opt;
    memset(&opt, 0, sizeof opt);
    opt.shotPath   = "/android/a5k/ui_shot.ppm";   // RAM tmpfs (debug screenshot; never the internal NAND)
    opt.allowWrite = false;
    opt.frameMs    = env_int("A5K_UI_FRAME_MS", 66);   // ~15 fps
    opt.runSeconds = env_int("A5K_UI_SECS", 0);        // 0 = until reboot
    opt.assetsDir  = resolve_assets_dir();             // env OR fixed on-device dirs (no env needed)
    uicore::logf("inproc: assets dir = %s", opt.assetsDir ? opt.assetsDir : "(none -> 5x7 fallback)");
    opt.testScreen = env_int("A5K_UI_TEST", 0) != 0;

    uicore::App *app = new uicore::App();
    if (!app->init(opt, plat)) {
        uicore::logf("inproc: app init FAILED");
        delete app;
        return 0;
    }
    if (!shutdownRequested()) a5kinproc::startUsbStorage(&eng);
    if (!shutdownRequested()) a5kinproc::startDebugChannel(plat.camera, &eng);

    // Own the panel: suppress the stock UI draw (reversible gate 2b). Suppression
    // is ON by default -- it MUST be, because env vars do not propagate to im.elf
    // via ptrace inject, so the production default must stand on its own.
    // A5K_UI_NOSUPPRESS=1 skips it (diagnostic, LD_PRELOAD path only).
    bool vdfBackend = plat.display && plat.display->name() &&
                      strcmp(plat.display->name(), "vdf-inproc") == 0;
    if (vdfBackend) {
        uicore::logf("inproc: suppression SKIPPED (VDF detour-and-swap needs stock present firing)");
    } else if (env_int("A5K_UI_NOSUPPRESS", 0)) {
        uicore::logf("inproc: suppression SKIPPED (A5K_UI_NOSUPPRESS=1)");
    } else if (!shutdownRequested()) {
        if (eng.suppressStock()) uicore::logf("inproc: stock draw suppressed (gate 2b @0x66D442)");
        else uicore::logf("inproc: stock suppression FAILED (UI still drawn over stock)");
    }

    uicore::logf("inproc: uicore UI running (frameMs=%d secs=%d assets=%s)",
                 opt.frameMs, opt.runSeconds, opt.assetsDir ? opt.assetsDir : "builtin");

    // Diagnostic: open the playback gallery at startup (A5K_UI_PLAYBACK=1). Mirrors the
    // shooting-OSD ACT_PLAYBACK route (pushScreen(createPlaybackScreen())) without relying
    // on the emulator PLAY-key path, so the M3 gallery can be screendump-verified. Off by
    // default; production opens playback from the real PLAY button.
    if (!shutdownRequested() && env_int("A5K_UI_PLAYBACK", 0)) {
        app->injectAction(uicore::ACT_PLAYBACK, 1);
        uicore::logf("inproc: A5K_UI_PLAYBACK=1 -> opened playback gallery");
    }
    pthread_mutex_lock(&panelLock);
    panelRunning = !shutdownRequested();
    pthread_mutex_unlock(&panelLock);
    app->run(panelTick, replacement ? shutdownRequested : 0);
    pthread_mutex_lock(&panelLock);
    panelRunning = false;
    panelInput = -1;
    panelResult = -ENODEV;
    pthread_cond_signal(&panelDone);
    pthread_mutex_unlock(&panelLock);
    unlink(A5K_PANEL_FRAME);

    if (shutdownRequested()) {
        // Native UPM owns the terminal lifecycle. Keep the display buffers and
        // USB storage gates installed while the native participants suspend.
        a5kinproc::handToStock_forceReleaseInput();
        a5kinproc::stopDebugChannel();
        plat.camera->disconnect();   // drains menu preparation and closes only the UI's SDCom client
        delete app;          // screens release their references to gallery images
        delete plat.media;   // cancels and joins any outstanding gallery load
        uicore::logf("inproc: terminal shutdown drained UI and gallery");
        return 0;
    }

    // Loop ended (runSeconds OR the /android/a5k/stop teardown file) -> restore the
    // stock UI + input hook (reversibility). Remove the stop file so a freshly
    // injected a5kinproc.so is not immediately torn down by a stale flag.
    a5kinproc::stopDebugChannel();
    a5kinproc::stopUsbStorage(&eng);
    a5kinproc::handToStock_end();             // force-resume if we quit mid hand-off (restores present state)
    eng.restoreStock();
    if (plat.input) plat.input->shutdown();   // unpatch createEvent hook
    // CRITICAL for no-reboot re-inject: tear the DISPLAY down too, so VdfDisplay::shutdown()
    // uninstalls the vdf_if detour hook (vh_uninstall) and unmaps its buffers. Omitting this
    // leaked the stock-submit hook across injects and corrupted the next instance (dead input
    // poll / init not re-running) -- the symptom that forced a reboot. display/0005 §8.8.
    if (plat.display) { plat.display->shutdown(); delete plat.display; plat.display = 0; }
    delete app;
    delete plat.media;                      // the gallery's DCF index is owned by this injection
    unlink("/android/a5k/stop");
    uicore::logf("inproc: loop ended, stock gate + input hook restored (stop file cleared)");
    return 0;
}

} // namespace

extern "C" int a5k_remote_panel(unsigned input) {
    if (input >= A5K_PANEL_INPUT_COUNT) return -EINVAL;
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 1;

    pthread_mutex_lock(&panelLock);
    int result = -ENODEV;
    if (panelRunning && !shutdownRequested()) {
        if (panelInput >= 0) {
            result = -EBUSY;
        } else {
            panelInput = input;
            int wait = 0;
            while (panelInput >= 0 && wait == 0)
                wait = pthread_cond_timedwait(&panelDone, &panelLock, &deadline);
            if (panelInput < 0) {
                result = panelResult;
            } else {
                if (!panelExecuting) panelInput = -1;
                result = -ETIMEDOUT;
            }
        }
    }
    pthread_mutex_unlock(&panelLock);
    return result;
}

extern "C" __attribute__((visibility("default")))
int a5k_ui_quiesce_v1(void) {
    // Called only after the launcher admits native terminal shutdown. The
    // launcher polls with a deadline while the UI thread drains its work.
    a5kinproc::g_powerOff = 1;
    return (__sync_fetch_and_or(&workerState, SHUTDOWN_REQUESTED) & WORKER_EXITED) != 0;
}


// Nonzero once a Mass Storage start cannot export the mounted card. The im.elf-free host starts
// the stock USB services only then.
extern "C" __attribute__((visibility("default")))
int a5k_ui_usb_storage_gate_v1(void) {
    return a5kinproc::usbStorageGateHeld();
}

// The card's image database needs a repair: our screen asks the user (stock opens view/AUTOREPAIR).
extern "C" __attribute__((visibility("default")))
int a5k_ui_media_repair_v1(void) {
    a5kinproc::requestOp(uicore::OP_REPAIR_AUTO);
    return 0;
}

extern "C" __attribute__((visibility("default")))
int a5k_ui_start_v1(void) {
    static int started;
    if (__sync_lock_test_and_set(&started, 1)) return 0;
    pthread_t t;
    int rc = pthread_create(&t, 0, worker, 0);
    { int fd = ::open("/android/a5k/ctor_ran", O_WRONLY|O_CREAT|O_APPEND, 0644);
      if (fd>=0){ char b[40]; int n=snprintf(b,sizeof b,"pthread_create rc=%d\n",rc); ::write(fd,b,n); ::close(fd);} }
    if (rc == 0) pthread_detach(t);
    if (rc != 0) __sync_lock_release(&started);
    return rc;
}

__attribute__((constructor))
static void a5kinproc_ctor(void) {
    char comm[32]; comm_of_self(comm, sizeof comm);
    // DIAGNOSTIC (re-inject debug, §8.8): prove the constructor runs on every (re-)inject,
    // independent of uicore::logf flushing. Appends "<comm> ctor" then the thread result.
    { int fd = ::open("/android/a5k/ctor_ran", O_WRONLY|O_CREAT|O_APPEND, 0644);
      if (fd>=0){ ::write(fd,comm,strlen(comm)); ::write(fd," ctor\n",6); ::close(fd);} }
    if (strcmp(comm, "im.elf") != 0) return;     // inert everywhere but im.elf
    a5k_ui_start_v1();
}
