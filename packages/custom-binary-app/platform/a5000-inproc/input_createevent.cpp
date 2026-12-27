// a5000 in-process Input adapter — ENGINE input path (route (b), TRACKB_INPROCESS §21).
//
// In Diadem (the native shooting UI) event0 (the uinput "D keyboard") is never fed:
// snd_InfraInputEvent_to_InputServant (libObj 0x37F2D4) forwards to InputServant only
// in app mode. Native keys arrive as view Events via the single confluence point
//     InputService::createEvent(this, id, type)   (libObj 0x37F854)
// We REIMPLEMENT createEvent in my_createEvent (record the id + do the same new+ctor)
// and patch its entry with a non-destructive absolute Thumb jump (LDR.W PC,[PC,#0]).
// Stock input keeps working; we observe every input id and feed it to uicore.
//
// id encoding: id = 0x15010000 | (code<<4) | edge. code: CENTER 0x06, UP 0x07,
// DOWN 0x08, RIGHT 0x09, LEFT 0x0a, DELETE 0x10, MENU 0x11. We translate each code to
// the a5000 ISV raw scan code so the existing a5000 keymap (platform/a5000/keymap.cpp)
// maps raw -> abstract action unchanged.
//
// EDGE polarity (re-measured in the emulator manual-inject repro, 2026-11-16): the
// PHYSICAL key-down carries edge==2 and the key-UP edge==1 -- the OPPOSITE of the §21.2
// note. Proof: with `sendkey <k> 400` the edge==2 id is recorded at the START of the
// 400 ms hold (press) and the edge==1 id at its END (release). uicore expects value=1 on
// key-DOWN (press) and value=0 on key-up, so every screen does `if (value==0) return` to
// act once per press. The old decode `value=(edge==1)?1:0` therefore delivered our action
// on the RELEASE edge and DROPPED the press. That is why a normal device tap never drove
// our UI while the stock path (which acts on press) did -- "keys go to stock". The §22
// demo only worked because a deliberate 400 ms HOLD also delivered the release edge.
// Fixed below: key-DOWN (edge!=1, i.e. 2) -> value 1.
#include "uicore/platform.h"
#include "uicore/keymap_shoot.h"
#include "uicore/log.h"
#include "engine.h"
#include "cautions.h"
#include "worker_watch.h"
#include "zoom_keys.h"
#include "menu_wake.h"
#include "mode_dial_down.h"
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>

using namespace uicore;

// HAND-TO-STOCK (display_rigel.cpp): while a stock view owns the panel we release
// input to the stock engine. handToStock_active() gates our key consume; _poll()
// (called every frame below) decides when the stock view closed and we resume.
namespace a5kinproc { bool stockViewKeys(); bool handToStock_active(); bool handToStock_poll(); bool handToStock_keyIsOurs(); bool handToStock_viewUp(); void handToStock_workerHung(); bool stockShooting_acceptMenu(); bool stockShooting_consumeDisp(); void funcModeTick(); void shutterEvent(int down, bool fullPress); extern volatile unsigned g_shutterPress, g_moviePress; }
// Zoom lever events (TELE 0x22 / WIDE 0x23, both edges and the repeats of a held lever). The camera
// model reads fast while this count moves, so the zoom bar follows the lens (display/0016 s22).
namespace a5kinproc { volatile long g_nativeKeyMs; }          // last press given to stock as a native custom key
namespace a5kinproc { static volatile unsigned g_zoomLever; unsigned zoomLeverCount() { return g_zoomLever; } }

// evdev (/dev/input/event0) record. We define it locally rather than include
// <linux/input.h> because that header's EV_KEY macro clashes with uicore's
// EV_KEY enum. Layout on the 32-bit ARM guest: timeval(2*long) + u16 type +
// u16 code + s32 value = 16 bytes (matches struct input_event).
namespace { struct Ev0Rec { long sec, usec; unsigned short type, code; int value; };
            enum { EVDEV_EV_KEY = 1 }; }

namespace {

// libObj offsets (Thumb FUNCs)
enum { OFF_createEvent = 0x37F854, OFF_Event_ctor = 0x7042D4 };

// Native-mode CONTROL-WHEEL ROTATION hook. In native Diadem mode the dial reaches
// neither evdev nor createEvent (real-device confirmed: dial-only -> 0 events on both).
// The dial driver callback that IS invoked, view-mode-independent, is
//   InfraDial::eventReceiveCallback = sub_710370 @ libObj 0x710370 (OSAL queue-cb for
//   the dial queue 0x11B02AA). a1 = InfraDialEventDataRecord {local_key_code,
//   degree_per_sec(SIGNED), ex_info}; direction = sign of a1[1] (>=0 CW -> 525, <0 CCW
//   -> 526). Its own epilogue is `return osal_free_msg(18547370)`, so our detour MUST
//   free that msg (else the OSAL pool leaks and the engine starves). We CONSUME (do not
//   run the original), which is safe: at entry no semaphore is held and no InfraDial
//   state is mutated yet, and the av-cam side owns the delta math. (RE: subagent trace
//   + bytes; sub_710370 prologue e92d4ff0/b08f/4bb1 confirmed.)
enum { OFF_InfraDialRecv  = 0x710370,    // InfraDial::eventReceiveCallback (Thumb)
       OFF_osal_free_msg  = 0x0E12D4,    // j_osal_free_msg veneer (BX pc -> ARM plt); Thumb-callable
       DIAL_FREE_MSG_ID   = 18547370 };  // 0x11B02AA dial queue id, freed in the epilogue
// InputService::reloadTimer_MSS_UI (Thumb): restarts the stock idle timers (auto power-off and the
// idle-seconds event). The stock calls it for every user operation, after createEvent. A key of ours
// still gets it there; a wheel step does not, because our hook takes it before InputService sees it.
enum { OFF_reloadIdleTimers = 0x380020, RELOAD_PROLOGUE = 0xB5B0 };

// --- SPSC ring: producer = my_createEvent (engine thread), consumer = poll() -----
volatile unsigned g_ring[512];
volatile long     g_ringMs[512];   // when each ring entry was recorded (key->paint latency, input/0004)
static volatile bool g_ringHalfPress[512];
static volatile bool g_ringStock[512];      // a press meant for us that went to stock (worker hung): our UI must not act on it too
static volatile unsigned char g_ringZoom[512];
static volatile unsigned g_ringWakeMenu[512];
static volatile bool g_ringKept[512];       // ours although stock still had the screen: outlives the hand-off
static volatile unsigned g_lastPress;      // code of the last key pressed, whoever it went to
static volatile long     g_moviePressMs;   // last MOVIE press, 0 = handled
volatile unsigned g_head;        // producer cursor
volatile unsigned g_tail;        // consumer cursor (poll thread only)
static unsigned g_stockBefore;   // past observations from the stock owner
static a5kinproc::MenuWake g_menuWake;

// resolved addresses / patch state
unsigned long g_evctor;          // (libObj + OFF_Event_ctor) | 1
unsigned long g_target;          // createEvent entry
unsigned char g_save[8];
int           g_patched;

// --- native dial hook state (sub_710370) ----------------------------------------
unsigned long g_dial_libobj;             // libObj base (for osal_free_msg)
unsigned long g_dial_target;             // sub_710370 entry
unsigned char g_dial_save[8];
int           g_dial_patched;
volatile unsigned g_dial_cw, g_dial_ccw; // producer (hook) counters (one per DETENT)
unsigned      g_dial_cw_seen, g_dial_ccw_seen;   // consumer (poll) cursors
volatile long g_dial_emit_ms;            // producer: time of the last counted detent
volatile int  g_dial_last_cw = -1;       // producer: sign of the last emitted detent (-1 = none)
int           g_dial_invert = 0;         // A5K_DIAL_INVERT: swap CW/CCW (differently-wired body)
// DEVICE-PROVEN direction decode (2026-11-18, a5000 @172.16.1.151, raw a1[] capture; see
// re/input/dial_quickmenu_full.md). The InfraDial msg is {local_key_code, degree_per_sec
// (SIGNED), ex_info}. a1[0] is CONSTANT (always 22) -- it does NOT encode direction, so the
// earlier a1[0]-binding theory was wrong (it bound 22->CW once and then read every turn,
// including CCW, as CW). The SIGN of a1[1] IS the direction and never flips spuriously: CW
// emits only {+n,0} samples, CCW only {-n,0}. The lone noise is a1[1]==0 (detent zero-
// crossing, no direction) -- the old `deg>=0?CW:CCW` miscounted zeros as CW and leaked a
// phantom CW out of every CCW click (the "CCW read as CW" reversal bug). my_dialRecv now
// ignores a1[1]==0 and takes direction = sign(a1[1]). Debounce: dedup SAME-direction repeats
// within DIAL_DETENT_MS (collapses the same-ms double samples on a fast spin while keeping
// ~1 step per physical detent); a reversal registers immediately (the sign is trustworthy).
// Tunable: raise DIAL_DETENT_MS if a single detent double-steps / lower for faster scroll.
static const long DIAL_DETENT_MS = 50;

// --- input OWNERSHIP + fail-safe (TRACKB §21, input-consume) ---------------------
// When our UI is alive it OWNS the key events: my_createEvent returns NULL for the
// keys we handle, and every stock createEvent caller null-checks the return and then
// simply drops the event (verified in libObj.so.c: `if (Event != nullptr) { addParameter;
// post; }`), so the stock views never see the key -> our UI, not stock, acts on it.
// Fail-safe: poll() (our worker loop) refreshes the heartbeat every frame. If the worker
// hangs or dies, it goes stale and consume AUTO-DISABLES, so keys flow back to
// the stock camera -> the device never goes input-dead (brick-safe). Non-key events
// (touch/dial/internal 0x1700xxxx/0x1101xxxx) ALWAYS pass through untouched.
volatile int  g_own   = 0;       // our UI claims key input (set by poll())
// Worker heartbeat, refreshed by poll() AND by uicore::beat(), which the core calls between the steps of
// every long pass (each loop phase, each menu row, each text run; input/0004). Slow is not hung: see
// worker_watch.h for when keys go back to stock.
static WorkerWatch g_worker;

static long mono_ms() {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

#ifndef A5K_DISP_KEY_CODE
#define A5K_DISP_KEY_CODE 0x07u   // DISP = wheel-UP tact key (display/0005); unverified on device
#endif
static int codeToIsv(unsigned code);     // fwd: "do we handle this key?" gate for consume

// An Android app is in front (ScalarView exists): the stock ScalarAppfwIF::IsViewModeDiadem (libObj
// 0x7098B8, a plain read of one global) returns 0. InputServant has already written the key to evdev
// before createEvent, so a key taken here only blocks the native pull-back, and the polled funcMode
// gate can notice the switch seconds late (input/0006 s9, E5: 5.6 s, 6 keys and every jog step lost).
// Read it live on every key and dial step instead.
static bool appInFront(unsigned long libObj) {
    typedef int (*fn)(void);
    return libObj && ((fn)((libObj + 0x7098B8) | 1UL))() == 0;
}

typedef void (*evctor_fn)(void *, unsigned int, unsigned char, unsigned char);

// Our replacement for InputService::createEvent(this, id, type). For a key event
// (0x1501xxxx) we (1) record the id for our poll(), and (2) if our UI owns input and
// it is a key we handle, return NULL to CONSUME it (stock drops it). Everything else
// (and keys while our UI is not alive -- fail-safe) is reconstructed exactly like the
// stock function (new 0x10 + Event ctor; the glibc heap is shared, §21 proven) so the
// engine/touch/dial path is never disturbed.
#ifdef A5K_DEBUG
// Debug trace (boot/0029 s5b): every 0x15xxxxxx event with the consume decision and the state it saw.
struct KTrace { unsigned id; long ms; short own; short dec; long hbAge; short mapped; };
static KTrace g_kt[256]; static volatile unsigned g_ktHead = 0; static unsigned g_ktTail = 0;
static void ktRec(unsigned id, int dec) {
    unsigned i = __sync_fetch_and_add(&g_ktHead, 1) & 255;
    long now = mono_ms();
    g_kt[i].id = id; g_kt[i].ms = now; g_kt[i].own = (short)g_own; g_kt[i].dec = (short)dec; g_kt[i].hbAge = now - g_worker.beatMs;
    g_kt[i].mapped = codeToIsv((id >> 4) & 0xFFFu) >= 0;
}
static void traceKey(unsigned id, int dec) {
    const unsigned code = (id >> 4) & 0xFFFu;
    const bool down = code == ModeDialDown::PRIMARY || code == ModeDialDown::COMPANION;
    if ((id >> 24) == 0x15u && code != 0x25u && code != 0x2bu && ((id & 0xFu) != 4u || down))
        ktRec(id, dec);
}
#define KTRACE(id, dec) traceKey((id), (dec))
#else
#define KTRACE(id, dec) do { } while (0)
#endif
// Press/release pairing (boot/0029 s5b): a key is wholly ours or wholly stock's. The decision is made
// on the press and the release follows it, whatever the ownership state is by the time the release
// arrives (the press itself often changes it: our MENU opens a screen, an action hands off to stock).
static volatile bool g_keysHeld;            // before our UI runs
enum PressRoute { NO_PRESS, STOCK_PRESS, CFW_PRESS, NATIVE_CUSTOM_PRESS, KEPT_PRESS, WAKE_MENU_PRESS, MESSAGE_PRESS };
static volatile unsigned char g_pressDec[4096];
static unsigned g_nativeShootingKeys;
static const unsigned DOWN_OPENS_MODE_DIAL = 1u << SK_COUNT;
static ModeDialDown g_modeDialDown;
static ZoomKeys g_zoomKeys;

static unsigned nativeShootingKeyBit(unsigned code) {
    switch (code) {
        case 0x06: return 1u << SK_CENTER;
        case 0x08: return 1u << SK_DOWN;
        case 0x09: return 1u << SK_RIGHT;
        case 0x0a: return 1u << SK_LEFT;
        case 0x10: return 1u << SK_C1;   // The ?/Delete button is a custom key only in shooting.
        default: return 0;
    }
}

// For a key or a wheel step that is ours if the worker lives. With the worker hung, the stock camera gets the
// screen as well as the key: its view would open under our last frame, and the user could not see it.
static bool workerAlive(long now) {
    if (g_worker.alive(now)) return true;
    if (g_worker.beatMs) a5kinproc::handToStock_workerHung();
    return false;
}

static void *passEvent(unsigned int id, unsigned char type) {
    void *e = malloc(0x10);                   // pass-through: reimplement the stock function
    ((evctor_fn)g_evctor)(e, id, type, 1);    // Event::Event(e, id, type, 1)
    return e;
}
static void pushKey(unsigned id, long now, bool half, bool kept, bool stock, ZoomKeys::Route zoom, unsigned wakeMenu = 0) {
    const unsigned i = g_head;
    const unsigned slot = i & 511;
    if (i - g_tail >= 512) {
        g_zoomKeys.cancelPlay();
        g_menuWake.invalidate();
    }
    g_ringMs[slot] = now;
    g_ring[slot] = id;
    g_ringHalfPress[slot] = half;
    g_ringKept[slot] = kept;
    g_ringStock[slot] = stock;
    g_ringZoom[slot] = zoom;
    g_ringWakeMenu[slot] = wakeMenu;
    __sync_synchronize();
    g_head = i + 1;
}

static void *zoomEvent(unsigned id, unsigned char type, unsigned code, long now, bool app) {
    struct Press { ZoomKeys::Route route; bool kept; };
    static Press presses[2];
    Press &press = presses[code - 0x22u];
    const unsigned edge = id & 0xFu;
    const bool down = edge != 1u;
    ++a5kinproc::g_zoomLever;
    if (edge == 2u) {
        press.route = g_zoomKeys.owner(now);
        press.kept = !app && !g_own && press.route == ZoomKeys::OWNED && a5kinproc::handToStock_keyIsOurs();
        if (app || (!g_own && !press.kept) || press.route == ZoomKeys::SHOOTING ||
            (press.route != ZoomKeys::NATIVE && !workerAlive(now))) {
            press.route = ZoomKeys::NATIVE;
            press.kept = false;
        }
    }
    const Press paired = press;
    if (down && !paired.kept) g_lastPress = code;
    if (!down) {
        press.route = ZoomKeys::NATIVE;
        press.kept = false;
    }
    if (paired.route != ZoomKeys::NATIVE) {
        if ((edge == 2u || !down) && !app)
            pushKey(id, now, false, paired.kept, false, paired.route);
        KTRACE(id, down ? 1 : 4);
        return 0;
    }
    KTRACE(id, down ? 0 : 5);
    return passEvent(id, type);
}

__attribute__((used))
static void *my_createEvent(void *self, unsigned int id, unsigned char type) {
    (void)self;
    if ((id & 0xFFFF0000u) == 0x15010000u) {        // key namespace
        unsigned code = (id >> 4) & 0xFFFu;
        const unsigned edge = id & 0xFu;
        const bool down = edge != 1u;
        long now = mono_ms();
        const bool app = appInFront(g_target - OFF_createEvent);
        if (code == 0x22u || code == 0x23u) return zoomEvent(id, type, code, now, app);
        // Our UI is not up yet (early_hold.cpp): a menu key must not open a stock screen.
        if (g_keysHeld && edge == 2u && !app && g_pressDec[code] == NO_PRESS &&
            (codeToIsv(code) >= 0 || code == ModeDialDown::COMPANION)) {
            KTRACE(id, 13);
            g_pressDec[code] = CFW_PRESS;
            return 0;
        }
        // A stock message is behind ours. It would close on MENU or PLAY and hand the key on to the stock view
        // below, so every button of ours reaches it as the center button. Our screen gets the real key.
        const a5kinproc::CoverKey cover = app ? a5kinproc::COVER_NONE : a5kinproc::coverKey();
        if (g_pressDec[code] == MESSAGE_PRESS ||
            (edge == 2u && g_pressDec[code] == NO_PRESS && cover == a5kinproc::COVER_ANY_BUTTON &&
             (codeToIsv(code) >= 0 || code == ModeDialDown::COMPANION))) {
            const bool press = g_pressDec[code] == NO_PRESS;
            g_pressDec[code] = down ? MESSAGE_PRESS : NO_PRESS;
            if (code == ModeDialDown::COMPANION || (down && !press)) return 0;
            pushKey(id, now, false, false, !a5kinproc::coverShown(), ZoomKeys::NATIVE);
            KTRACE(id, down ? 11 : 12);
            return passEvent(0x15010060u | edge, type);
        }
        if (code == 0x11u) {
            const unsigned route = g_pressDec[code];
            if (route == WAKE_MENU_PRESS || route == STOCK_PRESS || route == NO_PRESS) {
                const a5kinproc::MenuEdge decision = a5kinproc::menuEdge(edge, route == WAKE_MENU_PRESS);
                if (decision != a5kinproc::MENU_NEW_PRESS) {
                    const bool consumed = decision == a5kinproc::MENU_OWNED_EDGE;
                    if (!down) {
                        g_pressDec[code] = NO_PRESS;
                        KTRACE(id, consumed ? 4 : 5);
                    }
                    return consumed ? 0 : passEvent(id, type);
                }
            }
        }
        const bool mapped = codeToIsv(code) >= 0;
        const bool own = g_own && !app && cover != a5kinproc::COVER_STOCK; // read once: workerAlive() can take the ownership away
        const unsigned nativeKeys = __sync_fetch_and_or(&g_nativeShootingKeys, 0u);
        if (code == ModeDialDown::PRIMARY || code == ModeDialDown::COMPANION) {
            const bool unpaired = g_pressDec[code] == NO_PRESS;
            const bool armed = own && edge == 2u && unpaired && (nativeKeys & DOWN_OPENS_MODE_DIAL) &&
                               workerAlive(now);
            const ModeDialDown::Route route = g_modeDialDown.event(code, edge, armed, unpaired);
            if (route != ModeDialDown::PASS) {
                if (route == ModeDialDown::OPEN) {
                    __sync_lock_test_and_set(&g_nativeShootingKeys, 0u);
                    g_lastPress = code;
                    pushKey(id, now, false, false, false, ZoomKeys::NATIVE);
                }
                KTRACE(id, route == ModeDialDown::OPEN ? 9 : 10);
                return 0;
            }
        }
        // A native custom gesture goes straight to stock, including its release.
        // Do not put either edge in the CFW event ring.
        if (g_pressDec[code] == NATIVE_CUSTOM_PRESS) {
            if (!down) g_pressDec[code] = NO_PRESS;
            KTRACE(id, down ? 6 : 7);
            return passEvent(id, type);
        }
        if (down && own && g_pressDec[code] == NO_PRESS &&
            (nativeKeys & nativeShootingKeyBit(code)) && workerAlive(now)) {
            g_pressDec[code] = NATIVE_CUSTOM_PRESS;
            a5kinproc::g_nativeKeyMs = now;
            KTRACE(id, 6);
            return passEvent(id, type);
        }
        // A stock view closed on the last key and our worker has not taken the screen back yet: the next
        // press is for our UI, not for the stock shooting screen (input/0004 s7). The fail-safe stays: a
        // hung worker or an app in front leaves the key with stock. Only a fresh press (edge 2) decides:
        // the repeats of the held key that closed the view are not a second press.
        const bool kept = (id & 0xFu) == 2u ? !g_own && !app && mapped && a5kinproc::handToStock_keyIsOurs() &&
                                                  workerAlive(now)
                                            : g_pressDec[code] == KEPT_PRESS;
        // Consume only the buttons we handle (the control-wheel rotation does not
        // come through createEvent).
        const bool ours = down && !kept && own && mapped && workerAlive(now);
        // Record which native shooting context actually gave us this MENU
        // press. A handoff racing the live check invalidates its generation.
        const unsigned wakeEpoch = code == 0x11u && edge == 2u && !own && !kept && !app ? g_menuWake.stamp() : 0;
        const bool canWake = wakeEpoch && a5kinproc::stockShooting_acceptMenu();
        const bool wakeMenu = canWake && workerAlive(now);
        if (canWake && !wakeMenu) g_menuWake.invalidate();
        bool shutterPressEdge = false;
        // Observe the primary S1 code and the full-press S2 code. The other
        // S1 codes fan out to stock views and can repeat while held.
        if (code == 0x02u || code == 0x03u) {
            static bool held[2];
            bool &wasHeld = held[code - 0x02u];
            shutterPressEdge = down && !wasHeld;
            wasHeld = down;
        }
        if (down) {
            if (!kept) g_lastPress = code;       // the key that closed the stock view decides the exit
            if (code == 0x05u) { g_moviePressMs = now; a5kinproc::g_moviePress++; }
            if (code == 0x02u) a5kinproc::g_shutterPress++;
        }
        if (!app) {
            pushKey(id, now, shutterPressEdge && g_own, kept, down && own && mapped && !ours,
                    ZoomKeys::NATIVE, wakeMenu ? wakeEpoch : 0);
            if ((id & 0xFu) == 2u && code == 0x0fu && ours) g_zoomKeys.play(now);
        }
        // Shutter (S1 fan-out 0x02/0x25/0x2b, S2 0x03): never consumed; noted for the
        // capture hold (display_rigel.cpp, boot/0029 item 5). Low nibble = edge (1 = release).
        if (code == 0x02u || code == 0x03u || code == 0x25u || code == 0x2bu)
            a5kinproc::shutterEvent(down, code == 0x03u && shutterPressEdge);
        if (!down) {                              // release: same fate as its press
            int consumed = g_pressDec[code] == CFW_PRESS || kept;   // no press seen (held before the hook) -> stock's
            g_pressDec[code] = NO_PRESS;
            KTRACE(id, consumed ? 4 : 5);
            if (consumed) return 0;
            return passEvent(id, type);
        }
        if (kept) {
            KTRACE(id, 8);
            g_pressDec[code] = KEPT_PRESS;
            return 0;
        }
        if (ours) {
            // This input may open a menu or an on-screen picker before the next poll.
            __sync_lock_test_and_set(&g_nativeShootingKeys, 0u);
            KTRACE(id, 1);
            g_pressDec[code] = CFW_PRESS;
            return 0;                               // CONSUME: caller null-checks -> stock drops it
        }
        // The recorded wake press survives a capture hold ending in the same poll.
        if (wakeMenu) { KTRACE(id, 2); g_pressDec[code] = WAKE_MENU_PRESS; return 0; }
        // DISP (display/0005 §3-§4①, 0008): a leaked DISP makes stock enter funcMode 23
        // (ViewShootingInfoDisp, path-B FbContainer submit) which our detour-swap cannot cover and
        // which then sticks. Swallow it while stock is in a native SHOOTING funcMode. On the a5000
        // DISP is the control-wheel UP tact key (KEY_TACT_UP = 0x07, same code codeToIsv maps to
        // NAV_UP) [UNVERIFIED on device: if DISP is another code, set A5K_DISP_KEY_CODE]. Never
        // consumed inside a stock view (funcMode 21/23) or when the mode is unknown.
        if (!g_own && !app && code == A5K_DISP_KEY_CODE && a5kinproc::stockShooting_consumeDisp()) { KTRACE(id, 3); g_pressDec[code] = CFW_PRESS; return 0; }
        g_pressDec[code] = STOCK_PRESS;           // passed to stock: its release goes to stock too
    }
    KTRACE(id, 0);
    return passEvent(id, type);
}

static bool patchCreateEvent(unsigned long libObj) {
    if (g_patched) return true;                          // held since before our UI ran
    g_evctor = (libObj + OFF_Event_ctor) | 1UL;
    g_target = libObj + OFF_createEvent;
    unsigned long page = g_target & ~0xfffUL;
    if (mprotect((void *)page, 0x2000, PROT_READ | PROT_WRITE | PROT_EXEC)) return false;
    memcpy(g_save, (void *)g_target, 8);
    unsigned char *t = (unsigned char *)g_target;
    t[0]=0xDF; t[1]=0xF8; t[2]=0x00; t[3]=0xF0;          // LDR.W PC,[PC,#0]
    unsigned long tgt = ((unsigned long)&my_createEvent) | 1UL;
    memcpy(t + 4, &tgt, 4);
    __builtin___clear_cache((char *)g_target, (char *)g_target + 8);
    mprotect((void *)page, 0x2000, PROT_READ | PROT_EXEC);
    g_patched = 1;
    return true;
}

static bool createEventIsStock(unsigned long libObj) {
    static const unsigned char want[8] = { 0xf8, 0xb5, 0x10, 0x20, 0x00, 0xaf, 0x0e, 0x46 };
    return memcmp((const void *)(libObj + OFF_createEvent), want, sizeof want) == 0;
}

static void unpatchCreateEvent() {
    if (!g_patched) return;
    unsigned long page = g_target & ~0xfffUL;
    if (mprotect((void *)page, 0x2000, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        memcpy((void *)g_target, g_save, 8);
        __builtin___clear_cache((char *)g_target, (char *)g_target + 8);
        mprotect((void *)page, 0x2000, PROT_READ | PROT_EXEC);
        g_patched = 0;
    }
}

// ---- native dial hook (sub_710370) ----------------------------------------------
// Fail-safe teardown is reentrant: unpatchDialHook() can be called CONCURRENTLY by the
// worker thread (CreateEventInput::shutdown) AND the OSAL dispatcher thread (my_dialRecv
// self-heal when the heartbeat goes stale). Two un-serialized callers racing the
// mprotect(RWX)->memcpy->mprotect(RX) sequence can let one thread flip the page back to
// R-X while the other is mid-memcpy -> SIGSEGV -> engine watchdog reboot (a teardown
// crash). CAS the patched flag so exactly ONE thread performs the restore; the loser
// returns immediately. (Mirrors the g_vh.lock serialization the VDF hook already uses.)
static void unpatchDialHook() {
    if (!__sync_bool_compare_and_swap(&g_dial_patched, 1, 0)) return;   // single executor
    unsigned long page = g_dial_target & ~0xfffUL;
    if (mprotect((void *)page, 0x2000, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        memcpy((void *)g_dial_target, g_dial_save, 8);
        __builtin___clear_cache((char *)g_dial_target, (char *)g_dial_target + 8);
        mprotect((void *)page, 0x2000, PROT_READ | PROT_EXEC);
    } else {
        g_dial_patched = 1;   // mprotect failed (unreachable in practice): allow a retry
    }
}

// Our detour for InfraDial::eventReceiveCallback. CONSUME: record the direction, free
// the dial msg (the stock epilogue), return 0 -- the stock engine never sees the dial,
// so there is no double-step in shooting mode. Fail-safe: if our UI is not alive, we
// self-heal (restore the stock callback so the dial works normally again) and still
// free this msg. Runs on the OSAL dispatcher thread -> minimal work, no logging here.
// Not ours (a stock screen owns input during a hand-off, or the worker is gone): restore the stock
// callback and run it for THIS event too, so the stock view gets every detent (menu/0012: dropping
// the event here lost the first wheel step in a stock screen, and the hook then stayed off for the
// rest of the session). A hand-off sets g_dial_handback; poll() re-installs the hook once our UI owns
// input again. With the worker gone nothing re-installs it.
volatile int g_dial_handback;
__attribute__((used))
static int my_dialRecv(int *a1, int a2) {
    typedef int (*free_fn)(unsigned long);
    free_fn freemsg = (free_fn)((g_dial_libobj + OFF_osal_free_msg) | 1UL);
    if (!g_own || appInFront(g_dial_libobj) || !workerAlive(mono_ms())) {   // app in front: the step goes to the app (input/0006 s9)
        g_dial_handback = 1;                     // poll() takes it back once the worker runs again
        unpatchDialHook();                       // hand the dial back to stock
        if (!g_dial_patched) {                   // restored (by us or a concurrent teardown): run stock
            typedef int (*recv_fn)(int *, int);
            return ((recv_fn)(g_dial_target | 1UL))(a1, a2);
        }
        return freemsg(DIAL_FREE_MSG_ID);        // restore failed (mprotect): drop, as before
    }
    if (a1) {
        long now = mono_ms();
        // DEVICE-PROVEN (2026-11-18, a5000 @172.16.1.151 raw a1[] capture): a1[0] is a
        // CONSTANT dial key code (always 22) -- it is NOT the direction. The signed velocity
        // a1[1] (degree/sec) IS the direction and its sign NEVER flips spuriously: a CW turn
        // emits only {+n, 0} samples, a CCW turn only {-n, 0}. The sole noise is a1[1]==0 (the
        // detent zero-crossing, no direction). The old `deg>=0?CW:CCW` counted those zeros as
        // CW, leaking a phantom CW out of every CCW click (the "CCW read as CW" reversal bug);
        // the later a1[0]-binding made it total (a1[0] is constant -> everything bound to CW).
        // Fix: ignore a1[1]==0; direction = sign(a1[1]); dedup same-direction repeats within
        // DIAL_DETENT_MS; a reversal registers immediately (the sign is fully trustworthy).
        // env A5K_DIAL_INVERT=1 swaps CW/CCW for a differently-wired body (a6400 portability).
        int deg = a1[1];
        if (deg != 0) {
            int cw = (deg > 0) ? 1 : 0;
            if (g_dial_invert) cw = !cw;
            bool emit = (cw != g_dial_last_cw) || (now - g_dial_emit_ms) >= DIAL_DETENT_MS;
            if (emit) {
                if (cw) g_dial_cw++; else g_dial_ccw++;
                g_dial_emit_ms = now;
                g_dial_last_cw = cw;
            }
        }
    }
    return freemsg(DIAL_FREE_MSG_ID);            // CONSUME: stock never sees the dial
}

static bool patchDialHook(unsigned long libObj) {
    const char *inv = getenv("A5K_DIAL_INVERT");
    if (inv && *inv) g_dial_invert = (int)strtol(inv, 0, 0);
    g_dial_libobj = libObj;
    g_dial_target = libObj + OFF_InfraDialRecv;
    unsigned long page = g_dial_target & ~0xfffUL;
    if (mprotect((void *)page, 0x2000, PROT_READ | PROT_WRITE | PROT_EXEC)) return false;
    memcpy(g_dial_save, (void *)g_dial_target, 8);
    unsigned char *t = (unsigned char *)g_dial_target;
    t[0]=0xDF; t[1]=0xF8; t[2]=0x00; t[3]=0xF0;          // LDR.W PC,[PC,#0]
    unsigned long tgt = ((unsigned long)&my_dialRecv) | 1UL;
    memcpy(t + 4, &tgt, 4);
    __builtin___clear_cache((char *)g_dial_target, (char *)g_dial_target + 8);
    mprotect((void *)page, 0x2000, PROT_READ | PROT_EXEC);
    g_dial_patched = 1;
    return true;
}

// createEvent code -> a5000 ISV raw scan code (platform/a5000/keymap.cpp bindings).
//
// code = the createEvent id code field (id = 0x15010000|(code<<4)|edge). Ground truth
// is the firmware's own key->event table (viewUnified2.so @0x46A2F4, {hw_key, event_id})
// cross-decoded with libObj's key-name table (@0xEE1078). HW-confirmed by the real-device
// log: center=0x06, MENU=0x11. Directions are 0x07/0x08/0x09/0x0a (KEY_TACT_UP/DOWN/
// RIGHT/LEFT) -- the firmware table, matching this map's original values.
//
// IMPORTANT (real-device log interpretation): the "burst" of 0x22/0x23/0x25/0x2b/0x02
// that looked like unmapped directions is NOT directions -- 0x22=TELE(zoom), 0x23=WIDE
// (zoom), and 0x02/0x25/0x2b are the SAME physical key, shutter half-press S1 (hw 0x1F1),
// fanned out to three view categories. S1 is never mapped to a consumed key, zoom only while g_zoomOurs.
// The primary S1 press edge separately requests a menu exit while stock still sees
// the shutter press and release it needs for AF and capture.
// Control-wheel ROTATION reuses the a5000 keymap's dial scan codes (keymap.cpp:
// CTX_MENU CW->NAV_DOWN / CCW->NAV_UP, CTX_SHOOTING -> exposure step).
enum { ISV_DIAL_CW = 525, ISV_DIAL_CCW = 526 };

static int codeToIsv(unsigned code) {
    switch (code) {
        case 0x06: return 232;   // ENTER / center  -> ACT_CONFIRM   [HW-confirmed]
        case 0x07: return 103;   // UP              -> ACT_NAV_UP     (KEY_TACT_UP)
        case 0x08: return 108;   // DOWN            -> ACT_NAV_DOWN   (KEY_TACT_DOWN; alt 0x3d NOT mapped -> no double)
        case 0x09: return 106;   // RIGHT           -> ACT_NAV_RIGHT  (KEY_TACT_RIGHT)
        case 0x0a: return 105;   // LEFT            -> ACT_NAV_LEFT   (KEY_TACT_LEFT)
        case 0x0f: return 207;   // LANC playback   -> ACT_PLAYBACK
        case 0x10: return 595;   // DELETE / trash  -> ACT_DELETE
        case 0x11: return 514;   // MENU            -> ACT_MENU       [HW-confirmed]
        default:   return -1;    // shutter 0x02/0x25/0x2b, idle etc. -> pass to stock
    }
}

class CreateEventInput : public Input {
public:
    explicit CreateEventInput(a5kinproc::Engine *eng) : eng_(eng), ev0fd_(-1) {}

    bool init() {
        if (!eng_ || !eng_->ok()) { logf("input: engine not resolved -> keys inert"); return true; }
        bool ok = patchCreateEvent(eng_->libObj());
        g_tail = g_stockBefore = g_head; // drop any pre-hook backlog
        g_worker.beatMs = 0; g_polled = false;   // gaps are logged from the first poll on (g_own is 0 before it)
        uicore::beat_set(hbBeat);        // long core passes keep the heartbeat fresh (input/0004)
        logf("input: createEvent hook @libObj+0x37F854 %s", ok ? "installed" : "FAILED");
        // Control-wheel ROTATION does NOT come through createEvent on the real
        // device (confirmed: dial-only rotation -> 0 createEvent events). It arrives
        // on the virtual evdev /dev/input/event0 as EV_KEY 525 (CW) / 526 (CCW)
        // (CLAUDE.md §5). event0 is the uinput "D keyboard" im.elf creates; it is not
        // grabbed, so an extra in-process reader is safe and needs no ABT (we are
        // already inside im.elf, a front-view owner). Keys stay on the createEvent
        // hook; event0 is read ONLY for the dial (so buttons are not double-counted).
        ev0fd_ = ::open("/dev/input/event0", O_RDONLY | O_NONBLOCK);
        logf("input: /dev/input/event0 %s (app-mode dial reader)", ev0fd_ >= 0 ? "opened" : "FAILED");
        // Native-mode control-wheel ROTATION: hook InfraDial::eventReceiveCallback
        // (sub_710370), the view-mode-independent dial driver callback. This is THE
        // native dial path (evdev/createEvent get nothing in native mode).
        bool dok = patchDialHook(eng_->libObj());
        logf("input: InfraDial hook @libObj+0x710370 %s (native dial)", dok ? "installed" : "FAILED");
        return true;
    }

    // The worker's liveness beat (also installed as uicore::beat()). Logs the gaps that approach the
    // fail-safe window (> 1.5 s) so the worst observed gap can be read from ui.log.
    static void hbBeat() {
        if (g_polled && !pthread_equal(pthread_self(), g_workerThread)) return;   // only the worker's own progress counts
        long n0 = mono_ms(), gap = g_worker.beatMs ? n0 - g_worker.beatMs : 0;
        g_worker.beat(n0);
        static long worst = 0;
        if (!g_polled) return;           // before the first poll g_own is 0: no key depends on the beat yet
        if (gap > 1500) logf("input: heartbeat gap %ld ms%s", gap, gap > worst ? " (worst so far)" : "");
        if (gap > worst) worst = gap;
    }

#ifdef A5K_DEBUG
    // Test of the fail-safe: /android/a5k/hang = seconds the worker stops for, without a beat.
    static void hangTest() {
        int fd = ::open("/android/a5k/hang", O_RDONLY);
        if (fd < 0) return;
        char b[16]; int n = ::read(fd, b, sizeof b - 1); ::close(fd); ::unlink("/android/a5k/hang");
        b[n > 0 ? n : 0] = 0;
        logf("hangtest: worker stops for %d s", atoi(b));
        for (int i = atoi(b); i > 0; i--) ::usleep(990 * 1000);
        logf("hangtest: worker runs again");
    }
#endif
    static bool g_polled;
    static pthread_t g_workerThread;       // the UI worker (the thread that polls): the only one whose beats count
    void setNativeShootingKeys(unsigned mask, bool downOpensModeDial) {
        __sync_lock_test_and_set(&g_nativeShootingKeys, mask | (downOpensModeDial ? DOWN_OPENS_MODE_DIAL : 0u));
    }

    void setZoomKeys(bool ours, bool playOpensGallery, bool playHandled) {
        g_zoomKeys.publish(ours ? ZoomKeys::OWNED : playOpensGallery ? ZoomKeys::SHOOTING : ZoomKeys::NATIVE, playHandled);
    }

    int poll(InputEvent *out, int max, int timeoutMs) {
        // Heartbeat + ownership: this runs once per app.run() frame on the worker.
        // Refreshing the heartbeat here is the fail-safe -- if the loop stops, consume
        // self-disables and keys return to the stock camera.
        if (!g_polled) g_workerThread = pthread_self();
        hbBeat();
        g_polled = true;
        g_keysHeld = false;
#ifdef A5K_DEBUG
        hangTest();
        while (g_ktTail != g_ktHead) {
            KTrace &k = g_kt[g_ktTail & 255]; g_ktTail++;
            logf("ktrace: id=0x%08x %s own=%d ours=%d hbAge=%ld at %ld", k.id,
                 k.dec == 1 ? "CONSUMED" : k.dec == 2 ? "CONSUMED(ss-menu)" : k.dec == 3 ? "CONSUMED(disp)" :
                 k.dec == 4 ? "CONSUMED(paired)" : k.dec == 5 ? "PASSED(paired)" :
                 k.dec == 6 ? "PASSED(native custom)" : k.dec == 7 ? "PASSED(native custom release)" :
                 k.dec == 8 ? "CONSUMED(stock view closed)" : k.dec == 9 ? "CONSUMED(mode dial open)" :
                 k.dec == 10 ? "CONSUMED(mode dial gesture)" : k.dec == 11 ? "CENTER(message)" : k.dec == 12 ? "CENTER(message release)" : k.dec == 13 ? "DROPPED(UI not up)" : "PASSED",
                 (int)k.own, (int)k.mapped, k.hbAge, k.ms % 100000);
        }
#endif
        // Hand-to-stock: while a stock view (openView) owns the panel, RELEASE input
        // so createEvent + InfraDial pass keys to stock; else own it (hook live).
        const bool hadViewKeys = a5kinproc::stockViewKeys();
        bool wasStock = a5kinproc::handToStock_active() || hadViewKeys;
        a5kinproc::funcModeTick();                // funcMode gate (display/0005 §4, camera/0001): stock view -> hand to stock
        if (a5kinproc::handToStock_active() || a5kinproc::stockViewKeys()) { g_own = 0; g_zoomKeys.cancelPlay(); }
        else if (g_patched) {                     // own input only once the hook is live
            if (wasStock) {                       // the gate just took the panel back: what is queued went to stock
                dropStockKeys(); g_dial_cw_seen = g_dial_cw; g_dial_ccw_seen = g_dial_ccw;
            }
            g_own = 1;
            if (g_dial_handback && !g_dial_patched && access("/android/a5k/stop", F_OK) != 0) {
                g_dial_handback = 0;              // the dial went to a stock screen: take it back
                bool dok = patchDialHook(eng_->libObj());
                logf("input: InfraDial hook re-installed after a hand-off: %s", dok ? "ok" : "FAILED");
            }
        }
        // No-reboot teardown: `touch /android/a5k/stop` makes the worker quit
        // cleanly (app.run breaks -> worker restores the stock gate + unpatches),
        // so a new a5kinproc.so can be injected without a reboot. Release ownership
        // immediately so keys reach the stock camera during teardown.
        if (max > 0 && access("/android/a5k/stop", F_OK) == 0) {
            g_own = 0;
            g_zoomKeys.cancelPlay();
            g_menuWake.invalidate();
            out[0].kind = EV_QUIT; out[0].value = 0; out[0].arg[0] = 0;
            return 1;
        }
        // Hand-to-stock: our overlay is stepped back and keys belong to the stock
        // view. Run the resume poll (view-closed / timeout -> re-own next frame), and
        // DISCARD any key/dial ids we still observed (my_createEvent records the id
        // into the ring even when it passes the event through) so our UI does NOT
        // double-act on a key the stock view is handling. Sleep out the frame so the
        // App loop keeps cadence without busy-spinning.
        if (a5kinproc::handToStock_active()) {
            bool returnToShooting = a5kinproc::handToStock_poll();
            int n = 0;
            // Only an accepted wake press belongs to the UI in passthrough.
            if (a5kinproc::stockShooting_acceptMenu() && max > 0) {
                const unsigned h = g_head;
                __sync_synchronize();
                discardOverrun(h);
                while (g_tail != h && n < max) {
                    const unsigned slot = g_tail++ & 511;
                    if (!g_menuWake.valid(g_ringWakeMenu[slot])) continue;
                    out[n].kind = EV_KEY; out[n].raw = 514; out[n].value = 1; out[n].arg[0] = 0;
                    out[n].ageMs = (int)(mono_ms() - g_ringMs[slot]);
                    ++n;
                }
            } else {
                dropStockKeys();
            }
            g_dial_cw_seen = g_dial_cw;            // drop native-dial detents
            g_dial_ccw_seen = g_dial_ccw;
            if (ev0fd_ >= 0) { Ev0Rec ev; while (::read(ev0fd_, &ev, sizeof ev) == (ssize_t)sizeof ev) {} }  // flush dial
            if (returnToShooting && n < max) out[n++].kind = EV_RETURN_TO_SHOOTING;
            if (n > 0) return n;
            long s = timeoutMs > 20 ? 20 : timeoutMs;
            if (s > 0) { struct timespec t = { 0, s * 1000000L }; nanosleep(&t, 0); }
            return 0;
        }
        if (a5kinproc::stockViewKeys()) {          // the view behind our picture has the keys
            dropStockKeys(); g_dial_cw_seen = g_dial_cw; g_dial_ccw_seen = g_dial_ccw;
            if (ev0fd_ >= 0) { Ev0Rec ev; while (::read(ev0fd_, &ev, sizeof ev) == (ssize_t)sizeof ev) {} }
            if (!hadViewKeys && max > 0) { out[0].kind = EV_RETURN_TO_SHOOTING; return 1; }
            const long s = timeoutMs > 20 ? 20 : timeoutMs;
            if (s > 0) { struct timespec t = { 0, s * 1000000L }; nanosleep(&t, 0); }
            return 0;
        }
        if (max > 0 && movieStarted()) {
            out[0].kind = EV_RETURN_TO_SHOOTING;
            return 1;
        }
        // Keys arrive asynchronously on the engine thread; wait up to timeoutMs in
        // small slices, returning as soon as any are queued (keeps the frame cadence).
        long waited = 0;
        for (;;) {
            int n = drain(out, max);                              // createEvent hook: buttons
            if (n < max) n += drainDial(out + n, max - n);        // InfraDial hook: native dial rotation
            if (n < max) n += drainEvent0(out + n, max - n);      // event0: app-mode dial (compat)
            if (n < max) n += drainInjectFile(out + n, max - n);  // DEBUG: /android/a5k/key file injection
            if (n > 0) return n;
            if (waited >= timeoutMs) return 0;
            long slice = timeoutMs - waited; if (slice > 8) slice = 8;
            struct timespec t = { 0, slice * 1000000L }; nanosleep(&t, 0);
            waited += slice;
        }
    }

    void shutdown() {
        uicore::beat_set(0);
        g_own = 0;
        g_zoomKeys.cancelPlay();
        g_menuWake.invalidate();
        unpatchCreateEvent();                     // release input back to stock
        unpatchDialHook();                        // restore the stock dial callback
        if (ev0fd_ >= 0) { ::close(ev0fd_); ev0fd_ = -1; }
    }

private:
    // MOVIE records from every stock screen, and the screen closes (movie/0006). The key goes to the stock
    // camera. Our screens close once the recording has begun, so they stay when stock refuses the key.
    bool movieStarted() {
        static long next = 0;
        const long t = g_moviePressMs, now = mono_ms();
        if (!t || now < next) return false;
        next = now + 200;
        int rec = -1;
        const bool on = eng_ && eng_->ok() && eng_->readModelParam("@M0D4", 1, 0x101, &rec) && (rec == 1 || rec == 2);
        if (on || now - t > 6000) g_moviePressMs = 0;
        return on;
    }

    void discardOverrun(unsigned head) {
        if (head - g_tail <= 512) return;
        g_tail = head - 512;
        g_zoomKeys.cancelPlay();
        g_menuWake.invalidate();
    }

    // Keep accepted wake presses and keys from the return window. Remaining
    // observations from the stock-owned prefix must stay out of dispatch.
    void dropStockKeys() {
        const unsigned h = g_head;
        __sync_synchronize();
        g_stockBefore = h;
        if (a5kinproc::handToStock_viewUp() || (g_target && appInFront(g_target - OFF_createEvent))) {
            g_menuWake.invalidate();
            g_tail = h;
            return;
        }
        discardOverrun(h);
        while (g_tail != h) {
            const unsigned slot = g_tail & 511;
            if (g_ringKept[slot] || g_menuWake.valid(g_ringWakeMenu[slot])) break;
            ++g_tail;
        }
    }

    // DEBUG key injection (self-test with NO physical input, e.g. operator away):
    // write an ISV decimal code to /android/a5k/key -> we emit one press+release and
    // consume the file. Codes: 103=UP 108=DOWN 105=LEFT 106=RIGHT 232=ENTER 514=MENU
    // 207=PLAYBACK 525=DIAL_CW 526=DIAL_CCW. Only acts when our UI owns input (this
    // runs in the owned branch); file-gated so it is inert in normal use.
    int drainInjectFile(InputEvent *out, int max) {
        if (max <= 0 || ::access("/android/a5k/key", F_OK) != 0) return 0;
        char b[32]; int r = -1;
        int fd = ::open("/android/a5k/key", O_RDONLY);
        if (fd >= 0) { r = (int)::read(fd, b, sizeof b - 1); ::close(fd); }
        ::unlink("/android/a5k/key");                 // consume regardless of parse
        if (r <= 0) return 0;
        b[r] = 0;
        int isv = 0; for (const char *p = b; *p >= '0' && *p <= '9'; ++p) isv = isv * 10 + (*p - '0');
        if (isv <= 0) return 0;
        int n = 0;
        out[n].kind = EV_KEY; out[n].raw = isv; out[n].value = 1; out[n].arg[0] = 0; n++;                 // press
        if (n < max) { out[n].kind = EV_KEY; out[n].raw = isv; out[n].value = 0; out[n].arg[0] = 0; n++; } // release
        logf("input: INJECT key isv=%d (debug /android/a5k/key)", isv);
        return n;
    }

    int drain(InputEvent *out, int max) {
        int n = 0;
        const unsigned h = g_head;
        __sync_synchronize();
        discardOverrun(h);
        while (g_tail != h && n < max) {
            const unsigned sequence = g_tail++;
            const unsigned slot = sequence & 511;
            const unsigned wake = g_ringWakeMenu[slot];
            const bool acceptedWake = g_menuWake.valid(wake);
            if (wake && !acceptedWake) continue;
            if (!a5kinproc::replayAfterStock(sequence, g_stockBefore, g_ringKept[slot], acceptedWake)) continue;
            unsigned id = g_ring[slot];
            long idMs = g_ringMs[slot];
            if (g_ringHalfPress[slot]) {
                out[n++].kind = EV_RETURN_TO_SHOOTING;
                continue;
            }
            if (g_ringStock[slot]) {                            // the stock camera acted on it
                logf("input: id=0x%08x went to stock (worker taken for hung)", id);
                continue;
            }
            if ((id & 0xFFFF0000u) != 0x15010000u) continue;   // our key namespace (skip 0x17005006 idle)
            unsigned code = (id >> 4) & 0xFFFu;
            unsigned edge = id & 0xFu;                          // 2 = key-down (press), 1 = key-up (release)
            // NOTE: the control-wheel ROTATION does NOT arrive here. On the real
            // device a dial-only rotation produces ZERO createEvent events; rotation
            // comes on /dev/input/event0 (525/526) and is handled by drainEvent0().
            const ZoomKeys::Route zoom = (ZoomKeys::Route)g_ringZoom[slot];
            int raw = zoom == ZoomKeys::NATIVE ? codeToIsv(code) : code == 0x22u ? 610 : 611;
            if (raw < 0) {
                // Unmapped. The boot-pressed shutter S1 (0x02/0x25/0x2b fan-out) and
                // zoom (0x22/0x23) fire CONTINUOUSLY; logging that flood to the ui.log
                // file saturates the single-core engine and makes ALL input crawl.
                // Drop those silently; log only *other* unmapped codes, sparsely, so the
                // real-device dial / unknown keys can still be reverse-engineered.
                if (code != 0x02u && code != 0x03u && code != 0x22u && code != 0x23u &&
                    code != 0x25u && code != 0x2bu)
                    logf("input: UNMAPPED id=0x%08x code=0x%x edge=%u", id, code, edge);
                continue;
            }
            logf("input: id=0x%08x code=0x%x edge=%u -> raw=%d", id, code, edge, raw);
            out[n].kind = zoom == ZoomKeys::PROMISED ? EV_GALLERY_ZOOM : zoom == ZoomKeys::OWNED ? EV_CFW_ZOOM : EV_KEY;
            out[n].raw = raw;
            out[n].value = (edge == 1) ? 0 : 1;                 // key-DOWN (press, edge!=1) -> 1 (uicore acts on press)
            out[n].arg[0] = 0;
            out[n].ageMs = (int)(mono_ms() - idMs);
            n++;
        }
        return n;
    }

    // Read the control-wheel ROTATION from /dev/input/event0 (the real-device path,
    // CLAUDE.md §5). We take ONLY the two dial scan codes 525 (CW) / 526 (CCW) and
    // reuse the a5000 keymap (CTX_MENU CW->NAV_DOWN / CCW->NAV_UP, CTX_SHOOTING ->
    // exposure step); buttons are left to the createEvent hook so nothing is doubled.
    // Non-blocking; a detent is a {525,1}{525,0} pair, uicore acts on the down edge.
    // Consume the native-dial counters the InfraDial hook (my_dialRecv) produces, and
    // emit them as the a5000 dial scan codes 525/526 (keymap: CTX_MENU CW->NAV_DOWN /
    // CCW->NAV_UP, CTX_SHOOTING -> exposure step). Lock-free SPSC: hook increments,
    // poll() consumes. One step per detent event.
    int drainDial(InputEvent *out, int max) {
        int n = 0;
        unsigned cw = g_dial_cw, ccw = g_dial_ccw;        // snapshot producer cursors
        while (g_dial_cw_seen != cw && n < max) {
            out[n].kind = EV_KEY; out[n].raw = ISV_DIAL_CW;  out[n].value = 1; out[n].arg[0] = 0;
            g_dial_cw_seen++; n++;
            logf("input: engine-dial CW -> raw=%d", ISV_DIAL_CW);
        }
        while (g_dial_ccw_seen != ccw && n < max) {
            out[n].kind = EV_KEY; out[n].raw = ISV_DIAL_CCW; out[n].value = 1; out[n].arg[0] = 0;
            g_dial_ccw_seen++; n++;
            logf("input: engine-dial CCW -> raw=%d", ISV_DIAL_CCW);
        }
        if (n > 0) reloadIdleTimers();
        return n;
    }

    // Runs on the worker: the call waits for a semaphore and sends to the power task.
    void reloadIdleTimers() {
        if (!eng_ || !eng_->ok()) return;
        const unsigned long fn = eng_->libObj() + OFF_reloadIdleTimers;
        if (*(volatile unsigned short *)fn != RELOAD_PROLOGUE) return;
        ((void (*)(void *))(fn | 1UL))(0);
    }

    int drainEvent0(InputEvent *out, int max) {
        if (ev0fd_ < 0) return 0;
        int n = 0;
        Ev0Rec ev;
        while (n < max && ::read(ev0fd_, &ev, sizeof ev) == (ssize_t)sizeof ev) {
            if (ev.type != EVDEV_EV_KEY) continue;
            if (ev.code != ISV_DIAL_CW && ev.code != ISV_DIAL_CCW) continue;  // dial only
            out[n].kind = EV_KEY; out[n].raw = ev.code; out[n].value = ev.value; out[n].arg[0] = 0;
            if (ev.value) logf("input: event0 DIAL raw=%d (%s)", ev.code, ev.code == ISV_DIAL_CW ? "CW" : "CCW");
            n++;
        }
        return n;
    }

    a5kinproc::Engine *eng_;
    int ev0fd_;        // /dev/input/event0, for the control-wheel rotation (525/526)
};
bool CreateEventInput::g_polled = false;
pthread_t CreateEventInput::g_workerThread;

} // namespace

namespace a5kinproc {
unsigned lastKeyPressed() { return g_lastPress; }
uicore::Input *createCreateEventInput(Engine *eng) { return new CreateEventInput(eng); }

// HAND-TO-STOCK: drop input ownership immediately so createEvent + InfraDial pass
// keys to the stock view NOW (called by handToStock_begin, before poll() next runs).
// poll() keeps g_own at 0 while handToStock_active(); it re-owns on resume.
void handToStock_forceReleaseInput() { g_own = 0; g_zoomKeys.cancelPlay(); }
void invalidateMenuWake() { g_menuWake.invalidate(); }
bool holdKeys(unsigned long libObj) {
    if (g_patched || !createEventIsStock(libObj)) { uicore::logf("input: keys not held before the UI start"); return false; }
    g_keysHeld = true;
    if (!patchCreateEvent(libObj)) g_keysHeld = false;
    return g_keysHeld;
}
bool keysHeld() { return g_keysHeld; }
void releaseHeldKeys() { g_keysHeld = false; }
// Runs on the worker. Before the first poll() there is no heartbeat to rely on, so nothing is claimed then.
void handToStock_reclaimInput() { if (g_patched && CreateEventInput::g_polled) g_own = 1; }
}
