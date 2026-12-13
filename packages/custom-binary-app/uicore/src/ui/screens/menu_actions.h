// Menu hand-off + action helpers (route-b). Every menu row whose stock UI is its own screen (actions,
// keyboards, Wi-Fi / playback functions, multi-level pickers) hands off to that stock screen through
// CameraControl::systemAction: SYS_STOCK_ITEM (the stock item's execProc -- what the stock menu runs when
// the item is pressed) or SYS_OPEN_VIEW. The stock screen does its own confirmation (Format, Setting
// Reset, ...), so nothing is gated here except the emuNAND card-session blocks below.
// docs/RE/menu/0012. NOTHING here writes Backup/flash; the stock screen's own handlers do what the
// stock menu does.
#pragma once

namespace uicore {

class App;

enum MenuActKind {
    MAK_APP_LAUNCH = 0,   // Android app / Sony launcher (ABT world hand-off)
    MAK_OPEN_VIEW,        // safe stock view reuse (openView)
    MAK_MODEL_TOGGLE,     // safe stock requestModelExecute toggle (airplane)
    MAK_DESTRUCTIVE       // gated: confirm modal + EXPERIMENTAL gate required
};

struct MenuActionDesc {
    int         kind;        // MenuActKind
    int         sysAction;   // SysAction (platform.h) to dispatch
    const char *arg;         // openView id / android component / model name (may be 0)
    const char *title;       // modal / toast title (UTF-8)
    const char *confirm;     // MAK_DESTRUCTIVE: confirm-body line (UTF-8)
    int         group;       // stock CmnViewProcessDataMgr group of the item (-1 = none)
};

// EXPERIMENTAL gate (mirror of Track A's EXPERIMENTAL_ENABLED, inert when empty): true only when
// env A5K_EXPERIMENTAL is set non-empty OR the marker /android/a5k/experimental exists. Destructive
// actions run ONLY when this is true AND the user confirmed. Safe actions ignore it.
bool menuActionGateEnabled();

// emuNAND card session (docs/RE/boot/0028): stock items refused while the guard owns two files on the
// card (cardSession = CameraState::cardSession; refused in CARD_UP and CARD_AWAY, allowed in NONE /
// DETACHED / LATCHED, where the guard no longer writes the card):
//   Format (group 145): a quick format frees the guard's extents while it keeps writing them;
//   Setting Reset (155): resets USB Connection to its default, Auto;
//   USB Connection (138) set to anything but MTP (2): hands the card's blocks to a computer.
// group/value = the item and (for a value change) the engine value; value < 0 = running the item.
// Returns the one-line UTF-8 refusal to show, or 0 when it may run.
const char *menuCardBlock(int group, int value, int cardSession);
const char *menuActionCardBlock(const MenuActionDesc &d, int cardSession);

// Dispatch a matched action through app.camera()->systemAction. Writes a short UTF-8 result line
// into toastOut (<=n). Returns the SysActionResult (SA_DONE / SA_DEVICE_SEAL / SA_UNSUPPORTED).
// For MAK_DESTRUCTIVE the caller MUST have shown the confirm modal and checked the gate first.
int runMenuAction(App &app, const MenuActionDesc &d, char *toastOut, int n);

} // namespace uicore
