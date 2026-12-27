// Screen interface. Screens consume ACTIONS (never physical keys) and declare the
// input context they run in (so the platform keymap can pick wheel=NAV vs exposure).
#pragma once
#include "uicore/action.h"

namespace uicore {

class Canvas;
class App;

class Screen {
public:
    virtual ~Screen() {}
    virtual void onAction(Action a, int value, App &app) = 0;
    virtual void draw(Canvas &c, App &app)               = 0;
    virtual void update(App &) {}     // normal render cycle; snapshots only draw
    virtual bool wantsFrame() const { return false; }
    virtual Context context() const { return CTX_MENU; }
    virtual bool allowsRemoteAction(Action) const { return false; }
    virtual bool acceptsNativeShootingKeys() const { return false; }
    virtual bool busy() const { return false; }              // work is running: a half press must not close it
    virtual const char *title() const                    = 0;
};

Screen *createTestScreen();
Screen *createShootingScreen();
// Open the shared Drive or Focus Area picker above the current menu row.
Screen *createShootingSettingPicker(App &app, int item);
Screen *createTuningScreen(App &app, int item);  // option + its values (src/ui/screens/tuning.cpp), 0 = not such a row
Screen *createOperationScreen(App &app, int op); // a stock function in our screen (src/ui/screens/operation.cpp), 0 = none
Screen *createAppsScreen(App &app, int group);     // application list, introduction, one-touch (src/ui/screens/apps.cpp), 0 = none
Screen *createLinkScreen(App &app, int group);     // smartphone, computer, TV (src/ui/screens/link.cpp), 0 = none
bool    wirelessKnown(int group);                    // a row of one of these, whether it can start or not
Screen *createWirelessScreen(App &app, int group); // WPS, access points, device name (src/ui/screens/wireless.cpp), 0 = none
bool    operationKnown(int op);
Screen *createEditorScreen(App &app, int group); // clock, area, DISP button, reset choice (src/ui/screens/editors.cpp), 0 = none
Screen *createLockOnScreen(App &app);            // aims Lock-on AF at the centre frame (same file)
void    operationService(App &app); // per-frame: opens the function the camera asked for
Screen *createPlaybackScreen();     // M3 playback / gallery (src/ui/screens/playback.cpp)
Screen *createWifiScreen(int page); // Wi-Fi settings/connection (src/ui/screens/wifi.cpp); page = WifiPage in screens/wifi.h
Screen *createNfcScreen();          // NFC one-touch connect (src/ui/screens/nfc.cpp)
void    nfcService(App &app);       // per-frame: a phone tap opens the one-touch screen from anywhere
// M2 cascade main menu (src/ui/screens/menu_cascade.cpp). atShootMode: open on the "Shoot Mode" row.
Screen *createMenuScreen(bool atShootMode = false);
struct CameraState;
const char *shootModeLabel(const CameraState &s);   // name of the present mode, 0 if not read yet (shooting_osd.cpp)
Screen *createKeyConfigScreen();    // Custom Key settings (src/ui/screens/key_config.cpp)

} // namespace uicore
