// Menu rows that are neither a setting nor a screen of ours, and the card-session rules (docs/RE/boot/0028).
// Nothing here writes Backup or flash.
#pragma once

namespace uicore {

class App;

enum MenuActKind {
    MAK_RUN = 0,          // run at once
    MAK_END_CARD_SESSION, // end card ownership before Format can start
    MAK_USB_STORAGE      // end card ownership before a one-time USB storage attachment
};

struct MenuActionDesc {
    int         kind;        // MenuActKind
    int         sysAction;   // SysAction (platform.h) to dispatch
    const char *arg;         // see SysAction
    const char *title;       // modal / toast title (UTF-8)
    const char *confirm;     // confirm-body line (UTF-8)
    int         group;       // stock CmnViewProcessDataMgr group of the item (-1 = none)
};

// emuNAND card session (docs/RE/boot/0028): stock items refused while the guard owns two files on the
// card (cardSession = CameraState::cardSession):
//   Format (group 145): requires a completed guard drain before it can free the card's extents.
//   USB Connection (138): Auto (0) and Mass Storage (1) can export the card's blocks.
// group/value = the item and (for a value change) the engine value; value < 0 = running the item.
// Returns the one-line UTF-8 refusal to show, or 0 when it may run.
const char *menuCardBlock(int group, int value, int cardSession);
const char *menuActionCardBlock(const MenuActionDesc &d, int cardSession);

// Dispatch a matched action through app.camera()->systemAction. Writes a short UTF-8 result line
// into toastOut (<=n). Returns the SysActionResult.
int runMenuAction(App &app, const MenuActionDesc &d, char *toastOut, int n);

} // namespace uicore
