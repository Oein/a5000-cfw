// uicore <-> platform boundary. The core (libuicore) talks to the outside world
// ONLY through these interfaces. A platform (a5000 / host / future a6400) provides
// concrete implementations and wires them into the App.
//
// uicore has ZERO platform includes (no libsdcom, rgl*/ws_hal, evdev, Android, osal).
// All of that lives behind these pure-virtual interfaces in the platform adapters.
#pragma once
#include <string.h>
#include "uicore/types.h"
#include "uicore/action.h"
#include "uicore/camera_state.h"
#include "uicore/apply.h"

namespace uicore {

class Canvas;
class ShootKeymapStore;   // uicore/keymap_shoot.h: persistence for the shooting Custom Key map

// ---- Input ---------------------------------------------------------------
// Adapters emit RAW platform key/touch events; the core maps raw->Action with the
// platform's binding table (KeyMap) under the active screen's context. Control
// events (SHOT/QUIT) come from the ctl channel so one loop drives device and host.
enum EventKind { EV_NONE, EV_KEY, EV_TOUCH, EV_SHOT, EV_QUIT, EV_NFC_TAP, EV_RETURN_TO_SHOOTING, EV_CFW_ZOOM, EV_GALLERY_ZOOM, EV_KEY_ONESHOT };
struct InputEvent {
    EventKind kind;
    int       raw;     // EV_KEY: platform raw scan code
    int       value;   // EV_KEY: 1 down, 0 up, 2 repeat
    int       x, y;    // EV_TOUCH
    char      arg[128];// EV_SHOT: output path
    int       ageMs;   // EV_KEY: ms from the key event to this poll (-1 unknown; the core zeroes events, adapters may set)
};

class Input {
public:
    virtual ~Input() {}
    virtual bool init() = 0;
    // Block up to timeoutMs, fill out[] with up to max events, return count.
    virtual int  poll(InputEvent *out, int max, int timeoutMs) = 0;
    virtual void setNativeShootingKeys(unsigned /*mask*/, bool /*downOpensModeDial*/) {}
    virtual void setZoomKeys(bool /*ours*/, bool /*playOpensGallery*/, bool /*playHandled*/) {}
    virtual void shutdown() = 0;
};

// ---- Display -------------------------------------------------------------
// The core owns the RGBA8888 back buffer (Canvas). The adapter copies it to the
// real surface in present(); dirty is a hint (full-frame if 0,0,0,0).
// Rect moved to uicore/types.h (so Canvas can use it without a platform include).
class Display {
public:
    virtual ~Display() {}
    virtual bool init() = 0;
    virtual void present(const Canvas &c, const Rect &dirty) = 0;
    virtual void shutdown() = 0;
    virtual const char *name() const = 0;
    // 1 = the panel shows our picture, 0 = not yet / the stock camera has it, -1 = the platform cannot
    // tell. The start notice of the shooting screen waits for the first 1 (-1: no notice).
    virtual int  panelShown() const { return -1; }
};

// ---- CameraControl -------------------------------------------------------
// a5000 implements this with SDCom; a6400 later with im.elf hooks. Settings are
// addressed by catalog id (uicore/catalog.h) with A-side values. All calls are
// blocking and return quickly (the a5000 adapter uses short SDCom syncs); events are
// queued by the adapter and drained with pollEvents() from the UI thread.
// Non-setting menu actions (menu_cascade app-launch / action items). The UI dispatches
// these through CameraControl::systemAction; the platform adapter maps them to the stock
// native path (openView reuse / requestModelExecute / Android ABT world hand-off). Brick-0
// CONTRACT: RAM/mount only -- an executor MUST NEVER write Backup.bin / flash / NAND.
enum SysAction {
    SYS_OPEN_VIEW = 0,   // openView(arg) reuse: arg = full stock view id ("view/SETTING_RESET", ...)
    SYS_MODEL_EXEC,      // requestModelExecute toggle (airplane): arg = stock model name
    SYS_LAUNCH_APP,      // Android world hand-off + launch: arg = "pkg/.Class" (0 = Sony launcher)
    SYS_STOCK_ITEM,      // run a stock menu item exactly as the stock menu does when it is pressed
                         // (a5000: CmnViewProcessDataMgr::execProc(group)); arg = decimal group number.
                         // Used for the items whose stock UI is their own view (Format, Date/Time, ...).
    SYS_END_CARD_SESSION, // request guard detachment before the user separately selects Format
    SYS_USB_STORAGE,     // end the guarded session and allow one USB storage attachment
    SYS_FOCUS_VIEW       // arg "magnifier" or "place": the stock view takes the keys, ours draws CameraState::focusView;
                         // "review-end" ends Auto Review
};
enum SysActionResult {
    SA_DONE        =  0, // performed on this platform
    SA_DEVICE_SEAL =  1, // path staged, but the on-device hand-off (ABT seq / openView offset) is unverified
    SA_NOT_AVAILABLE = 2, // the stock item refused in the current state (its execProc returned 0): the stock
                          // menu shows its caution "This function is currently not available" (menu/0012)
    SA_UNSUPPORTED = -1  // no route on this platform
};

enum ItemAvail { AV_UNKNOWN = -1, AV_OK = 0, AV_GREYED = 1, AV_HIDDEN = 2 };

struct OpStatus {
    enum State { PREP, INFO, ASK, RUN, DONE, FAIL, PICK, GONE };   // PICK: percent of seconds, moved by opStep.
                                                            // GONE: the camera withdrew the question
    int state, percent, seconds;                            // -1 = unknown
    char text[160];
    OpStatus() : state(FAIL), percent(-1), seconds(-1) { text[0] = 0; }
};
enum { OP_REPAIR_AUTO = 1000, OP_RESET_CAMERA, OP_RESET_ALL, OP_CUSTOM_WB };

// AF Micro Adj. (menu/0022). amount is kept per lens; settable = the camera takes an amount now.
struct AfAdjust {
    bool on, supported, settable;
    int  amount, lenses;                                    // -20..20; lenses with a stored amount (30 at most)
    AfAdjust() : on(false), supported(false), settable(false), amount(0), lenses(0) {}
};

// Face registration (menu/0022). Pictures are FACE_SIZE square, 4:2:2 as Cb Y Cr Y.
enum { FACES = 8, FACE_SIZE = 160 };
struct FaceList { int count; unsigned char id[FACES]; };    // id = picture of each place, highest priority first
enum FaceState { FACE_FAILED, FACE_OPENING, FACE_READY, FACE_FRAMING, FACE_WORKING, FACE_FOUND, FACE_MISSING, FACE_SAVED, FACE_GONE };

struct ClockValue {
    int  year, month, day, hour, minute, second;
    int  offset;                                            // home area, minutes from GMT
    bool dst;
    int  dstMinutes, format, minYear;                       // format: 0 Y-M-D, 1 Mon-D-Y, 2 M/D/Y, 3 D/M/Y
};

// A message the camera shows by itself (a stock caution, a USB connection). code and text identify it, our
// own wording is in screens/notice.cpp.
struct Notice {
    enum { NONE, CAUTION, USB, WAIT, RECOVERY, COMPUTER_APP };
    int kind;
    unsigned code, text[3];     // stock caution and its text ids (type 28: heading, function, value)
    int type, seconds;          // stock layout; time until it closes by itself, 0 = stays
    int arg, row;               // USB: connection setting. RECOVERY: question 1..3, 0 = working, and the selected row.
                                // WAIT: 1 = work on the card, 2 = a camera screen that does not close
    bool dark;                  // the stock message blanks the live view
    Notice() : kind(NONE), code(0), type(0), seconds(0), arg(0), row(0), dark(false) { text[0] = text[1] = text[2] = 0; }
};
class AppCatalog;                   // uicore/app_catalog.h
class MediaLink;                    // uicore/media_link.h
class Wireless;                     // uicore/wireless.h

class CameraControl {
public:
    virtual ~CameraControl() {}
    virtual bool connect() = 0;
    virtual void disconnect() = 0;
    virtual bool connected() const = 0;
    virtual bool dryrun() const = 0;
    // M0 read-only device info: fill id/val pairs, return count.
    virtual int  readInfo(int *ids, int *vals, int max) = 0;
    virtual bool firmwareVersion(int & /*major*/, int & /*minor*/) { return false; }

    // ---- M1 ----
    // Full snapshot (a5000: OpenCamera-once + 0x1002 + extras). Returns false on error.
    virtual bool readState(CameraState * /*out*/) { return false; }
    // Read luma samples from the current live-view image while the histogram is visible.
    virtual bool readLiveHistogram(unsigned * /*bins*/) { return false; }
    // The AF frames to draw now, as many as returned (0 = none). -1 = not supported.
    virtual int  readAfFrames(AfFrame * /*out*/, int /*max*/) { return -1; }
    // The Smile Shutter display as the stock shows it now.
    virtual void readSmile(SmileMeter *out) { out->sensitivity = -1; out->score = 0; }
    // Set one catalog setting. Returns true only if the new value was read back
    // (settings can be silently ignored depending on the exposure mode).
    virtual bool setSetting(int /*catalogId*/, int /*val*/) { return false; }
    // Generic apply for ANY of the 140 menu items (conversion table: uicore/apply.h). `item` is the
    // kMenuItems index, `value` the picked option index (MT_RANGE: the number). Returns an ApplyResult.
    // RAM/runtime only -- never writes Backup/flash. Default (apply.cpp) = catalog bridge only.
    virtual int  applySetting(int item, int value);
    // Current camera value of a menu item as a picker option index (kMenuItems opts order), or -1 when
    // the platform cannot read it. Lets the menu show a value changed elsewhere (stock menu, previous
    // session) for items that have no catalog bridge. Read-only. Default: unknown.
    virtual int  readSettingOption(int /*item*/) { return -1; }
    // Stock availability of a menu item (opt < 0) or of one of its options (opt = option index):
    // AV_OK, AV_GREYED (shown, not selectable: the stock menu greys it in the current mode),
    // AV_HIDDEN (the stock menu does not offer it at all here), or AV_UNKNOWN. Read-only.
    virtual int  itemAvail(int /*item*/, int /*opt*/) { return AV_UNKNOWN; }
    // The menu opens (and re-reads after a stock screen): the platform makes the preparation the stock
    // menu makes when it opens, so itemAvail answers as in the stock menu (a5000: docs/RE/menu/0013).
    virtual void menuOpened() {}
    // Changes when preparation completes or a stock view can have changed cached menu rows. The model
    // re-reads its state when it changes (a stock screen such as the Fn grid can change any setting).
    virtual int  menuPrepGen() { return 0; }
    // Relative exposure step command (shutter / aperture / program shift are camera-side
    // shifts and apply asynchronously; steps = signed detent count, +1 = faster shutter /
    // smaller aperture / higher value). EV / ISO are done by the model via setSetting.
    // Returns true if the command was accepted.
    virtual bool exposureStep(int /*axis*/, int /*steps*/) { return false; }
    // 0: wait until the last step has applied before the next one. Else: the least time in ms between two
    // requests. The camera takes a count in one request, and steps that come in between are added up.
    virtual int stepGapMs() const { return 0; }
    virtual bool autofocus(bool /*on*/) { return false; }   // half press / release
    virtual bool shutterDown() { return false; }            // full press (direct shutter)
    virtual bool shutterUp()   { return false; }            // full release
    virtual bool takePicture() { return false; }            // single still
    virtual void zoom(int /*dir*/) {}                       // +1 tele / -1 wide, one step
    virtual bool movieRec(bool /*on*/) { return false; }    // start / stop movie recording
    // Drain queued camera events (non-blocking); returns the count written.
    virtual int  pollEvents(CameraEvent * /*out*/, int /*max*/) { return 0; }
    // Run a non-setting menu action (SysAction). Brick-0: RAM/mount only, never flash/Backup/NAND.
    // Default = no route (device-seal). arg may be 0.
    virtual int  systemAction(int /*kind*/, const char * /*arg*/) { return SA_UNSUPPORTED; }
    // True while a stock screen opened by systemAction has the panel and the keys. A screen of ours that
    // stays open below it must not load anything meanwhile, and re-reads its content when this ends.
    virtual bool stockScreenOpen() { return false; }
    // After Initialize or a lost clock the camera waits for its clock. readClock and writeClock work then too;
    // clockStartEnd keeps the default date if nothing was stored.
    virtual bool clockStartAsked() { return false; }
    virtual void clockStartEnd() {}
    virtual bool notice(Notice * /*out*/) { return false; }  // polled every frame: true while a message is due
    // Pending writes need the live option without any display-only fallback.
    virtual int  readSettingOptionForConfirmation(int /*item*/) { return -1; }

    // A stock function run from our own screen (screens/operation.cpp). op = the stock item group, or
    // OP_REPAIR_AUTO. One at a time; opStatus is polled once per frame.
    virtual bool opBegin(int /*op*/) { return false; }
    virtual void opStatus(OpStatus *out) { *out = OpStatus(); }
    virtual void opAnswer(bool /*yes*/) {}
    virtual void opEnd() {}
    virtual AppCatalog *appCatalog() { return 0; }          // Android applications; 0 = not available
    virtual MediaLink *mediaLink() { return 0; }            // phone, computer, TV; 0 = not available
    virtual Wireless *wireless() { return 0; }              // access points, WPS, device name; 0 = not available
    virtual int  takeOpRequest() { return 0; }              // a function the camera asks for by itself

    virtual void opStep(int /*dir*/) {}                     // OpStatus::PICK: the next or previous choice

    // Clock, home area and the DISP button checklist (screens/editors.cpp). writeClock stores whatever
    // differs from the present values and reads it back.
    virtual bool readClock(ClockValue * /*out*/) { return false; }
    virtual bool writeClock(const ClockValue & /*want*/) { return false; }
    virtual bool setDisplayMask(unsigned /*mask*/) { return false; }
    // The Lock-on AF target screen: aim(true) while it is up, target() starts tracking at its frame.
    virtual void lockOnAim(bool /*on*/) {}
    virtual bool lockOnTarget() { return false; }

    // AF Micro Adj.: aim(true) while the screen is up. setAfAdjust stores the switch and, while on, the amount
    // of the attached lens, and reads both back. clearAfAdjust forgets the amounts of all lenses.
    virtual void afAdjustAim(bool /*on*/) {}
    virtual bool readAfAdjust(AfAdjust * /*out*/) { return false; }
    virtual bool setAfAdjust(bool /*on*/, int /*amount*/) { return false; }
    virtual bool clearAfAdjust() { return false; }

    // Face registration. The stock views run behind our picture from faceOpen to faceClose; faceState is polled
    // once per frame. The shutter button reaches the stock camera view, which focuses and takes the picture.
    enum { FACE_MOVE, FACE_DELETE, FACE_DELETE_ALL };
    virtual bool faceOpen() { return false; }
    virtual void faceClose() {}
    virtual FaceState faceState() { return FACE_FAILED; }
    virtual bool faceList(FaceList * /*out*/) { return false; }
    virtual bool facePicture(int /*id*/, unsigned char * /*yuv*/) { return false; }
    virtual bool faceEdit(int /*what*/, int /*place*/, int /*before*/) { return false; }
    virtual bool faceCapture(bool /*on*/) { return false; }
    virtual void faceAnswer(bool /*save*/) {}

    // Settings whose options carry values of their own (monitor level, style axes, white balance shift,
    // effect variant). readTune fills the values stored for one option and returns how many it has.
    // applyTune selects the option with these values; verify = wait for the read-back.
    enum { TUNE_AXES = 3 };
    virtual int  readTune(int /*item*/, int /*option*/, int * /*values*/) { return 0; }
    virtual int  applyTune(int /*item*/, int /*option*/, const int * /*values*/, bool /*verify*/) { return APPLY_NO_ROUTE; }
};

// ---- Storage -------------------------------------------------------------
// Preference key/value persistence (and later file enumeration). M0: optional.
class Storage {
public:
    virtual ~Storage() {}
    virtual bool getInt(const char *key, int *out) { (void)key; (void)out; return false; }
    virtual bool setInt(const char *key, int val)  { (void)key; (void)val; return false; }
};

// ---- Media (M3 playback / gallery) ---------------------------------------
// Read access to the card's DCIM tree. Entries are indexed 0..count()-1 in CHRONOLOGICAL order (oldest
// first); the playback screen shows them newest-first. Decoding is the provider's job: load() returns a
// RGBA8888 bitmap no larger than maxW x maxH (aspect preserved) -- a real provider uses a scaled JPEG
// decode (libjpeg scale_denom / EXIF thumbnail) so a 6000x4000 still never fully decodes into RAM.
// The returned pixels are owned by the provider until release(). Everything but the listing/loading
// calls is optional (defaults = unsupported). Host: platform/common/fake_media.cpp (generated patterns).
// a5000 / a5000-inproc: not wired yet (platform.media == 0 -> the screen shows the empty state).
struct MediaEntry {
    char     name[16];      // "DSC00012.JPG"
    char     folder[12];    // "100MSDCF"
    int      folderNo, fileNo;      // DCF 100-0012
    int      w, h;          // original pixel size (0 = unknown)
    unsigned size;          // bytes
    int      year, mon, day, hour, min, sec;
    bool     movie, prot, raw, panorama, print;     // print = marked for printing (DPOF)
    int      durationSec;   // movies
};
struct MediaImage { int w, h; u8 *px; };    // RGBA8888, w*h*4 bytes

// A change of files that the camera makes (Media::editBegin). The item indexes stay valid until editEnd().
enum MediaEdit { EDIT_DELETE = 1, EDIT_PROTECT, EDIT_UNPROTECT, EDIT_PRINT, EDIT_UNPRINT, EDIT_ROTATE };
struct MediaJob {
    enum State { RUN, DONE, FAIL };         // FAIL = stopped early; `failed` counts files without the change
    int state, done, total, failed;
};
struct MovieStatus {
    enum State { OPENING, PLAY, PAUSE, FAST, REVERSE, ENDED, FAIL };
    int state;
    int posSec, totalSec;
    int pos, total;                         // the same in frames, for the bar
};
enum MovieCommand { MOVIE_PLAY, MOVIE_PAUSE, MOVIE_FAST, MOVIE_REVERSE, MOVIE_NEXT_FRAME, MOVIE_PREV_FRAME };
enum MediaView { VIEW_STILLS = 0, VIEW_MP4 = 1, VIEW_AVCHD = 2, VIEW_DATE = 3 };      // the stock View Mode values
enum MediaPref { PREF_VIEW_MODE, PREF_INDEX_COUNT, PREF_SLIDE_SECONDS, PREF_SLIDE_REPEAT, PREF_PRINT_DATE };

class Media {
public:
    virtual ~Media() {}
    virtual int  count() = 0;
    virtual bool info(int i, MediaEntry *out) = 0;
    // The gallery can draw filenames before the decoder has parsed EXIF.
    virtual bool describe(int i, MediaEntry *out) { return info(i, out); }
    virtual bool canPrefetch() const { return false; }
    // thumb = true: grid thumbnail (EXIF/micro thumb is fine); false: full-screen preview.
    virtual bool load(int i, int maxW, int maxH, bool thumb, MediaImage *out) = 0;
    virtual void release(MediaImage *img) = 0;
    enum PreviewState { PREVIEW_LOADING, PREVIEW_READY, PREVIEW_MISSING };
    virtual PreviewState preview(int i, int maxW, int maxH, bool thumb, MediaImage *out) {
        return load(i, maxW, maxH, thumb, out) ? PREVIEW_READY : PREVIEW_MISSING;
    }
    // Wait at ownership boundaries so no card reads overlap stock playback or teardown.
    virtual void cancelPreview(bool /*wait*/) {}
    // Write ops (gated by Options.allowWrite in the UI). Default: unsupported.
    virtual bool remove(int /*i*/) { return false; }
    // Re-read the card listing (pictures taken since the last scan). Called when the gallery opens.
    virtual void refresh() {}
    // Index of the file with this name in this folder, or -1. A provider can override it to avoid
    // reading the metadata of every file.
    virtual int  find(const MediaEntry &want) {
        MediaEntry e;
        for (int i = 0; i < count(); i++) if (info(i, &e) && sameFile(e, want)) return i;
        return -1;
    }
    static bool sameFile(const MediaEntry &a, const MediaEntry &b) {
        return a.movie == b.movie && a.folderNo == b.folderNo && a.fileNo == b.fileNo &&
               !strcmp(a.name, b.name) && !strcmp(a.folder, b.folder);
    }
    // One-based indexes in the camera’s native playback database.
    virtual bool stockPosition(int, int, int *, int *) { return false; }

    // File changes, made by the camera's own file models without any view of it on the panel. One job at a
    // time; poll editStatus() every frame, and call editEnd() when it no longer runs. refresh() after that.
    virtual bool editBegin(int /*MediaEdit*/, const int * /*items*/, int /*count*/) { return false; }
    virtual void editStatus(MediaJob *out) { out->state = MediaJob::FAIL; out->done = out->total = out->failed = 0; }
    virtual void editEnd() {}
    // Movie playback on the video plane behind the UI plane.
    virtual bool movieOpen(int /*i*/) { return false; }
    virtual void movieStatus(MovieStatus *out) { *out = MovieStatus(); out->state = MovieStatus::FAIL; }
    virtual void movieCommand(int /*MovieCommand*/) {}
    virtual void movieClose() {}
    // Playback settings of the camera. -1 = unknown.
    virtual int  pref(int /*MediaPref*/) { return -1; }
    virtual void setPref(int /*MediaPref*/, int /*value*/) {}
    // List only this kind (MediaView) until the next refresh().
    virtual void show(int /*MediaView*/) {}
    virtual void closed() {}                // the gallery is no longer on the panel
};

// ---- Wi-Fi ---------------------------------------------------------------
// Own Wi-Fi design (memory wifi-own-design): STA (join a network) and host-AP (smartphone transfer).
// The core only drives this interface; the real a5000 stack (ar6003 / wpa_supplicant-like) is a
// follow-up behind the same calls. Host-sim: platform/common/fake_wifi.cpp. Everything is non-blocking:
// scan / connect / AP start return at once and progress is observed through status().
enum WifiMode  { WM_STA = 0, WM_AP = 1 };
enum WifiState { WS_OFF = 0, WS_IDLE, WS_CONNECTING, WS_CONNECTED, WS_AP_STARTING, WS_AP_WAITING, WS_AP_CLIENT };
enum WifiError { WE_NONE = 0, WE_AUTH, WE_NOT_FOUND, WE_TIMEOUT, WE_FAIL };
struct WifiNetwork { char ssid[33]; int signal; bool secured; bool saved; };    // signal 0..100
struct WifiStatusInfo {
    int  state;          // WifiState
    int  mode;           // WifiMode
    char ssid[33];       // CONNECTING/CONNECTED: target network; AP_*: our AP name
    int  signal;         // CONNECTED: 0..100
    char ip[16];         // CONNECTED: our address; AP_*: the AP gateway the phone talks to
    int  clients;        // AP_CLIENT: connected phones
    int  lastError;      // WifiError of the last failed connect (sticky until the next connect)
    int  errSeq;         // bumped on every failure (UI toasts once per change)
};
class Wifi {
public:
    virtual ~Wifi() {}
    virtual bool enabled() = 0;
    virtual void setEnabled(bool on) = 0;           // off = radio down (drops link / AP)
    virtual int  mode() = 0;
    virtual void setMode(int mode) = 0;             // WifiMode (drops the current link / AP)
    // STA
    virtual bool beginScan() = 0;
    virtual bool scanning() = 0;
    virtual int  scanResults(WifiNetwork *out, int max) = 0;     // strongest first; `saved` filled in
    virtual bool connect(const char *ssid, const char *password) = 0;   // password 0 = use the saved one; "" = open
    virtual void disconnect() = 0;
    virtual int  savedCount() = 0;
    virtual bool savedAt(int i, char ssid[33], bool *secured) = 0;
    virtual bool forget(const char *ssid) = 0;
    // AP (smartphone)
    virtual bool startAp(const char *ssid, const char *password) = 0;
    virtual void stopAp() = 0;
    virtual void status(WifiStatusInfo *out) = 0;
};

// ---- NFC (one-touch connect) ---------------------------------------------
// The a5000 NFC chip is a FeliCa-Plug-class dynamic tag (emulator/docs/RE_NFC.md): the camera answers the
// phone's reads with an NDEF image {application/x-sony-pmm: SSID + passphrase, AAR PlayMemories Mobile}.
// So a "tap" = the phone read OUR Wi-Fi AP credentials and wants to join: the core's job is to bring the
// AP up with exactly those credentials (setPayload keeps tag content == AP creds). Non-blocking.
// Host-sim: platform/common/fake_nfc.cpp. Real chip (nfc.ko / libInfraNfc handover event) = follow-up.
enum NfcState { NFS_OFF = 0, NFS_IDLE, NFS_TAG, NFS_PAIRING };   // off / waiting for a phone / phone on the antenna (reading) / handover done, waiting for the app
enum NfcError { NE_NONE = 0, NE_READ };                           // tag read aborted (phone pulled away)
struct NfcStatusInfo {
    int state;       // NfcState
    int tapSeq;      // bumped when a phone reaches the antenna (UI opens the one-touch screen once per change)
    int lastError;   // NfcError of the last aborted tap (sticky until the next tap)
    int errSeq;      // bumped on every aborted tap
};
struct NfcTap { char ssid[33]; char password[64]; };   // what the phone read (= the AP the camera must run)
class Nfc {
public:
    virtual ~Nfc() {}
    virtual bool enabled() = 0;
    virtual void setEnabled(bool on) = 0;
    virtual void status(NfcStatusInfo *out) = 0;
    // Tag content: the AP credentials the phone will read. Call before a tap (and when they change).
    virtual void setPayload(const char *ssid, const char *password) = 0;
    // A completed read (handover). Returns true once per tap; state is NFS_PAIRING until finishPairing().
    virtual bool pollTap(NfcTap *out) = 0;
    virtual void finishPairing(bool ok) = 0;
    // Test hook (host fake / emulator ctl): behave as if a phone was tapped. Real hardware: no-op.
    virtual bool injectTap() { return false; }
};

// ---- Clock ---------------------------------------------------------------
class Clock {
public:
    virtual ~Clock() {}
    virtual long nowMs() = 0;
};

// ---- Log -----------------------------------------------------------------
class Log {
public:
    virtual ~Log() {}
    virtual void line(const char *s) = 0;
};

// Bundle handed to App::init. Any pointer except display/input/clock may be 0.
// bindings/bindingCount are the platform's physical-key -> action table (data).
struct Platform {
    Display        *display;
    Input          *input;
    CameraControl  *camera;
    Storage        *storage;
    Clock          *clock;
    Log            *log;
    const Binding  *bindings;
    int             bindingCount;
    Media          *media;          // M3: card media (0 = none -> empty gallery)
    Wifi           *wifi;           // Wi-Fi (0 = none -> the Wi-Fi screen shows 'unavailable')
    Nfc            *nfc;            // NFC one-touch (0 = none -> the NFC screen shows 'unavailable')
    ShootKeymapStore *keymapStore;  // shooting Custom Key persistence (0 = none -> in-memory defaults)
    // Stock-shooting passthrough hook (route-b): on(true) = hand the panel + input to the
    // STOCK camera (live-view/OSD is Sony's own; our overlay steps back), on(false) = engage
    // OUR UI (menu). The app calls it when the screen stack enters/leaves the shooting root,
    // so the shooting screen is Sony's stock OSD and only our MENU is custom. 0 = host-sim
    // (no passthrough; our UI draws everything, as before).
    void (*setStockShooting)(bool on);
    // Called every tick: shooting = the shooting screen is on top, false = one of our screens covers the
    // live view. The platform hides what the camera itself draws over the live view (face frames).
    void (*coverLiveView)(bool shooting);
    Platform() : display(0), input(0), camera(0), storage(0), clock(0), log(0), bindings(0), bindingCount(0), media(0), wifi(0), nfc(0), keymapStore(0), setStockShooting(0), coverLiveView(0) {}
};

} // namespace uicore
