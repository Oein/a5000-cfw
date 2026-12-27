#include "uicore/app.h"
#include "uicore/log.h"
#include "uicore/canvas.h"
#include "uicore/screen.h"
#include "uicore/keymap_shoot.h"
#include <stdio.h>

namespace uicore {
namespace {

bool acceptPickerAction(Action a, int value, bool edgeBearing, unsigned &held) {
    switch (a) {
        case ACT_NAV_UP: case ACT_NAV_DOWN:
        case ACT_DIAL_MAIN_CW: case ACT_DIAL_MAIN_CCW:
        case ACT_DIAL_SUB_CW: case ACT_DIAL_SUB_CCW:
            return value > 0;
        case ACT_NAV_LEFT: case ACT_NAV_RIGHT:
        case ACT_CONFIRM: case ACT_BACK: case ACT_MENU: case ACT_FN:
            break;
        default:
            return value == 1;
    }
    if (!edgeBearing) return value == 1;
    const unsigned key = 1u << a;
    if (value == 0) held &= ~key;
    if (value != 1 || (held & key)) return false;
    held |= key;
    return true;
}

} // namespace

App::App()
    : canvas_(0), nScreens_(0), count_(0), infoN_(0),
      popPending_(false), modeGrid_(false), stop_(false), pickerActionAllowed_(true), pickerKeys_(0), pickerStockOpen_(false), pickerDispatchRaw_(0), pickerOpenerRaw_(0), frame_(0), lastDrawMs_(0), lastPresentMs_(0), lastInfoMs_(0), stockShooting_(false) {}

App::~App() {
    for (int i = 0; i < nScreens_; i++) delete screens_[i];
    delete canvas_;
}

void App::pushScreen(Screen *s) {
    if (nScreens_ && nScreens_ < kScreens) screens_[nScreens_ - 1]->covered();
    if (nScreens_ < kScreens) screens_[nScreens_++] = s;
    updateZoomKeys();
}

void App::updateZoomKeys(bool playHandled) {
    if (!plat_.input || !nScreens_) return;
    const bool shooting = activeContext() == CTX_SHOOTING;
    plat_.input->setZoomKeys(!shooting, shooting && !modeGrid_ && screens_[nScreens_ - 1]->acceptsNativeShootingKeys(), playHandled);
}

const char *App::displayName() const { return plat_.display ? plat_.display->name() : "none"; }
bool App::cameraConnected() const { return plat_.camera && plat_.camera->connected(); }
bool App::cameraDryrun()    const { return plat_.camera && plat_.camera->dryrun(); }

Context App::activeContext() const {
    return nScreens_ > 0 ? screens_[nScreens_ - 1]->context() : CTX_GLOBAL;
}

bool App::init(const Options &opt, const Platform &plat) {
    opt_ = opt;
    plat_ = plat;
    log_set(plat.log);

    canvas_ = new Canvas();
    keymap_.setTable(plat.bindings, plat.bindingCount);
    if (plat.storage) keymap_.load(plat.storage);     // user remaps, if any
    shootKeymapBindStore(plat.keymapStore);           // shooting Custom Key map (conf file / in-memory)
    shootKeymapLoad();                                // defaults if no store or a bad/missing file

    // Platform main is responsible for display->init()/input->init() (so it can
    // handle backend fallback). The core only drives camera connect (it retries).
    if (plat.camera) plat.camera->connect();           // may fail until app mode; retried

    if (opt.assetsDir && *opt.assetsDir) {
        bool ok = gfx_.load(opt.assetsDir);
        logf("app: assets %s fonts=%d icons=%d", opt.assetsDir, (int)gfx_.hasFonts(), (int)gfx_.hasIcons());
        (void)ok;
    }
    model_.attach(plat.camera, plat.clock);
    model_.attachWifi(plat.wifi);
    model_.attachNfc(plat.nfc);
    pushScreen(opt.testScreen ? createTestScreen() : createShootingScreen());
    logf("app: init done display=%s camera=%s%s bindings=%d",
         displayName(), cameraConnected() ? "connected" : "disconnected",
         cameraDryrun() ? "(dry)" : "", plat.bindingCount);
    updateStockShooting();      // route-b: at the shooting root, hand live-view/OSD to stock
    return true;
}

void App::handleRaw(int raw, int value, bool oneShot) {
    Action a = keymap_.resolve(raw, activeContext());
    dispatch(a, value, raw, oneShot);
}

void App::injectAction(Action a, int value) { dispatch(a, value, 0); }

void App::ignoreOpeningButtonRepeats() {
    if (pickerDispatchRaw_) pickerOpenerRaw_ = pickerDispatchRaw_;
}

bool App::stockScreenOpen() const {
    return plat_.camera && plat_.camera->stockScreenOpen();
}

bool App::applyPendingPop() {
    if (!popPending_) return false;
    popPending_ = false;
    if (nScreens_ <= 1) return false;
    Screen *closing = screens_[--nScreens_];
    updateZoomKeys();
    delete closing;
    return true;
}

void App::dispatch(Action a, int value, int raw, bool oneShot) {
    int idx = count_ % kLog;
    log_[idx].action = a; log_[idx].raw = raw; log_[idx].value = value;
    count_++;
    logf("action: %s raw=%d value=%d", action_name(a), raw, value);
    // The native item may have received the edge that released an earlier UI key.
    if (pickerStockOpen_ && !stockScreenOpen()) resetPickerKeys();
    const bool startedInCfw = !stockShooting_;
    const bool previousPickerAction = pickerActionAllowed_;
    const unsigned previousPickerKeys = pickerKeys_;
    const int previousDispatchRaw = pickerDispatchRaw_;
    pickerDispatchRaw_ = oneShot ? 0 : raw;
    const bool openingButton = pickerDispatchRaw_ && pickerDispatchRaw_ == pickerOpenerRaw_;
    const bool openerRepeat = openingButton && value > 0;
    if (openingButton && value == 0) pickerOpenerRaw_ = 0;
    pickerActionAllowed_ = acceptPickerAction(a, value, pickerDispatchRaw_ != 0, pickerKeys_);
    const bool newPickerKey = pickerActionAllowed_ && previousPickerKeys != pickerKeys_;
    int sc0 = nScreens_;
    if (a == ACT_RETURN_TO_SHOOTING && nScreens_ > 1 && screens_[nScreens_ - 1]->busy()) {
        logf("app: %s is busy, half press ignored", topTitle());
    } else if (a == ACT_RETURN_TO_SHOOTING) {           // half press: every screen closes, as in stock
        while (nScreens_ > 1) {
            Screen *closing = screens_[--nScreens_];
            updateZoomKeys();
            delete closing;
        }
        modeGrid_ = false;
        resetPickerKeys();
        if (nScreens_) screens_[0]->onAction(a, value, *this);
    } else if (a != ACT_NONE && nScreens_ > 0 && !openerRepeat) {
        screens_[nScreens_ - 1]->onAction(a, value, *this);
    }
    pickerDispatchRaw_ = previousDispatchRaw;
    pickerActionAllowed_ = previousPickerAction;
    applyPendingPop();
    updateZoomKeys(a == ACT_PLAYBACK && value == 1);
    if (nScreens_ != sc0) logf("dispatch: %s v=%d -> screens %d->%d stock=%d", action_name(a), value, sc0, nScreens_, stockShooting_ ? 1 : 0);
    updateStockShooting();      // a push/pop may have crossed the shooting-root boundary
    // Observe ownership after actions capable of starting a stock item or app.
    if (newPickerKey && startedInCfw && !stockShooting_ && !pickerStockOpen_ &&
        stockScreenOpen())
        pickerStockOpen_ = true;
    if (plat_.coverLiveView && (sc0 <= 1) != (nScreens_ <= 1))
        plat_.coverLiveView(nScreens_ <= 1);
}

// route-b stock-shooting passthrough: when only the shooting root is on the stack we hand
// the panel + input to the STOCK camera (Sony's own live-view/OSD) and keep our overlay
// dormant; the moment any screen (our MENU) is pushed on top we engage our UI. The test
// screen and the host-sim (no setStockShooting hook) never passthrough. Idempotent: the
// platform hook is called only on an actual transition.
void App::updateStockShooting() {
    bool want = plat_.setStockShooting && !opt_.testScreen && nScreens_ <= 1;
    if (want == stockShooting_) return;
    stockShooting_ = want;
    if (want) resetPickerKeys();
    logf("app: stock-shooting passthrough %s (screens=%d)", want ? "ON (stock OSD)" : "OFF (our UI)", nScreens_);
    plat_.setStockShooting(want);
}

void App::refreshInfo() {
    if (!opt_.testScreen) return;                     // M1: the model owns camera polling
    if (!plat_.camera) { infoN_ = 0; return; }
    if (!plat_.camera->connected() && !plat_.camera->dryrun()) { plat_.camera->connect(); return; }
    infoN_ = plat_.camera->readInfo(infoIds_, infoVals_, kInfo);
    if (infoN_ < 0) infoN_ = 0;
}

const char *App::topTitle() const { return nScreens_ > 0 ? screens_[nScreens_ - 1]->title() : ""; }

void App::render(bool contentChanged) {
    if (stockShooting_) return;         // passthrough: the STOCK OSD owns the panel, we draw nothing
    canvas_->resetDirty();              // track what this draw touches -> present scans only dirty rows
    long t0 = plat_.clock->nowMs();
    const int screensBefore = nScreens_;
    if (nScreens_ > 0) screens_[nScreens_ - 1]->update(*this);
    if (applyPendingPop()) {
        updateStockShooting();
        if (plat_.coverLiveView && screensBefore > 1 && nScreens_ <= 1) plat_.coverLiveView(true);
        if (stockShooting_) return;
    }
    if (nScreens_ > 0) screens_[nScreens_ - 1]->draw(*canvas_, *this);
    // Promptness (docs/RE/display/0005 §8.10): a content change (key / dial / fresh camera read) must
    // reach the panel THIS present. Screens that draw incrementally and early-return when the item/
    // layout is unchanged (menu_cascade on a value change), or that write c.pixels() without a covering
    // markDirty, otherwise leave the changed rows "clean" -> present() only flushes them on the every-
    // 16th-present safety sweep = the "한참 뒤 몰아서" lag. Force a full-frame scan on a content change;
    // present() still shadow-compares and writes only the pixels that truly changed, so the only added
    // cost is the compare the shooting OSD (full clear each frame) already pays. Idle heartbeat frames
    // keep the per-row fast path.
    // Playback reports every changed span, including direct writes for
    // images and selection frames. A completed loader poll may touch none.
    if (contentChanged && activeContext() != CTX_PLAYBACK)
        canvas_->markDirty(0, 0, PANEL_W, PANEL_H);
    beat();
    long t1 = plat_.clock->nowMs();
    if (plat_.display) { Rect full = { 0, 0, PANEL_W, PANEL_H }; plat_.display->present(*canvas_, full); }
    lastDrawMs_ = t1 - t0; lastPresentMs_ = plat_.clock->nowMs() - t1;
    frame_++;
}

bool App::saveScreenshot(const char *path) {
    if (!path) return false;
    if (nScreens_ > 0) screens_[nScreens_ - 1]->draw(*canvas_, *this);
    bool ok = canvas_->writePPM(path);
    char pam[320]; snprintf(pam, sizeof pam, "%s.pam", path);   // alpha-preserving copy for host tools
    canvas_->writePAM(pam);
    logf("app: screenshot %s -> %s", path, ok ? "ok" : "FAIL");
    return ok;
}

bool App::remotePanel(Action action, const char *path, bool present) {
    if (stop_ || opt_.testScreen || !nScreens_) return false;
    // A stock-shooting passthrough platform may change native view ownership
    // from dispatch(), so keep this testing path on the normal CFW UI.
    if (plat_.setStockShooting) return false;
    Screen *top = screens_[nScreens_ - 1];
    if (action != ACT_NONE) {
        bool openMenu = action == ACT_MENU && nScreens_ == 1 &&
                        top->context() == CTX_SHOOTING;
        if (!openMenu && !top->allowsRemoteAction(action)) return false;
        dispatch(action, 1, 0);
    }
    if (present) render();
    else {
        canvas_->resetDirty();
        screens_[nScreens_ - 1]->draw(*canvas_, *this);
    }
    return canvas_->writePPM(path);
}

static bool terminalRequested(bool (*terminalStop)()) {
    return terminalStop && terminalStop();
}

int App::run(void (*panelTick)(App &), bool (*terminalStop)()) {
    long start = plat_.clock->nowMs();
    long nextFrame = start;
    long lastRenderMs = start; int warmFrames = 8;                  // render-on-change gating
    bool inputPending = false;
    const long kMinInputRenderMs = 25;                             // immediate-render rate limit (issue (4))
    lastInfoMs_ = 0;

    while (!stop_) {
        if (terminalRequested(terminalStop)) return 0;
        long now = plat_.clock->nowMs();
        int timeout = (int)(nextFrame - now);
        if (timeout < 0) timeout = 0;

        InputEvent evs[32];
        for (int i = 0; i < 32; i++) evs[i].ageMs = -1;
        long tp0 = plat_.clock->nowMs();
        int n = 0;
        if (plat_.input) {
            const CameraState &state = model_.state();
            unsigned nativeKeys = 0;
            bool downOpensModeDial = false;
            if (nScreens_ && screens_[nScreens_ - 1]->acceptsNativeShootingKeys() &&
                state.valid && !state.settingsSyncPending) {
                const unsigned overrides = shootKeymap().overrideMask;
                nativeKeys = state.nativeShootingKeys & ~state.nativeModePickerKeys & ~overrides;
                downOpensModeDial = (state.nativeModePickerKeys & ~overrides & (1u << SK_DOWN)) != 0;
            }
            plat_.input->setNativeShootingKeys(nativeKeys, downOpensModeDial);
            n = plat_.input->poll(evs, 32, timeout);
        }
        long tp1 = plat_.clock->nowMs(), tIn = 0, tR1 = 0, tTick = 0, tR2 = 0;
        bool inputHandled = false;
        int keyAge = -1, keyRaw = 0;         // the oldest key press of this poll, for the key->paint log
        for (int i = 0; i < n; i++) {
            if (terminalRequested(terminalStop)) return 0;
            if ((evs[i].kind == EV_KEY || evs[i].kind == EV_KEY_ONESHOT || evs[i].kind == EV_CFW_ZOOM || evs[i].kind == EV_GALLERY_ZOOM) && evs[i].value == 1 && evs[i].ageMs > keyAge) { keyAge = evs[i].ageMs; keyRaw = evs[i].raw; }
            switch (evs[i].kind) {
                case EV_KEY:  handleRaw(evs[i].raw, evs[i].value); inputHandled = true; break;
                case EV_KEY_ONESHOT: handleRaw(evs[i].raw, evs[i].value, true); inputHandled = true; break;
                case EV_CFW_ZOOM:
                    if (activeContext() != CTX_SHOOTING) handleRaw(evs[i].raw, evs[i].value);
                    inputHandled = true;
                    break;
                case EV_GALLERY_ZOOM:
                    if (activeContext() == CTX_PLAYBACK) handleRaw(evs[i].raw, evs[i].value);
                    inputHandled = true;
                    break;
                case EV_TOUCH: dispatch(ACT_TOUCH, 1, 0); inputHandled = true; break;
                case EV_SHOT: saveScreenshot(evs[i].arg[0] ? evs[i].arg : opt_.shotPath); break;
                case EV_QUIT: stop_ = true; break;
                case EV_NFC_TAP: if (plat_.nfc) plat_.nfc->injectTap(); break;
                case EV_RETURN_TO_SHOOTING: dispatch(ACT_RETURN_TO_SHOOTING, 1, 0); inputHandled = true; break;
                default: break;
            }
            beat();
        }
        tIn = plat_.clock->nowMs() - tp1;

        now = plat_.clock->nowMs();
        // Immediate render on user input (issue (4): input must not wait for the next
        // frameMs tick / 500ms heartbeat). Navigation + OSD changes are applied
        // SYNCHRONOUSLY in handleRaw()->onAction(), so the canvas already reflects the
        // keypress here -- present it at once for a snappy feel. Rate-limited to
        // kMinInputRenderMs so a key/dial BURST cannot render-per-event and starve the
        // loop (the earlier unlimited fast-path regressed the slow /dev/mem software blit;
        // the default backend is now VDF detour-and-swap, and the rate limit bounds both).
        if (terminalRequested(terminalStop)) return 0;
        if (panelTick) panelTick(*this);
        if (terminalRequested(terminalStop)) return 0;
        if (inputHandled && (now - lastRenderMs) >= kMinInputRenderMs) {
            long t = plat_.clock->nowMs();
            render();
            inputPending = false;
            beat();
            tR1 = plat_.clock->nowMs() - t;
            if (keyAge >= 0) logf("app: key raw=%d -> painted %ld ms (event->poll %d, handling %ld, render %ld)",
                                  keyRaw, keyAge + plat_.clock->nowMs() - tp1, keyAge, tIn, tR1);
            lastRenderMs = now;
            nextFrame = now + opt_.frameMs;                 // reschedule the periodic tick
        } else if (inputHandled) {
            // Rate-limited this tick: do NOT make the keypress wait a whole frameMs (66ms) for the
            // periodic tick -- that is the fast-burst stutter (device 2026-11-19). Pull the next
            // render to the kMinInputRenderMs boundary after the last one so bursts render evenly.
            long due = lastRenderMs + kMinInputRenderMs;
            if (due < nextFrame) nextFrame = due;
            // Keep the reason for waking up, even if the next poll times out.
            inputPending = true;
        }
        if (now >= nextFrame) {
            if (terminalRequested(terminalStop)) return 0;
            long t = plat_.clock->nowMs();
            if (now - lastInfoMs_ >= 2000) { refreshInfo(); lastInfoMs_ = now; }
            unsigned reads0 = model_.refreshCount();
            beat();
            model_.tick();
            if (terminalRequested(terminalStop)) return 0;
            if (nScreens_ <= 1) model_.refreshAfFrames();
            beat();
            nfcService(*this);
            operationService(*this);
            noticeService(*this);
            clockStartService(*this);
            beat();
            if (plat_.coverLiveView) plat_.coverLiveView(nScreens_ <= 1);
            tTick = plat_.clock->nowMs() - t;
            t = plat_.clock->nowMs();
            // Render only when something actually changed: a key/touch, a fresh camera
            // read (live OSD values), the warm-up frames, or a slow heartbeat (focus
            // fade / self-timer countdown). Idle no longer burns a full draw+blit every
            // frame, and input is handled without competing with a redundant render.
            bool realChange = inputPending || (model_.refreshCount() != reads0) || warmFrames > 0;
            const bool screenPending = nScreens_ && screens_[nScreens_ - 1]->wantsFrame();
            bool changed = realChange || screenPending || (now - lastRenderMs) >= 500;
            if (changed) {
                render(realChange);     // full-frame scan on a real change; heartbeat keeps per-row fast path
                inputPending = false;
                beat();
                lastRenderMs = now; if (warmFrames > 0) warmFrames--;
            }
            tR2 = plat_.clock->nowMs() - t;
            nextFrame = now + opt_.frameMs;
        }
        {   // slow-iteration profile (docs/RE/input/0004): where a long worker iteration went
            long work = plat_.clock->nowMs() - tp1;
            if (work >= 1000) logf("app: slow iteration %ld ms (poll wait %ld | input %ld | render %ld | tick %ld | render %ld; last render = draw %ld + present %ld)",
                                   work, tp1 - tp0, tIn, tR1, tTick, tR2, lastDrawMs_, lastPresentMs_);
        }
        if (opt_.runSeconds > 0 && (now - start) >= (long)opt_.runSeconds * 1000) {
            logf("app: runSeconds elapsed");
            break;
        }
    }
    if (terminalRequested(terminalStop)) return 0;
    if (plat_.coverLiveView && nScreens_ > 1) plat_.coverLiveView(true);
    logf("app: loop end");
    emergencyShutdown();
    return 0;
}

void App::emergencyShutdown() {
    static bool done = false;
    if (done) return;
    done = true;
    if (plat_.camera)  plat_.camera->disconnect();
    if (plat_.display) plat_.display->shutdown();
}

} // namespace uicore
