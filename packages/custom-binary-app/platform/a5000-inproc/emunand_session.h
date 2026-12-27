// emuNAND card-session state for the UI (docs/RE/settings/0006 s9).
//
// A card session = this boot runs on the card's settings (the guard module is loaded and the launcher
// reloaded the store: /android/a5k/bkreload.done). We read, in order of preference:
//   1. /proc/a5k_emunand  -- the guard's state node (docs/RE/boot/0028), one line
//      "state=UP|AWAY|DETACHED|LATCHED sub=-|hold|verify|flush away=<n> back=<n> dirty=<rows> ... why=<text>"
//      (why= is always last); used whenever it exists;
//   2. only when the node is absent (a module older than boot/0028): the kernel log (klogctl READ_ALL),
//      the guard's last state line ("CARD AWAY #n", "CARD BACK #n", "*** CARD DETACHED", "*** LATCHED").
//      The ring can wrap (the emulator floods it), so DETACHED and LATCHED, which are terminal for the
//      session, are latched here.
// Everything is read-only; a missing source just means "no information".
#pragma once

namespace a5kinproc {

enum SessionState { SS_NONE = 0, SS_UP, SS_AWAY, SS_DETACHED, SS_LATCHED };

struct SessionInfo {
    int  state;            // SessionState; SS_NONE = stock NAND boot (no card session)
    bool resyncPending;    // the store was reloaded but the engine still holds the boot values
    bool mechanicalOffRefused; // the replacement host refused a physical OFF request
    int  source;           // 0 none, 1 /proc/a5k_emunand, 2 kernel log, 3 module + marker only
    char why[64];          // DETACHED / LATCHED reason when known
};

// Rate-limited (re-reads the sources at most every 2 s, otherwise returns the cached value).
// Thread-safe.
void emunandSession(SessionInfo *out);
const char *sessionStateName(int s);

bool requestFormatDetach();
bool stockFormatReady();

class Engine;
int writeUsbConnectionSetting(Engine *eng, int value, bool &blocked);
void startUsbStorage(Engine *eng);
void stopUsbStorage(Engine *eng);
// The gate that refuses every unarmed Mass Storage start is in place.
bool usbStorageGateHeld();
void pollUsbStorage(Engine *eng, bool force = false);
bool requestUsbStorage(Engine *eng, unsigned mode);

// Shared with the diagnostic channel.
bool debugInstallMscMediaGate();

#ifdef A5K_DEBUG
unsigned long long debugUsbSettingRevision();
bool debugWatchUsbPort(Engine *eng);
// Zero before observation. The low bit is the last accepted port-0 VBUS level.
unsigned debugUsbPortEpoch();
void debugRevokeUsbClaim(bool force = false);
bool debugInstallMscStartGate();
const char *debugArmMscStorage(Engine *eng, unsigned mode);
bool debugWatchFirstMscOwner();
// Diagnostics only. Ends card ownership without authorizing any native export.
const char *debugUsbPrepare(Engine *eng, unsigned mode, unsigned long long expectedRevision,
                            bool requireAttached = false);
#endif

}  // namespace a5kinproc
