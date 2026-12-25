// Engine resync after the emuNAND settings reload (docs/RE/settings/0005, 0006).
//
// im.elf builds its setting models from the NAND store at boot. The launcher's a5k_bkreload
// replaces the store RAM image with the card's Backup.bin afterwards, but the models keep the
// boot values until something re-initialises them. engineResync() asks the stock code to do
// that for the CURRENT shooting mode, the same call the stock mode selector makes:
// CmnViewBigModelUtil::setInitForRec(view, mode 0 = "the mode stored in 0x10708BF", ...).
// It re-reads the store; it does not write the models' old values back.
//
// Used by a5kresync.so (injected by the launcher right after the reload; it now WATCHES until the
// resync is done, see resyncWatch) and by a5kinproc.so (the same watch loop on a background
// thread, for a launch without a5kresync.so, and once more before each setting write).
// Both libraries compile this file; they serialise through a tmpfs lock file (one resync at a
// time in the process, whoever comes first does it, the other sees the done marker).
#pragma once

#include <stddef.h>

namespace a5kinproc {

class Engine;

typedef void (*ResyncLog)(const char *fmt, ...);

enum ResyncResult {
    RESYNC_OK      = 0,   // setInitForRec ran to its end (marker 0x10708B9 == 2 afterwards)
    RESYNC_NOT_NOW = 1,   // camera not in a state where a rec re-init is right (retry later)
    RESYNC_FAIL    = 2    // unresolved engine / no live view / call did not complete
};

enum ResyncFlags {
    RS_RERUN = 1          // run even when the done marker exists (debug channel / stress test)
};

// tmpfs markers (RAM only)
extern const char *const RESYNC_RELOAD_MARKER;   // written by the launcher after a5k_bkreload
extern const char *const RESYNC_DONE_MARKER;     // written by engineResync on RESYNC_OK
extern const char *const RESYNC_STATE_FILE;      // one line, rewritten on every state change:
                                                 // "WAIT <reason>" | "OK <reason>" | "FAIL <reason>"

// One attempt. `why` (may be 0) receives a one-line reason. Without RS_RERUN an existing done
// marker makes it return RESYNC_OK at once (nothing called).
int engineResync(Engine *eng, ResyncLog log, char *why, int whyLen, unsigned flags = 0);

// After publishing a successful resync, re-arm the stock timer when launch ends.
void restorePowerSaveTimer(Engine *eng, ResyncLog log);

// The shooting-screen allow-list of the gate (getCurrentFuncEventMode codes, settings/0006 §5).
// A still is being exposed (STILL_REC group 3, 0x103 = 1) or taken over after the exposure (2); 0 = idle. menu/0015.
bool stillCapturing(Engine *eng);
bool resyncFuncModeAllowed(int funcMode);

// True when a reload happened in this boot and no resync is recorded yet: the engine may still
// hold the boot-time (NAND) values, and a setting write would store them back (settings/0005 §3).
bool resyncPending();

// The guarded card's reloaded store requests the native clock setup wizard.
bool guardedInitialClockPending(Engine *eng);

// Watch loop (settings/0006 §6): while resyncPending(), attempt the resync whenever the camera
// shows a shooting screen; wait (no time limit) while it does not -- Android app, playback, stock
// menu, dialogs -- and re-arm when the shooting screen returns. A FAIL is retried with a back-off,
// at most `maxFails` times. Updates RESYNC_STATE_FILE when `writeState`. Logs the store watch-list
// before the first attempt and reports any watched property that changed between the start of the
// watch and the resync (a stale write-back that happened while the engine was stale).
// Returns the final ResyncResult (RESYNC_OK also when another library did it), or -1 when nothing
// was pending.
int resyncWatch(Engine *eng, ResyncLog log, char *why, int whyLen, int maxFails, bool writeState);

// Refresh the native clock zone for a replacement startup bound to the live guard.
void repairReplacementClockZone(Engine *eng, ResyncLog log);

// a5kinproc: run resyncWatch on a detached background thread (no-op without a pending reload).
void startResyncWatcher(Engine *eng, ResyncLog log);

// Run fn(arg) once on the stock AppSystem view thread (the thread the stock menu runs an item's
// execProc on), through the same TimerManager hand-over as the resync. Queued data is
// copied as bytes. Pass a plain data record whose referenced objects outlive the callback.
// Results are copied back on VT_RAN.
// VT_NOT_RUN means the timer is unavailable. VT_BUSY means this request did not run.
// VT_IN_PROGRESS means this request started and still owns its copy of the data.
enum { VT_RAN = 0, VT_NOT_RUN = -1, VT_BUSY = -2, VT_IN_PROGRESS = -3 };
int callOnViewThread(Engine *eng, int (*fn)(void *), void *arg, size_t size, int *ret);

// A live stock ViewBaseProduct for stock calls that need a view (ViewBase::requestModelExecute,
// ViewBase::openView): the CmnViewProcessDataMgr view when it is in the live view stack, else the top
// viewUnified2 view of the stack (the setInitForRec rule above). 0 = none. Logs through `log`.
void *liveStockView(Engine *eng, ResyncLog log);

// The stock menu's playback-model preparation (docs/RE/menu/0013): when the browser model @M010 does not
// answer yet, make the two calls ViewSettingMenu makes when it opens and the camera makes when it goes
// back to shooting: setInitForPlay(<stored view mode>) and setInitForRec, on the view thread, from a
// shooting screen only. 0 = already up, 1 = prepared now, -1 = not made / failed (logged).
// 1 made, 0 not needed (@M010 answers), -2 not now (stock not on a shooting screen, view thread or
// resync lock busy: retry later), -1 failed.
// waiting: called after each finished wait step, never while a view-thread call is pending (the UI worker
// passes its heartbeat).
int browserPrepare(Engine *eng, ResyncLog log, int mode = -1, void (*waiting)() = 0);   // mode >= 0: change the stored view mode to it
int stockPlaybackViewMode(Engine *eng);

// Debug/diagnostic one-liner (funcMode, native, store 08B9/08BF/0009, engine groups 0/1/2).
int resyncStateLine(Engine *eng, char *out, int n);

}  // namespace a5kinproc
