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
    virtual void covered() {}         // another screen is about to open on top of this one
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
Screen *createActionScreen(App &app, int group); // whichever screen of ours runs this action row, 0 = none (same file)
Screen *createFaceScreen(App &app);              // face registration (src/ui/screens/faces.cpp), 0 = cannot start now
Screen *createLockOnScreen(App &app);            // aims Lock-on AF at the centre frame (same file)
void    operationService(App &app); // per-frame: opens the function the camera asked for
void    noticeService(App &app);    // per-frame: shows and closes messages of the camera (src/ui/screens/notice.cpp)
Screen *createComputerAppNotice(); // the last page of the stock clock wizard (src/ui/screens/notice.cpp)
void    clockStartService(App &app); // opens the first clock setup when the camera waits for it (clock_start.cpp)
// Playback / gallery (src/ui/screens/playback.cpp). A task opens it for one job of the Playback menu.
enum GalleryTask {
    GALLERY_BROWSE = 0,
    GALLERY_DELETE, GALLERY_PROTECT, GALLERY_PRINT,              // tick files, then apply
    GALLERY_DELETE_SET, GALLERY_PROTECT_SET, GALLERY_UNPROTECT_SET, GALLERY_PRINT_CLEAR,   // a whole date or folder
    GALLERY_PRINT_SETTING, GALLERY_ROTATE, GALLERY_ENLARGE, GALLERY_SLIDE
};
Screen *createPlaybackScreen(int task = GALLERY_BROWSE);
Screen *createMovieScreen(App &app, int item);  // movie player over the video plane (movie_player.cpp), 0 = cannot open
Screen *createWifiScreen(int page); // Wi-Fi settings/connection (src/ui/screens/wifi.cpp); page = WifiPage in screens/wifi.h
Screen *createNfcScreen();          // NFC one-touch connect (src/ui/screens/nfc.cpp)
void    nfcService(App &app);       // per-frame: a phone tap opens the one-touch screen from anywhere
// M2 cascade main menu (src/ui/screens/menu_cascade.cpp). atShootMode: open on the "Shoot Mode" row.
Screen *createMenuScreen(bool atShootMode = false);
struct CameraState;
const char *shootModeLabel(const CameraState &s);   // name of the present mode, 0 if not read yet (shooting_osd.cpp)
Screen *createKeyConfigScreen();    // Custom Key settings (src/ui/screens/key_config.cpp)

} // namespace uicore
