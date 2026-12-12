// Engine resync after the emuNAND settings reload (docs/RE/settings/0005).
//
// im.elf builds its setting models from the NAND store at boot. The launcher's a5k_bkreload
// replaces the store RAM image with the card's Backup.bin afterwards, but the models keep the
// boot values until something re-initialises them. engineResync() asks the stock code to do
// that for the CURRENT shooting mode, the same call the stock mode selector makes:
// CmnViewBigModelUtil::setInitForRec(view, mode 0 = "the mode stored in 0x10708BF", ...).
// It re-reads the store; it does not write the models' old values back.
//
// Used by a5kresync.so (one-shot, injected by the launcher right after the reload) and by
// a5kinproc.so at start (fallback, only when the reload marker exists and no resync is recorded).
#pragma once

namespace a5kinproc {

class Engine;

typedef void (*ResyncLog)(const char *fmt, ...);

enum ResyncResult {
    RESYNC_OK      = 0,   // setInitForRec ran to its end (marker 0x10708B9 == 2 afterwards)
    RESYNC_NOT_NOW = 1,   // camera not in a state where a rec re-init is right (retry later)
    RESYNC_FAIL    = 2    // unresolved engine / no live view / call did not complete
};

// tmpfs markers (RAM only)
extern const char *const RESYNC_RELOAD_MARKER;   // written by the launcher after a5k_bkreload
extern const char *const RESYNC_DONE_MARKER;     // written by engineResync on RESYNC_OK

// One attempt. `why` (may be 0) receives a one-line reason.
int engineResync(Engine *eng, ResyncLog log, char *why, int whyLen);

// True when a reload happened in this boot and no resync is recorded yet: the engine may still
// hold the boot-time (NAND) values, and a setting write would store them back (settings/0005 §3).
bool resyncPending();

// a5kinproc start hook: if resyncPending(), try engineResync for up to `waitSec` seconds
// (it waits while the camera is not in shooting). Returns the last ResyncResult, or -1 when
// nothing was pending.
int resyncIfReloaded(Engine *eng, ResyncLog log, int waitSec);

}  // namespace a5kinproc
