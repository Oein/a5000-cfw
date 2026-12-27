// CameraState: snapshot of the camera (from the platform's "read all" = a5000 SDCom
// 0x1002 + extras) updated by events. Plain data, platform-agnostic.
#pragma once
#include "uicore/catalog.h"

namespace uicore {

// Exposure axes for CameraControl::exposureStep / CameraModel::step.
enum Axis { AXIS_SHUTTER, AXIS_APERTURE, AXIS_EV, AXIS_ISO, AXIS_PROGRAM };

// Exposure mode kinds, decoded from the SET_EXPOSURE_MODE value (a5000 A-side values,
// settings_sdcom_map.tsv api:mode/sceneMode).
enum ExposureKind { EXK_UNKNOWN, EXK_AUTO, EXK_PROGRAM, EXK_SHUTTER, EXK_APERTURE, EXK_MANUAL, EXK_SCENE };
ExposureKind exposureKindOf(int modeValue);

enum FocusState { FOCUS_IDLE = 0, FOCUS_BUSY, FOCUS_OK, FOCUS_FAIL };

// Movie recorder state (Track A MovieRecorder: IDLE / STBY / STARTING / RECORDING).
enum MovieState { MOVIE_IDLE = 0, MOVIE_STANDBY, MOVIE_STARTING, MOVIE_REC };

// Events delivered by CameraControl::pollEvents (queued by the adapter; thread-safe on
// the adapter side). Values are hints: the model re-reads the state to get the truth.
enum CameraEventKind {
    CEV_NONE = 0,
    CEV_STATE_CHANGED,     // some setting changed (re-read)
    CEV_SHUTTER_CHANGED,   // shutter speed moved (async shift applied)
    CEV_FOCUS_DONE,        // a = 1 focused, 0 failed
    CEV_CAPTURE_DONE,      // still stored
    CEV_LINK_LOST,         // connection dropped
    CEV_SHUTTER,           // shutter half/full press or release edge (a = 1 pressed): the
                           // flash and focus marks change with it, so read at once and then
                           // at the fast rate for a short while (display/0017)
    CEV_ZOOM               // zoom lever event (passed to the camera): the bar and the focal
                           // length move with it, so read at the fast rate (display/0016 s22)
};
// OSD Wi-Fi status icon: NONE draws nothing (and takes no space).
enum WifiStatus { WIFI_NONE = 0, WIFI_CONNECTING, WIFI_CONNECTED, WIFI_AP };
// emuNAND card session (platform a5000-inproc emunand_session.h; docs/RE/settings/0006 s9).
// NONE = stock boot (nothing drawn). A power-off ends a card session (boot/0025).
enum CardSession { CARD_NONE = 0, CARD_UP, CARD_AWAY, CARD_DETACHED, CARD_LATCHED };

struct CameraEvent { int kind; int msgId; int a; int b; };

enum MonitorDisplay {
    DISP_GRAPHIC, DISP_ALL_INFO, DISP_NO_INFO, DISP_HISTOGRAM, DISP_COUNT
};
enum MonitorGrid { GRID_THIRDS, GRID_SQUARE, GRID_DIAGONAL_SQUARE, GRID_OFF };
enum { LUMA_HISTOGRAM_BINS = 32 };

// Extra values for setSetting(SET_EXPOSURE_MODE): modes of the picker that the catalog does not have.
enum ModePick { MODE_PICK_SUPERIOR = 100, MODE_PICK_MOVIE_P, MODE_PICK_MOVIE_A, MODE_PICK_MOVIE_S, MODE_PICK_MOVIE_M, MODE_PICK_PANORAMA };
enum ModeMark { MODE_MARK_NONE = 0, MODE_MARK_PANORAMA, MODE_MARK_MOVIE };       // modes outside SET_EXPOSURE_MODE
enum PanoDir { PANO_RIGHT = 0, PANO_LEFT, PANO_UP, PANO_DOWN };                 // = the menu option order
enum FlashMark { FLASH_MARK_NONE = 0, FLASH_MARK_CHARGING, FLASH_MARK_READY };   // pop-up raised
// Stock still-count replacements (display/0016 s19): NO CARD, blinking "----", and the unusable-card variant 0.
enum MediaMark { MEDIA_MARK_NONE = 0, MEDIA_MARK_NO_CARD, MEDIA_MARK_UNAVAILABLE, MEDIA_MARK_ERROR };

// One AF frame: the rectangle on the panel and how the corners are drawn. The two marks are the parts of
// the focus mark at the bottom left and use no rectangle.
enum AfFrameKind { AF_FRAME_IDLE = 0, AF_FRAME_ZONE, AF_FRAME_OK, AF_MARK_DOT, AF_MARK_WAVES };
struct AfFrame { int x, y, w, h, kind; };
enum { AF_FRAMES_MAX = 12 };

// Metered Manual: M with a fixed ISO shows the distance to the metered exposure instead of the compensation.
enum MeteredMark { METERED_NONE, METERED_UNKNOWN, METERED_VALUE, METERED_OVER };   // OVER = clamped at 2 EV, blinks

// Scenes of Intelligent Auto and Superior Auto (display/0016 s3.1).
enum Scene { SCENE_NONE = 0, SCENE_BACKLIGHT, SCENE_LANDSCAPE, SCENE_NIGHT, SCENE_NIGHT_TRIPOD, SCENE_TWILIGHT, SCENE_LOW_LIGHT,
             SCENE_MACRO, SCENE_SPOTLIGHT, SCENE_BACKLIGHT_PORTRAIT, SCENE_NIGHT_PORTRAIT, SCENE_PORTRAIT, SCENE_INFANT, SCENE_COUNT };

// Smile Shutter display (display/0016): what the camera releases on, and how far the smile is.
struct SmileMeter {
    int sensitivity;                   // -1 = not shown, 0 slight, 1 normal, 2 big
    int score;                         // 0..100
};

enum FocusView { FOCUS_VIEW_NONE, FOCUS_VIEW_MAGNIFIER, FOCUS_VIEW_PLACE, FOCUS_VIEW_REVIEW };

struct CameraState {
    bool valid;                        // at least one successful read
    bool has[SET_COUNT];               // setting present in the last snapshot
    int  v[SET_COUNT];                 // A-side value (SET_SHUTTER/APERTURE: see below)
    int  apertureX100;                 // 0 unknown (e.g. 180 = F1.8)
    int  apertureMinX100, apertureMaxX100; // lens range, 0 unknown
    int  shutterNum, shutterDen;       // 0 unknown (1/640 -> 1, 640)
    bool shutterBulb;                 // manual exposure held by the shutter button
    int  batteryPct;                   // -1 unknown (no SDCom source known in M1)
    bool mediaAbsent;                  // confirmed empty stock media slots
    int  mediaMark;                    // MediaMark: what the stock shows instead of the shots count
    int  shotsRemaining;               // -1 unknown
    int  flashMark;                    // FlashMark
    int  meteredMark;                  // MeteredMark
    int  meteredTenths;                // signed EV x 10 for METERED_VALUE / METERED_OVER
    bool programShift;                 // P: the pair is shifted, shown as P*
    int  driveRaw;                     // engine drive code with its variant (menu/0012 s9), -1 unknown
    int  focusState;                   // FocusState
    AfFrame afFrames[AF_FRAMES_MAX];
    int  afFrameN;                     // -1 = the platform does not report AF frames
    SmileMeter smile;
    // Marks of the stock screen (display/0016 s3).
    int  steadyShot;                   // -1 not shown, 0 off, 1 on
    bool shakeWarning;                 // shutter too slow to hold the camera
    int  imageSize, imageQuality;      // engine values of the menu rows image-size / quality, -1 unknown
    bool hotWarning, nfcMark;
    int  whiteBalanceKelvin;           // zero unless the colour-temperature preset has a live value
    int  whiteBalanceAB, whiteBalanceGM;
    enum { STYLE_AXIS_UNAVAILABLE = 0xff };
    int  styleRaw;                    // stock Creative Style model ID, -1 unknown
    int  styleContrast, styleSaturation, styleSharpness; // signed -3..3 or STYLE_AXIS_UNAVAILABLE
    bool autoFramed, imageDatabaseError, focusMagnifier;
    bool afIlluminator;                // AF illuminator mark (display/0016 s9 and s19)
    bool steadyShotError;              // caution 22 flag 1466 (display/0016 s19)
    int  scene;                        // Scene recognised in the auto modes
    int  sceneProcess;                 // @M00B 33/0x171 in Superior Auto, 0 otherwise
    bool capturing;                    // a still is being exposed or processed: the mode cannot change
    int  movieState;                   // MovieState
    int  movieSec;                     // recorded seconds while MOVIE_REC
    int  movieRemainSec;               // card time left for a movie, -1 unknown
    int  movieFormat, movieRecSetting; // engine values of the menu rows movie-format / movie-rec, -1 unknown
    bool movieAudioOff, movieWindCut;  // Audio Recording Off / Wind Noise Reduction On
    int  zoomPermille;                 // 0 wide .. 1000 tele, -1 = lens has no zoom info
    int  focalMm;                      // focal length of a power zoom lens (stock bar readout), 0 hidden
    int  zoomKind;                     // 0 none, 1 smart, 2 clear image, 3 digital
    int  zoomMag10;                    // magnification x10 (18 = x1.8), 0 unknown
    int  focusView;                    // FocusView: what the camera shows instead of the plain live view
    int  magnifyStep, magnifyX, magnifyY;  // FOCUS_VIEW_MAGNIFIER: 3 choose the place, 1 x6.8, 2 x13.6; centre in 640 x 480
    int  portraitTimerMs;              // self-portrait timer (monitor flipped): ms left, 3000 = not started; -1 = other timer
    int  mfBarPermille;                // focus distance bar (MF / DMF): 0 near .. 1000 far, -1 = not shown
    int  mfDistMm;                     // its distance label: 0 none, -1 infinity, else mm
    int  wifiStatus;                   // WifiStatus
    bool airplaneMode;
    int  nfcState;                     // NfcState (NFS_OFF when there is no NFC backend)
    int  cardSession;                  // CardSession
    bool settingsSyncPending;          // card settings reloaded, engine not yet re-synced (writes refused)
    bool mechanicalOffRefused;         // the host rejected a physical OFF request
    unsigned monitorDisplayMask;       // enabled Monitor DISP modes, zero when unavailable
    MonitorGrid monitorGrid;
    bool superiorAuto;
    int  modeMark;                     // ModeMark
    int  panoDir;                      // PanoDir, -1 unknown (read in MODE_MARK_PANORAMA only)
    int  panoWide;                     // 1 = Wide, 0 = Standard
    int  sweepPermille;                // position of a running sweep 0..1000, -1 = not sweeping
    int  aspectRaw;                    // engine aspect value, -1 unknown
    bool spotArea;                     // the spot metering circle is shown
    bool exposureGuide;
    bool dialGuide;
    bool liveViewEffectsOff;
    unsigned nativeShootingKeys;      // Native assignments that the camera runs itself, without a screen.
    unsigned nativeModePickerKeys;    // Native assignments that our screens run, see customKey.
    unsigned char customKey[8];       // by ShootKey: customKeyAt() index of the assigned function
    long stampMs;

    CameraState() { reset(); }
    void reset() {
        valid = false;
        monitorDisplayMask = 0;
        monitorGrid = GRID_OFF;
        nativeShootingKeys = 0;
        nativeModePickerKeys = 0;
        for (unsigned i = 0; i < sizeof customKey; ++i) customKey[i] = 0;
        superiorAuto = false;
        modeMark = MODE_MARK_NONE;
        aspectRaw = -1; spotArea = false;
        panoDir = -1; panoWide = 0; sweepPermille = -1;
        exposureGuide = false;
        dialGuide = false;
        liveViewEffectsOff = false;
        for (int i = 0; i < SET_COUNT; i++) { has[i] = false; v[i] = 0; }
        apertureX100 = apertureMinX100 = apertureMaxX100 = 0;
        shutterNum = shutterDen = 0;
        shutterBulb = false;
        mediaAbsent = false;
        mediaMark = MEDIA_MARK_NONE;
        batteryPct = -1; shotsRemaining = -1; flashMark = FLASH_MARK_NONE; focusState = FOCUS_IDLE; afFrameN = -1; stampMs = 0;
        capturing = false; meteredMark = METERED_NONE; meteredTenths = 0; programShift = false; driveRaw = -1; smile.sensitivity = -1; smile.score = 0;
        steadyShot = imageSize = imageQuality = -1; shakeWarning = hotWarning = nfcMark = false; scene = SCENE_NONE; sceneProcess = 0; zoomKind = 0;
        whiteBalanceKelvin = 0;
        whiteBalanceAB = whiteBalanceGM = 0;
        styleRaw = -1;
        styleContrast = styleSaturation = styleSharpness = STYLE_AXIS_UNAVAILABLE;
        autoFramed = imageDatabaseError = focusMagnifier = false;
        afIlluminator = steadyShotError = false;
        movieState = MOVIE_IDLE; movieSec = 0; movieRemainSec = -1;
        movieFormat = movieRecSetting = -1; movieAudioOff = movieWindCut = false;
        airplaneMode = false;
        wifiStatus = WIFI_NONE; nfcState = 0; cardSession = CARD_NONE; settingsSyncPending = false;
        focusView = FOCUS_VIEW_NONE; portraitTimerMs = -1; magnifyStep = magnifyX = magnifyY = 0;
        mechanicalOffRefused = false; zoomPermille = -1; focalMm = 0; zoomMag10 = 0; mfBarPermille = -1; mfDistMm = 0;
    }
    bool get(int id, int *out) const {
        if (id <= SET_NONE || id >= SET_COUNT || !has[id]) return false;
        if (out) *out = v[id];
        return true;
    }
};

} // namespace uicore
