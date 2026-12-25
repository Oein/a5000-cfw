// App controller (platform-agnostic). Owns the Canvas, screen stack, keymap and the
// poll/render loop, driven entirely through the Platform interfaces.
#pragma once
#include "uicore/platform.h"
#include "uicore/keymap.h"
#include "uicore/action.h"
#include "uicore/camera_model.h"
#include "uicore/gfx.h"

namespace uicore {

class Canvas;
class Screen;

struct Options {
    const char *shotPath;    // default screenshot path (ctl "shot")
    bool allowWrite;         // --allow-write gate (M0: nothing writes yet)
    int  frameMs;            // frame interval
    int  runSeconds;         // 0 = until quit/signal
    const char *assetsDir;   // baked icon/font atlases (uicore/tools); 0 = built-in 5x7 fallback
    bool testScreen;         // M0 test screen instead of the shooting OSD
};

struct ActionLog { Action action; int raw; int value; };

class App {
public:
    App();
    ~App();

    bool init(const Options &opt, const Platform &plat);
    // The terminal predicate leaves native camera and display teardown to the platform.
    int  run(void (*panelTick)(App &) = 0, bool (*terminalStop)() = 0);
    bool remotePanel(Action action, const char *path, bool present);
    void requestStop() { stop_ = true; }
    void emergencyShutdown();          // crash-safe: camera disconnect + display free

    void injectAction(Action a, int value);
    // Picker input may span a screen push/pop. Every screen still receives its original events.
    bool pickerActionAllowed() const { return pickerActionAllowed_; }
    void ignoreOpeningButtonRepeats();
    bool stockScreenOpen() const;
    bool saveScreenshot(const char *path);
    void pushScreen(Screen *s);
    void popScreen() { popPending_ = true; }     // deferred until the current action or paint returns
    // The menu row "Shoot Mode": the menu closes and the shooting screen opens its mode grid.
    void openModeGrid() { modeGrid_ = true; popPending_ = true; }
    bool takeModeGrid() { bool r = modeGrid_; modeGrid_ = false; return r; }

    Canvas       &canvas() { return *canvas_; }
    CameraControl *camera() { return plat_.camera; }
    Media         *media()  { return plat_.media; }
    Wifi          *wifi()   { return plat_.wifi; }
    Nfc           *nfc()    { return plat_.nfc; }
    const char    *topTitle() const;
    CameraModel   &model()  { return model_; }
    const Gfx     &gfx()    const { return gfx_; }
    long nowMs() const { return plat_.clock ? plat_.clock->nowMs() : 0; }
    const Options &opt() const { return opt_; }

    // Telemetry for the test screen.
    const ActionLog *actionLog() const { return log_; }
    int  actionLogCount() const { return count_ < kLog ? count_ : kLog; }
    int  actionLogHead()  const { return count_; }
    const int *infoIds()  const { return infoIds_; }
    const int *infoVals() const { return infoVals_; }
    int  infoCount()      const { return infoN_; }
    bool cameraConnected() const;
    bool cameraDryrun()    const;
    unsigned frame()       const { return frame_; }
    const char *displayName() const;
    int  panelShown() const { return plat_.display ? plat_.display->panelShown() : -1; }

private:
    void handleRaw(int raw, int value, bool oneShot = false);
    void dispatch(Action a, int value, int raw, bool oneShot = false);
    void resetPickerKeys() { pickerKeys_ = 0; pickerStockOpen_ = false; pickerOpenerRaw_ = 0; }
    bool applyPendingPop();
    void refreshInfo();
    void render(bool contentChanged = true);
    Context activeContext() const;
    void updateZoomKeys(bool playHandled = false);

    enum { kLog = 10, kInfo = 12, kScreens = 8 };

    Options   opt_;
    Platform  plat_;
    Canvas   *canvas_;
    KeyMap    keymap_;
    CameraModel model_;
    Gfx       gfx_;

    Screen   *screens_[kScreens];
    int       nScreens_;

    ActionLog log_[kLog];
    int       count_;
    int       infoIds_[kInfo];
    int       infoVals_[kInfo];
    int       infoN_;

    bool      popPending_;
    bool      modeGrid_;
    bool      stop_;
    bool      pickerActionAllowed_;
    unsigned  pickerKeys_;
    bool      pickerStockOpen_;
    int       pickerDispatchRaw_, pickerOpenerRaw_;
    unsigned  frame_;
    long      lastDrawMs_, lastPresentMs_;   // split of the last render (slow-iteration log, input/0004)
    long      lastInfoMs_;
    bool      stockShooting_;   // route-b: panel+input handed to the STOCK camera (shooting root); our UI dormant
    void      updateStockShooting();   // sync stockShooting_ to the screen stack + call the platform hook
};

} // namespace uicore
