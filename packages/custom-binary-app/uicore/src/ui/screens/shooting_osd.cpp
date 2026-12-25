// M1 shooting OSD: mode / drive / focus icons, shots-remaining + battery, and the
// SS / F / EV / ISO row, laid out like Track A's ShootingOsd (853-wide logical layout
// squeezed X0.75 -> 640 physical; icons and the baked fonts are already physical).
// The wheel changes the highlighted value. The four-way keys open custom pickers,
// with DOWN selecting shutter/aperture in manual exposure.
// Also: REC / movie time, self-timer countdown, zoom + MF-distance bars, AE-lock tag,
// focus frame (white busy / green ok / orange fail), shutter blackout flash, DISP toggle.
// Consumes only abstract actions (platform keymap decides which button is which).
#include "uicore/menu_gen.h"
#include "uicore/apply.h"
#include "uicore/screen.h"
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/camera_model.h"
#include "uicore/gfx.h"
#include "uicore/keymap_shoot.h"
#include "uicore/left_rail.h"
#include "uicore/log.h"
#include "../../../gen/icons.h"
#include <algorithm>
#include <math.h>
#include <stdio.h>
#include <string.h>

namespace uicore {
namespace {

// Track A lays the OSD out on the 640x480 framebuffer at the emulator golden density 1.7
// (text sp -> px, dp() for margins/spacers); only its own shapes are pre-squeezed by X_SCALE.
// Measured from the golden: 24sp digits ~30px tall, 13dp battery 22 px tall.
static inline int dp(int v) { return (v * 17 + 5) / 10; }

const Color kActive   = { 0xff, 0xd4, 0x00, 255 };
const Color kDisabled = { 0x6e, 0x6e, 0x6e, 255 };
const Color kWhite    = { 255, 255, 255, 255 };
const long kExposureGuideMs = 2500;
const long  kTargetTimeoutMs = 6000;
const long  kZoomShowMs = 2000;
const long  kFlashMs = 220;          // shutter blackout fade

enum Target { T_MAIN, T_ALT, T_ISO, T_EV };

int modeIcon(int v) {
    switch (v) {
        case 0:  return ICON_S_16_DD_PARTS_OSD_ICON_MODE_IAUTO;
        case 16: return ICON_S_16_DD_PARTS_OSD_ICON_MODE_P;
        case 17: return ICON_S_16_DD_PARTS_OSD_ICON_MODE_S;
        case 18: return ICON_S_16_DD_PARTS_OSD_ICON_MODE_A;
        case 19: return ICON_S_16_DD_PARTS_OSD_ICON_MODE_M;
        case 24: return ICON_S_16_DD_PARTS_OSD_ICON_MODE_ANTIMOTIONBLUR;
        case 2:  return ICON_S_16_DD_PARTS_OSD_ICON_MODE_SCENESELECTION_PORTRAIT;
        case 3:  return ICON_S_16_DD_PARTS_OSD_ICON_MODE_SCENESELECTION_LANDSCAPE;
        case 4:  return ICON_S_16_DD_PARTS_OSD_ICON_MODE_SCENESELECTION_NIGHTVIEW;
        case 5:  return ICON_S_16_DD_PARTS_OSD_ICON_MODE_SCENESELECTION_NIGHTPORTRAIT;
        case 9:  return ICON_S_16_DD_PARTS_OSD_ICON_MODE_SCENESELECTION_SUNSET;
        case 12: return ICON_S_16_DD_PARTS_OSD_ICON_MODE_SCENESELECTION_SPORTSACTION;
        case 23: return ICON_S_16_DD_PARTS_OSD_ICON_MODE_SCENESELECTION_HANDHELDTWILIGHT;
        case 31: return ICON_S_16_DD_PARTS_OSD_ICON_MODE_SCENESELECTION_MACRO;
        default: return -1;
    }
}

int driveIcon(int drive, int selfTimer) {
    if (selfTimer == 10) return ICON_S_16_DD_PARTS_OSD_ICON_SETTING_DRIVEMODE_SELFTIMER_10;
    if (selfTimer == 2)  return ICON_S_16_DD_PARTS_OSD_ICON_SETTING_DRIVEMODE_SELFTIMER_2;
    switch (drive) {
        case 1:  return ICON_S_16_DD_PARTS_OSD_ICON_SETTING_DRIVEMODE_CONT;
        case 2:  return ICON_S_16_DD_PARTS_OSD_ICON_SETTING_DRIVEMODE_BRKC_03EV;
        case 3:  return ICON_S_16_DD_PARTS_OSD_ICON_SETTING_DRIVEMODE_SPEEDPRIORITYCONT;
        default: return ICON_S_16_DD_PARTS_OSD_ICON_SETTING_DRIVEMODE_SINGLE;
    }
}

// Drive modes the icon atlas has no picture for: two short lines in the place of the icon.
bool driveBadge(int raw, const char **a, const char **b) {
    static const char *const kEv[10] = { 0, "0.3EV", 0, 0, 0, "0.7EV", 0, "1.0EV", "2.0EV", "3.0EV" };
    if (raw == 7 || raw == 8) { *a = "10s"; *b = raw == 7 ? "C3" : "C5"; return true; }
    if (raw == 13) return false;                                        // BRK C 0.3EV has an icon
    if (raw >= 12 && raw <= 31) { *a = raw < 22 ? "BRK C" : "BRK S"; *b = kEv[(raw - 12) % 10]; return *b != 0; }
    if (raw >= 32 && raw <= 35) { *a = raw < 34 ? "BRK WB" : "BRK DRO"; *b = raw & 1 ? "Hi" : "Lo"; return true; }
    return false;
}

int focusIcon(int focusMode, int afMode) {
    if (focusMode == 6)  return ICON_S_16_DD_PARTS_OSD_ICON_SETTING_AUTOFOCUSMODE_MF;
    if (focusMode == 10) return ICON_S_16_DD_PARTS_OSD_ICON_SETTING_AUTOFOCUSMODE_DMF;
    return afMode == 2 ? ICON_S_16_DD_PARTS_OSD_ICON_SETTING_AUTOFOCUSMODE_AF_C
                       : ICON_S_16_DD_PARTS_OSD_ICON_SETTING_AUTOFOCUSMODE_AF_S;
}

const char *modeText(int v) {
    switch (exposureKindOf(v)) {
        case EXK_AUTO: return "AUTO"; case EXK_PROGRAM: return "P"; case EXK_SHUTTER: return "S";
        case EXK_APERTURE: return "A"; case EXK_MANUAL: return "M";
        default: { const char *l = catalogLabel(SET_EXPOSURE_MODE, v); return l ? l : "?"; }
    }
}

// 1/640, 30", 1.3"
void fmtShutter(const CameraState &s, char *out, int n) {
    if (s.shutterBulb) { snprintf(out, n, "BULB"); return; }
    if (s.shutterNum <= 0 || s.shutterDen <= 0) { out[0] = 0; return; }
    if (s.shutterNum >= s.shutterDen) {
        int tenths = (s.shutterNum * 10 + s.shutterDen / 2) / s.shutterDen;
        if (tenths % 10 == 0) snprintf(out, n, "%d\"", tenths / 10);
        else                  snprintf(out, n, "%d.%d\"", tenths / 10, tenths % 10);
    } else if (s.shutterNum == 1) snprintf(out, n, "1/%d", s.shutterDen);
    else snprintf(out, n, "%d/%d", s.shutterNum, s.shutterDen);
}

void fmtEv(int ev, char *out, int n) {      // 1/3 EV steps
    int a = ev < 0 ? -ev : ev;
    int tenths = (a * 10 + 1) / 3;          // 1->0.3, 2->0.7, 3->1.0
    const char *sign = ev > 0 ? "+" : (ev < 0 ? "-" : "\xc2\xb1");
    snprintf(out, n, "%s%d.%d", sign, tenths / 10, tenths % 10);
}

// ---- Quick bar (CENTER/OK on the shooting OSD) ----
// Track A's horizontal quick-access bar (CameraMenu, opened by DOWN): the most-used settings in a
// bottom strip, LEFT/RIGHT to move, the wheel to change the value inline, OK/MENU to close. The slot
// set mirrors Track A's QUICK_DEFAULTS (whitebalance / focus-mode / focus-area-type ...) plus the other
// everyday dials the task calls out (drive / ISO / metering); EV is left out because the OSD already
// adjusts it on the wheel via the RIGHT target. All six are catalog-backed and apply through the model
// (CameraModel::setSetting -> SDCom), so RAM-only and brick-safe.
// The last cell opens the full in-UI Fn panel.
const int QB_FN = -1;
const struct FnCell { const char *key, *label, *fallback; } kFnCells[] = {
    { "shoot-mode",    "촬영 모드", "Mode" },
    { "drive",         "드라이브", "Drive" },
    { "flash-mode",    "플래시",   "Flash" },
    { "flash-comp",    "플래시 EV", "Flash EV" },
    { "focus-mode",    "초점 모드", "Focus" },
    { "focus-area",    "초점 영역", "AF Area" },
    { "exposure-comp", "노출 보정", "EV" },
    { "iso",           "ISO",      "ISO" },
    { "metering",      "측광",     "Metering" },
    { "white-balance", "WB",       "WB" },
    { "dro-hdr",       "DRO/HDR",  "DRO/HDR" },
    { "creative-style","스타일",   "Style" },
};
enum { FN_COLS = 6, FN_COUNT = sizeof kFnCells / sizeof kFnCells[0] };

// S09 catalog ranges for the stock mode families. The timer rail orders 2 s before 10 s.
const struct FnDriveFamily { int first, count; const char *label, *fallback; } kFnDriveFamilies[] = {
    {  0, 1, "단일 촬영", "Single" },
    {  1, 1, "연속 촬영", "Continuous" },
    {  2, 1, "속도우선 연속", "Speed Priority" },
    {  3, 2, "셀프타이머", "Self-timer" },
    {  5, 2, "연속 셀프타이머", "Cont. Self-timer" },
    {  7, 5, "연속 브래킷", "Cont. Bracket" },
    { 12, 5, "단일 브래킷", "Single Bracket" },
    { 17, 2, "WB 브래킷", "WB Bracket" },
    { 19, 2, "DRO 브래킷", "DRO Bracket" },
};
const int kFnDriveFamilyCount = sizeof kFnDriveFamilies / sizeof kFnDriveFamilies[0];

int fnDriveFamily(int option) {
    for (int i = kFnDriveFamilyCount - 1; i > 0; --i)
        if (option >= kFnDriveFamilies[i].first) return i;
    return 0;
}

int fnDriveOption(int family, int variant) {
    const FnDriveFamily &range = kFnDriveFamilies[family];
    return range.first + (family == 3 ? range.count - 1 - variant : variant);
}

int fnDriveVariant(int family, int option) {
    const FnDriveFamily &range = kFnDriveFamilies[family];
    return family == 3 ? range.first + range.count - 1 - option : option - range.first;
}

struct QbSlot { int id; const char *name; };
const QbSlot kQbSlots[] = {
    { SET_DRIVE,      "\xeb\x93\x9c\xeb\x9d\xbc\xec\x9d\xb4\xeb\xb8\x8c" },               // 드라이브
    { SET_ISO,        "ISO" },
    { SET_WB,         "\xed\x99\x94\xec\x9d\xb4\xed\x8a\xb8\xeb\xb0\xb8\xeb\x9f\xb0\xec\x8a\xa4" }, // 화이트밸런스
    { SET_METERING,   "\xec\xb8\xa1\xea\xb4\x91" },                                       // 측광
    { SET_FOCUS_AREA, "\xec\xb4\x88\xec\xa0\x90\xec\x98\x81\xec\x97\xad" },               // 초점영역
    { SET_FOCUS_MODE, "\xec\xb4\x88\xec\xa0\x90\xeb\xaa\xa8\xeb\x93\x9c" },               // 초점모드
    { QB_FN,          "Fn" },
};
const int kQbCount = (int)(sizeof kQbSlots / sizeof kQbSlots[0]);

// Short Korean value labels for the quick bar (0 = fall back to the catalog's own label / number).
const char *qbKoLabel(int id, int val) {
    switch (id) {
        case SET_DRIVE: switch (val) {
            case 0: return "\xeb\x8b\xa8\xec\x9d\xbc";        // 단일
            case 1: return "\xec\x97\xb0\xec\x86\x8d";        // 연속
            case 2: return "\xeb\xb8\x8c\xeb\x9e\x98\xed\x82\xb7"; // 브래킷
            case 3: return "\xec\x86\x8d\xeb\x8f\x84\xec\x9a\xb0\xec\x84\xa0"; } break; // 속도우선
        case SET_WB: switch (val) {
            case 0:  return "\xec\x9e\x90\xeb\x8f\x99";        // 자동
            case 1:  return "\xeb\xb0\xb1\xec\x97\xb4\xeb\x93\xb1"; // 백열등
            case 3:  return "\xec\x98\xa8\xeb\xb0\xb1\xec\x83\x89"; // 온백색
            case 4:  return "\xed\x83\x9c\xec\x96\x91\xea\xb4\x91"; // 태양광
            case 5:  return "\xed\x9d\x90\xeb\xa6\xbc";        // 흐림
            case 7:  return "\xea\xb7\xb8\xeb\x8a\x98";        // 그늘
            case 8:  return "\xec\xa3\xbc\xeb\xb0\xb1\xec\x83\x89"; // 주백색
            case 9:  return "\xeb\x83\x89\xeb\xb0\xb1\xec\x83\x89"; // 냉백색
            case 10: return "\xec\xa3\xbc\xea\xb4\x91\xec\x83\x89"; // 주광색
            case 11: return "\xed\x94\x8c\xeb\x9e\x98\xec\x8b\x9c"; // 플래시
            case 14: return "\xec\x82\xac\xec\x9a\xa9\xec\x9e\x90"; // 사용자
            case 15: return "\xec\x83\x89\xec\x98\xa8\xeb\x8f\x84"; // 색온도
            case 16: return "\xec\x88\x98\xec\xa4\x91"; } break;    // 수중
        case SET_METERING: switch (val) {
            case 0: return "\xeb\xa9\x80\xed\x8b\xb0";        // 멀티
            case 2: return "\xec\xa4\x91\xec\x95\x99\xec\xa4\x91\xec\xa0\x90"; // 중앙중점
            case 3: return "\xec\x8a\xa4\xed\x8c\x9f"; } break;     // 스팟
        case SET_FOCUS_AREA: switch (val) {
            case 0:  return "\xeb\xa9\x80\xed\x8b\xb0";       // 멀티
            case 1:  return "\xec\xa4\x91\xec\x95\x99";       // 중앙
            case 3:  return "\xed\x94\x8c\xeb\xa0\x89\xec\x8b\x9c\xeb\xb8\x94"; // 플렉시블
            case 5:  return "\xec\x8a\xa4\xed\x8c\x9f";       // 스팟
            case 6:  return "\xeb\xa1\x9c\xec\xbb\xac";       // 로컬
            case 11: return "\xec\x99\x80\xec\x9d\xb4\xeb\x93\x9c"; } break; // 와이드
        case SET_FOCUS_MODE: switch (val) {
            case 0:  return "AF";
            case 6:  return "MF";
            case 10: return "DMF"; } break;
    }
    return 0;
}

// Wrap-around neighbour over the catalog's value table (ENUM/LIST); returns the new value.
int qbCycle(const SettingDef *d, int cur, int dir) {
    if (!d || d->nVals <= 0) return cur;
    int idx = 0;
    for (int i = 0; i < d->nVals; i++) if (d->vals[i].value == cur) { idx = i; break; }
    idx = (idx + dir + d->nVals) % d->nVals;
    return d->vals[idx].value;
}

void qbValueLabel(int id, int val, char *out, int n) {
    if (id == QB_FN) { snprintf(out, n, "\xec\x97\xb4\xea\xb8\xb0"); return; }   // 열기
    const char *k = qbKoLabel(id, val);
    if (k) { snprintf(out, n, "%s", k); return; }
    const char *l = catalogLabel(id, val);
    if (l) { snprintf(out, n, "%s", l); return; }
    snprintf(out, n, "%d", val);
}

// ---- Mode / drive pickers (CENTER = exposure mode, LEFT = drive mode) ----
// Track A's onCameraKeyDown: ENTER -> openModePicker (exposure/scene mode), LEFT -> openDrivePicker.
// Two modals matched to Track A: the mode picker is OptionPicker.openGridScreen -- a full-screen black
// grid of GRID_COLS icon+name cells (4-way + dial), and the drive picker is DrivePicker -- a centred
// dark card with two columns (drive mode + self-timer). Both apply through CameraModel::setSetting.
enum ModalKind { MOD_NONE = 0, MOD_MODE, MOD_DRIVE };
enum { GRID_COLS = 3, GRID_ROWS = 5 };               // OptionPicker grid geometry

// Display order (iAuto, P, A, S, M, then the advanced/scene modes) over SET_EXPOSURE_MODE values.
const int kModeOrder[]  = { 0, MODE_PICK_SUPERIOR, 16, 18, 17, 19, MODE_PICK_MOVIE_P, MODE_PICK_MOVIE_A, MODE_PICK_MOVIE_S, MODE_PICK_MOVIE_M, MODE_PICK_PANORAMA,
                            24, 23, 2, 3, 12, 31, 5, 4, 9 };
const int kModeOrderN   = (int)(sizeof kModeOrder / sizeof kModeOrder[0]);
// Track A drive order: single, burst, speed-priority burst, bracket.
const int kDriveOrder[] = { 0, 1, 3, 2 };
const int kDriveOrderN  = (int)(sizeof kDriveOrder / sizeof kDriveOrder[0]);
// Self-timer values the a5000 HAL exposes (SET_SELF_TIMER): off / 2s / 10s.
const int kTimerOrder[] = { 0, 2, 10 };
const int kTimerOrderN  = (int)(sizeof kTimerOrder / sizeof kTimerOrder[0]);
const char *timerLabelKo(int v) { return v == 0 ? "끔" : v == 2 ? "2초" : v == 10 ? "10초" : "?"; }

// UTF-8 aware truncation to fit maxPx physical pixels (keeps whole characters).
void fitPx(const Gfx &g, int font, const char *s, int maxPx, char *out, int outN) {
    int n = (int)strlen(s);
    if (n >= outN) n = outN - 1;
    memcpy(out, s, n); out[n] = 0;
    while (n > 0 && g.textWidth(font, out) > maxPx) {
        n--;
        while (n > 0 && (out[n] & 0xC0) == 0x80) n--;   // back to a character boundary
        out[n] = 0;
    }
}

// P/A/S/M are shown as a compact text glyph in the grid icon slot (balanced with the scene pictograms),
// so their labels drop the leading letter to avoid showing it twice. Scene modes keep their full name.
const char *modeLetter(int v) {
    switch (v) { case 16: return "P"; case 17: return "S"; case 18: return "A"; case 19: return "M"; case MODE_PICK_SUPERIOR: return "iA+"; }
    return 0;
}
const char *modeLabelKo(int v) {
    switch (v) {
        case 0:  return "자동";
        case MODE_PICK_SUPERIOR: return "프리미엄 자동";
        case MODE_PICK_MOVIE_P:  return "동영상 P";
        case MODE_PICK_MOVIE_A:  return "동영상 A";
        case MODE_PICK_MOVIE_S:  return "동영상 S";
        case MODE_PICK_MOVIE_M:  return "동영상 M";
        case MODE_PICK_PANORAMA: return "파노라마";
        case 16: return "프로그램";
        case 18: return "조리개 우선";
        case 17: return "셔터 우선";
        case 19: return "수동 노출";
        case 24: return "안티모션블러";
        case 23: return "핸드헬드야경";
        case 2:  return "인물";
        case 3:  return "풍경";
        case 12: return "스포츠";
        case 31: return "매크로";
        case 5:  return "야경인물";
        case 4:  return "야경";
        case 9:  return "일몰";
    }
    return 0;
}
const char *driveLabelKo(int v) {
    switch (v) {
        case 0: return "단일 촬영";
        case 1: return "연속 촬영";
        case 3: return "속도우선 연속";
        case 2: return "연속 브래킷";
    }
    return 0;
}

class ShootingScreen : public Screen {
public:
    ShootingScreen() : target_(T_MAIN), lastUse_(0), zoomUntil_(0), zoomSeen_(-1), disp_(DISP_GRAPHIC),
                       histogramAt_(-1000), infoAt_(-1000), info_(), histogramVisible_(false), exposureGuideUntil_(0),
                       noticeFrom_(-1), noticeSync_(false), noticeOver_(false),
                       qbOpen_(false), qbSel_(0), fnOpen_(false), fnSel_(0), fnItem_(-1), fnOption_(-1), fnColumn_(0),
                       fnError_(false), fnApplyUnconfirmed_(false), fnStamp_(-1), fnValues_(), fnAvail_(), fnRailState_(), fnPending_(), pickerFromMenu_(false), modal_(MOD_NONE), gridFromMenu_(false), modalSel_(0),
                       dSel_(0), tSel_(0), dCol_(0), driveError_(false) {}
    void openMenuPicker(App &app, int item) {
        pickerFromMenu_ = true;
        openFnPicker(app.model(), item);
    }
    const char *title() const { return "SHOOTING"; }
    Context context() const { return pickerFromMenu_ ? CTX_MENU : CTX_SHOOTING; }
    bool acceptsNativeShootingKeys() const {
        return modal_ == MOD_NONE && !qbOpen_ && !fnOpen_ && fnItem_ < 0;
    }

    Axis mainAxis(const CameraState &s) const {
        int mv = 0; s.get(SET_EXPOSURE_MODE, &mv);
        ExposureKind k = exposureKindOf(mv);
        if (k == EXK_APERTURE) return AXIS_APERTURE;
        if (k == EXK_SHUTTER || k == EXK_MANUAL) return AXIS_SHUTTER;
        return k == EXK_PROGRAM ? AXIS_PROGRAM : AXIS_SHUTTER;
    }

    // Which value the wheel changes now (-1 = none highlighted but program shift possible).
    int activeAxis(const CameraState &s) const {
        switch (target_) {
            case T_ISO: return AXIS_ISO;
            case T_EV:  return AXIS_EV;
            case T_ALT: return AXIS_APERTURE;
            default: return mainAxis(s);
        }
    }

    void onAction(Action a, int value, App &app) {
        if (a == ACT_RETURN_TO_SHOOTING) {
            fnOpen_ = qbOpen_ = false;
            closeFnPicker();
            modal_ = MOD_NONE;
            gridFromMenu_ = false;
            return;
        }
        CameraModel &m = app.model();
        long now = app.nowMs();
        takeModeGrid(app);
        if (target_ != T_MAIN && now - lastUse_ > kTargetTimeoutMs) target_ = T_MAIN;
        if (a == ACT_SHUTTER_HALF) {
            if (value && (fnOpen_ || fnItem_ >= 0 || modal_ == MOD_DRIVE)) {
                fnOpen_ = false;
                closeFnPicker();
                modal_ = MOD_NONE;
                if (pickerFromMenu_) app.popScreen();
            }
            m.halfShutter(value != 0);
            return;
        }
        if (a == ACT_SHUTTER_FULL)  { if (value != 2) m.fullShutter(value != 0); return; }
        if (value == 0) return;
        switch (a) {
            case ACT_NAV_LEFT: case ACT_NAV_RIGHT: {
                const bool moves = (fnOpen_ && fnItem_ < 0) || modal_ == MOD_MODE ||
                                   (qbOpen_ && (a == ACT_NAV_RIGHT || qbSel_ > 0));
                if (!moves && !app.pickerActionAllowed()) return;
                break;
            }
            case ACT_CONFIRM: case ACT_BACK: case ACT_MENU: case ACT_FN:
                if (!app.pickerActionAllowed()) return;
                break;
            default: break;
        }
        if (modal_ != MOD_NONE) { modalAction(a, app, m); return; }  // mode / drive picker grabs keys
        if (fnItem_ >= 0) {
            fnPickerAction(a, app, m);
            if (pickerFromMenu_ && fnItem_ < 0) app.popScreen();
            return;
        }
        if (fnOpen_) { fnAction(a, m); return; }
        if (qbOpen_) { quickBarAction(a, app, m); return; }   // quick bar grabs all discrete keys while open
        switch (a) {
            case ACT_MOVIE_REC: m.toggleMovie(); break;
            case ACT_ZOOM_T: case ACT_ZOOM_W:
                m.zoom(a == ACT_ZOOM_T ? +1 : -1); zoomUntil_ = now + kZoomShowMs; break;
            case ACT_CUSTOM_1: case ACT_DELETE: if (value == 1) dispatchKey(SK_C1, now, app, m); break;   // the ? / Delete button, customizable (default: DISP)
            case ACT_DIAL_MAIN_CW:  case ACT_DIAL_MAIN_CCW: {
                lastUse_ = now;
                if (m.state().modeMark == MODE_MARK_PANORAMA && target_ == T_MAIN) {
                    turnPanorama(m, a == ACT_DIAL_MAIN_CW ? 1 : -1);
                    break;
                }
                const Axis axis = static_cast<Axis>(activeAxis(m.state()));
                if (m.state().exposureGuide && axis == AXIS_PROGRAM)
                    exposureGuideUntil_ = now + kExposureGuideMs;
                m.step(axis, a == ACT_DIAL_MAIN_CW ? +1 : -1);
                break;
            }
            case ACT_DIAL_SUB_CW: case ACT_DIAL_SUB_CCW: {   // 2nd dial (a6400): aperture / EV
                lastUse_ = now;
                int mv = 0; m.state().get(SET_EXPOSURE_MODE, &mv);
                Axis ax = exposureKindOf(mv) == EXK_MANUAL ? AXIS_APERTURE : AXIS_EV;
                m.step(ax, a == ACT_DIAL_SUB_CW ? +1 : -1);
                break;
            }
            // The four-way keys and CENTER use the assignable shooting keymap.
            case ACT_NAV_UP:    dispatchKey(SK_UP, now, app, m); break;
            case ACT_NAV_DOWN:  dispatchKey(SK_DOWN, now, app, m, value); break;
            case ACT_NAV_LEFT:  dispatchKey(SK_LEFT, now, app, m); break;
            case ACT_NAV_RIGHT: dispatchKey(SK_RIGHT, now, app, m); break;
            case ACT_CONFIRM:   dispatchKey(SK_CENTER, now, app, m); break;
            // Dedicated hardware buttons stay fixed (so MENU / PLAY are always reachable).
            case ACT_FN:        openFn(app); break;
            case ACT_PLAYBACK:  openGallery(app); break;                          // M3 gallery
            case ACT_MENU:      app.pushScreen(createMenuScreen()); break;        // M2 cascade main menu
            default: break;
        }
    }

    void openGallery(App &app) {
        app.pushScreen(createPlaybackScreen());
        if (app.media()) app.media()->refresh();       // new captures since the last scan
        app.model().menuOpened();                      // the gallery hands some actions to the stock browser (menu/0013 s1.2)
    }

    // Run one assignable function (shared by every customizable key). Keeps the quick-bar /
    // picker / target logic exactly as before; only the key->function routing is table-driven.
    // The stock panorama screen turns the direction clockwise with the wheel, one step per detent.
    void turnPanorama(CameraModel &m, int step) {
        static const int cw[4] = { PANO_RIGHT, PANO_DOWN, PANO_LEFT, PANO_UP };
        const int item = menuItemIndex("pano-dir"), dir = m.state().panoDir;
        if (item < 0 || dir < 0 || m.state().sweepPermille >= 0) return;
        m.applySetting(item, cw[(indexOf(cw, 4, dir) + step) & 3]);
    }

    void dispatchFunc(ShootFunc fn, long now, App &app, CameraModel &m) {
        // Sweep Panorama sets shutter, aperture and ISO itself: the wheel targets leave the direction and EV.
        if (m.state().modeMark == MODE_MARK_PANORAMA && (fn == SF_EXPO_TARGET || fn == SF_ISO_EV || fn == SF_ISO || fn == SF_SHUTTER)) {
            lastUse_ = now;
            target_ = target_ == T_EV || fn == SF_SHUTTER ? T_MAIN : T_EV;
            return;
        }
        switch (fn) {
            case SF_QUICK_BAR:    qbOpen_ = true; qbSel_ = 0; lastUse_ = now; break;
            case SF_EXPO_TARGET:  lastUse_ = now; target_ = (target_ == T_MAIN) ? T_ALT : T_MAIN; break;
            case SF_ISO_EV:       lastUse_ = now; target_ = (target_ == T_ISO)  ? T_EV  : T_ISO;  break;
            case SF_ISO:          lastUse_ = now; target_ = T_ISO;  break;
            case SF_ISO_PICKER:   openFnPicker(m, menuItemIndex("iso")); break;
            case SF_EXPOSURE_CONTROL: {
                const int mode = currentPick(m.state());
                if (mode == 19 || mode == MODE_PICK_MOVIE_M) {
                    lastUse_ = now;
                    target_ = target_ == T_ALT ? T_MAIN : T_ALT;
                } else openFnPicker(m, menuItemIndex("exposure-comp"));
                break;
            }
            case SF_SHUTTER:      lastUse_ = now; target_ = T_MAIN; break;
            case SF_MODE_PICKER:  openModal(MOD_MODE, m);  break;
            case SF_DRIVE_PICKER: openModal(MOD_DRIVE, m); break;
            case SF_PLAYBACK:     openGallery(app); break;
            case SF_MENU:         app.pushScreen(createMenuScreen());     break;
            case SF_DISP:         cycleDisplay(m.state()); break;
            case SF_AE_LOCK: {                                           // toggle AE lock
                int cur = 0; m.state().get(SET_AE_LOCK, &cur);
                m.setSetting(SET_AE_LOCK, cur ? 0 : 1); break;
            }
            case SF_STOCK_FN: openFn(app); lastUse_ = now; break;
            case SF_NONE: default: break;
        }
    }
    void dispatchKey(ShootKey k, long now, App &app, CameraModel &m, int value = 1) {
        const ShootKeymap &keymap = shootKeymap();
        const CameraState &state = m.state();
        const unsigned bit = 1u << k;
        if (state.valid && !state.settingsSyncPending && (state.nativeModePickerKeys & bit) &&
            !(keymap.overrideMask & bit)) {
            if (value == 1 && m.itemAvail(menuItemIndex("shoot-mode"), -1) == AV_OK)
                stockItem(m, "shoot-mode");
            return;
        }
        dispatchFunc(keymap.func(k), now, app, m);
    }

    // ---- mode / drive picker modals ----
    static int indexOf(const int *ord, int n, int v) { for (int i = 0; i < n; i++) if (ord[i] == v) return i; return 0; }
    bool bracketSel() const { return kDriveOrder[dSel_] == 2; }    // bracket forbids self-timer (Track A)

    // The menu row "Shoot Mode" closes the menu and opens the grid here. A cancel goes back to that row, as in stock.
    void takeModeGrid(App &app) {
        if (!app.takeModeGrid()) return;
        qbOpen_ = false;
        fnOpen_ = false;
        closeFnPicker();
        openModal(MOD_MODE, app.model());
        gridFromMenu_ = true;
    }

    void openModal(int kind, CameraModel &m) {
        modal_ = kind;
        gridFromMenu_ = false;
        const CameraState &st = m.state();
        if (kind == MOD_MODE) {
            modalSel_ = indexOf(kModeOrder, kModeOrderN, currentPick(st));
        } else {
            int dv = 0, tv = 0; st.get(SET_DRIVE, &dv); st.get(SET_SELF_TIMER, &tv);
            dSel_ = indexOf(kDriveOrder, kDriveOrderN, dv);
            tSel_ = indexOf(kTimerOrder, kTimerOrderN, tv);
            dCol_ = 0;
            driveError_ = false;
            if (bracketSel()) tSel_ = 0;                          // off
        }
    }

    void modalAction(Action a, App &app, CameraModel &m) {
        if (modal_ == MOD_MODE) { modeGridAction(a, app, m); return; }
        driveAction(a, m);
    }

    // the kModeOrder value of the camera's present mode
    friend const char *shootModeLabel(const CameraState &s);
    static int currentPick(const CameraState &s) {
        int cur = 0; s.get(SET_EXPOSURE_MODE, &cur);
        if (s.modeMark == MODE_MARK_PANORAMA) return MODE_PICK_PANORAMA;
        if (s.modeMark == MODE_MARK_MOVIE) return cur == 18 ? MODE_PICK_MOVIE_A : cur == 17 ? MODE_PICK_MOVIE_S : cur == 19 ? MODE_PICK_MOVIE_M : MODE_PICK_MOVIE_P;
        return s.superiorAuto ? MODE_PICK_SUPERIOR : cur;
    }

    // OptionPicker grid: dial/LEFT/RIGHT step sequentially, UP/DOWN move one grid row (same column).
    void modeGridAction(Action a, App &app, CameraModel &m) {
        int n = kModeOrderN;
        switch (a) {
            case ACT_NAV_LEFT: case ACT_DIAL_MAIN_CCW: case ACT_DIAL_SUB_CCW:
                if (modalSel_ > 0) modalSel_--; break;
            case ACT_NAV_RIGHT: case ACT_DIAL_MAIN_CW: case ACT_DIAL_SUB_CW:
                if (modalSel_ < n - 1) modalSel_++; break;
            case ACT_NAV_UP:   if (modalSel_ - GRID_COLS >= 0) modalSel_ -= GRID_COLS; break;
            case ACT_NAV_DOWN: {
                int t = modalSel_ + GRID_COLS;
                if (t < n) modalSel_ = t;
                else if (modalSel_ / GRID_COLS < (n - 1) / GRID_COLS) modalSel_ = n - 1;  // clamp onto short last row
                break;
            }
            case ACT_CONFIRM: {
                // While a picture is taken the grid waits. If the platform refuses for another reason (no route,
                // or not now), the stock mode screen takes over.
                int v = kModeOrder[modalSel_];
                if (m.state().capturing) break;
                if (!m.setSetting(SET_EXPOSURE_MODE, v)) {
                    if (fnOpen_) fnError_ = true;
                    else stockItem(m, "shoot-mode");
                }
                fnStamp_ = -1;
                modal_ = MOD_NONE; break;
            }
            case ACT_FN:
                if (fnOpen_) { fnOpen_ = false; modal_ = MOD_NONE; }
                break;
            case ACT_MENU: case ACT_BACK:
                modal_ = MOD_NONE;
                if (gridFromMenu_) app.pushScreen(createMenuScreen(true));
                break;
            default: break;
        }
    }

    // Run the stock menu item behind one of our menu rows (its own screen; the platform hands the panel
    // and keys to the stock camera and takes them back when that screen closes).
    static bool stockItem(CameraModel &m, const char *key) {
        int mi = menuItemIndex(key);
        if (mi < 0 || kMenuItems[mi].group < 0) return false;
        char g[8]; snprintf(g, sizeof g, "%d", kMenuItems[mi].group);
        return m.systemAction(SYS_STOCK_ITEM, g) == SA_DONE;
    }

    // DrivePicker: LEFT/RIGHT switch column (right blocked while bracket), UP/DOWN/dial move in the active
    // column (wrap), OK applies drive + self-timer, MENU cancels.
    void driveAction(Action a, CameraModel &m) {
        if (a == ACT_CONFIRM) fnRailState_.item = -1;
        DriveRailContext context = { this, &m, 0, menuItemIndex("drive") };
        LeftRail rail = makeDriveRail(context);
        const LeftRailResult result = handleLeftRail(a, rail);
        if (result == LEFT_RAIL_CANCEL) { modal_ = MOD_NONE; return; }
        if (result == LEFT_RAIL_MOVED) {
            dSel_ = rail.columns[0].selected;
            tSel_ = rail.columns[1].selected;
            dCol_ = rail.activeColumn;
            if (bracketSel()) { dCol_ = 0; tSel_ = 0; }
            driveError_ = false;
            return;
        }
        if (result == LEFT_RAIL_UNAVAILABLE) { driveError_ = true; return; }
        if (result != LEFT_RAIL_CONFIRM) return;
        const bool needStock = bracketSel() || kTimerOrder[tSel_] != 0;
        // Preserve the direct key's native timer/bracket editor and ordinary checked writes.
        const bool available = driveRailRow(&context, 0, dSel_).enabled &&
                               (bracketSel() || driveRailRow(&context, 1, tSel_).enabled);
        const bool applied = available && (needStock ? stockItem(m, "drive") : m.setSetting(SET_DRIVE, kDriveOrder[dSel_]));
        if (applied) modal_ = MOD_NONE;
        else driveError_ = true;
    }

    // Quick bar input while open: LEFT/RIGHT move between slots (LEFT at the first slot closes),
    // the wheel (rotation or UP/DOWN) changes the selected value inline, OK/MENU/Fn close.
    // OK on the Fn cell opens the full panel.
    void quickBarAction(Action a, App &app, CameraModel &m) {
        if (a == ACT_CONFIRM) {
            const int setting = kQbSlots[qbSel_].id;
            if (setting == QB_FN) { openFn(app); return; }
            if (setting == SET_FOCUS_AREA) {
                qbOpen_ = false;
                openFnPicker(m, menuItemIndex("focus-area"));
                return;
            }
        }
        switch (a) {
            case ACT_NAV_RIGHT: qbSel_ = (qbSel_ + 1) % kQbCount; break;
            case ACT_NAV_LEFT:  if (qbSel_ > 0) qbSel_--; else qbOpen_ = false; break;
            case ACT_DIAL_MAIN_CW: case ACT_DIAL_SUB_CW: case ACT_NAV_UP:   qbAdjust(m, +1); break;
            case ACT_DIAL_MAIN_CCW: case ACT_DIAL_SUB_CCW: case ACT_NAV_DOWN: qbAdjust(m, -1); break;
            case ACT_CONFIRM: case ACT_MENU: case ACT_FN: qbOpen_ = false; break;
            default: break;
        }
    }

    void openFn(App &app) {
        app.ignoreOpeningButtonRepeats();
        qbOpen_ = false;
        closeFnPicker();
        fnOpen_ = true;
        fnStamp_ = -1;
    }

    void closeFnPicker() {
        fnItem_ = fnOption_ = -1;
        fnPending_.option = -1;
        fnError_ = fnApplyUnconfirmed_ = false;
    }

    static bool fnDisabled(int avail) { return avail == AV_GREYED || avail == AV_HIDDEN; }

    static int fnOptionCount(const MenuItem &row) {
        if (row.group == 187) return std::min(4, static_cast<int>(row.nOpts));
        return row.nOpts + (row.group == 23 ? 1 : 0);
    }

    static bool fnNeedsDetails(const MenuItem &row, int option) {
        if (option == row.nOpts) return true;
        const int value = row.opts[option].eng;
        return (row.group == 23 && value >= 11) || (row.group == 187 && value >= 3 && value <= 5);
    }

    static bool fnCheckedGroup(const MenuItem &row) { return row.group == 7 || row.group == 187; }

    static bool fnGroupDisabled(const MenuItem &row, int avail) {
        return fnDisabled(avail) || (fnCheckedGroup(row) && avail != AV_OK);
    }

    static bool fnGroupDisabled(CameraModel &m, int item) {
        return fnGroupDisabled(kMenuItems[item], m.itemAvail(item, -1));
    }

    static int fnOptionAvail(CameraModel &m, int item, int option) {
        const MenuItem &row = kMenuItems[item];
        if (option < 0 || option >= fnOptionCount(row)) return AV_HIDDEN;
        if (option == row.nOpts) return AV_OK;
        if (row.group == 187 && fnNeedsDetails(row, option)) {
            // The native editor handles the size variants. Unknown means it
            // owns the inhibition check; known hidden and grey variants do not.
            bool visible = false;
            for (int i = option; i < row.nOpts && i < 6; ++i) {
                const int avail = m.itemAvail(item, i);
                if (avail == AV_OK || avail == AV_UNKNOWN) return AV_OK;
                visible |= avail == AV_GREYED;
            }
            return visible ? AV_GREYED : AV_HIDDEN;
        }
        const int avail = m.itemAvail(item, option);
        if (avail != AV_UNKNOWN) return avail;
        if (fnNeedsDetails(row, option)) return AV_OK;
        return fnCheckedGroup(row) ? AV_GREYED : AV_UNKNOWN;
    }

    struct FnRailState {
        enum { CAPACITY = 64, UNQUERIED = -2 };
        FnRailState() : item(-1), generation(0), current(-1), group(AV_UNKNOWN), reads(0) {}
        int item, generation, current, group;
        unsigned reads;
        signed char options[CAPACITY];
    };

    void refreshFnRail(CameraModel &m, int item) {
        const int generation = m.menuPrepGen();
        const unsigned reads = m.refreshCount();
        if (fnRailState_.item == item && fnRailState_.generation == generation && fnRailState_.reads == reads) return;
        fnRailState_.item = item;
        fnRailState_.generation = generation;
        fnRailState_.reads = reads;
        fnRailState_.group = m.itemAvail(item, -1);
        fnRailState_.current = m.readOption(item);
        for (int i = 0; i < FnRailState::CAPACITY; ++i)
            fnRailState_.options[i] = FnRailState::UNQUERIED;
    }

    int railOptionAvail(CameraModel &m, int item, int option) {
        if (option < 0 || option >= FnRailState::CAPACITY) return fnOptionAvail(m, item, option);
        signed char &avail = fnRailState_.options[option];
        if (avail == FnRailState::UNQUERIED) avail = fnOptionAvail(m, item, option);
        return avail;
    }

    static int nextFnOption(CameraModel &m, int item, int previous, int step, bool inlineChange) {
        const MenuItem &row = kMenuItems[item];
        const int count = fnOptionCount(row);
        int option = previous;
        for (int i = 0; i < count; ++i) {
            option = (option + step + count) % count;
            const int avail = fnOptionAvail(m, item, option);
            if (avail == AV_HIDDEN || (inlineChange && (fnDisabled(avail) || fnNeedsDetails(row, option)))) continue;
            return option;
        }
        return -1;
    }

    void openFnPicker(CameraModel &m, int item) {
        if (item < 0) return;
        fnItem_ = item;
        fnApplyUnconfirmed_ = false;
        fnRailState_.item = -1;
        refreshFnRail(m, item);
        fnError_ = fnGroupDisabled(kMenuItems[item], fnRailState_.group);
        fnOption_ = -1;
        fnColumn_ = 0;
        if (fnError_) return;
        const MenuItem &row = kMenuItems[item];
        const int live = fnRailState_.current;
        const int current = row.group == 187 && live > 3 ? 3 : live;
        if (current >= 0 && current < fnOptionCount(row) && railOptionAvail(m, item, current) != AV_HIDDEN) {
            fnOption_ = current;
        } else {
            for (int i = 0; i < fnOptionCount(row); ++i) {
                if (railOptionAvail(m, item, i) == AV_HIDDEN) continue;
                fnOption_ = i;
                break;
            }
        }
        fnError_ = fnOption_ < 0;
    }

    void fnPickerAction(Action a, App &app, CameraModel &m) {
        if (a == ACT_FN || a == ACT_MENU || a == ACT_BACK) {
            closeFnPicker();
            if (a == ACT_FN) fnOpen_ = false;
            return;
        }
        if (fnPending_.option >= 0) return;
        if (a == ACT_CONFIRM) {
            commitFnOption(app, m);
            return;
        }
        FnRailContext context = { this, &m, 0, {}, 0 };
        LeftRail rail = makeFnRail(context);
        const MenuItem &row = kMenuItems[fnItem_];
        const LeftRailResult result = handleLeftRail(a, rail, LEFT_RAIL_STEP_HORIZONTAL);
        if (result == LEFT_RAIL_MOVED) {
            if (row.group == 7) {
                const int family = rail.columns[0].selected;
                const int oldFamily = fnDriveFamily(fnOption_);
                if (family != oldFamily) {
                    fnOption_ = initialDriveOption(m, family, context.current);
                } else fnOption_ = fnDriveOption(family, rail.columns[1].selected);
                fnColumn_ = rail.activeColumn;
            } else fnOption_ = rail.columns[0].selected;
            fnError_ = fnApplyUnconfirmed_ = false;
            return;
        }
        if (result == LEFT_RAIL_UNAVAILABLE) {
            fnError_ = true;
            fnApplyUnconfirmed_ = false;
        }
    }

    void commitFnOption(App &app, CameraModel &m) {
        fnApplyUnconfirmed_ = false;
        fnRailState_.item = -1;
        if (fnOption_ < 0) { fnError_ = true; return; }
        const MenuItem &row = kMenuItems[fnItem_];
        // A displayed snapshot is useful for navigation, but never authorizes a write.
        fnError_ = fnGroupDisabled(m, fnItem_) || fnDisabled(fnOptionAvail(m, fnItem_, fnOption_));
        if (fnError_) return;
        if (fnNeedsDetails(row, fnOption_)) {
            if (stockItem(m, row.key)) {
                fnOpen_ = false;
                closeFnPicker();
            } else fnError_ = true;
            return;
        }
        const int applied = m.applySetting(fnItem_, fnOption_);
        if (applied == APPLY_PENDING) {
            const long now = app.nowMs();
            fnPending_.option = fnOption_;
            fnPending_.generation = m.menuPrepGen();
            fnPending_.nextRead = now + 200;
            fnPending_.deadline = now + 2500;
            return;
        }
        fnError_ = applied != APPLY_OK;
        fnApplyUnconfirmed_ = row.group != 187 && applied == APPLY_REJECTED;
        if (!fnError_) {
            fnStamp_ = -1;
            closeFnPicker();
        }
    }

    struct FnPendingReadback {
        FnPendingReadback() : option(-1), generation(0), nextRead(0), deadline(0) {}
        int option, generation;
        long nextRead, deadline;
    };

    void update(App &app) {
        if (fnPending_.option < 0) return;
        CameraModel &m = app.model();
        const long now = app.nowMs();
        if (!m.online() || app.stockScreenOpen() || m.menuPrepGen() != fnPending_.generation ||
            now >= fnPending_.deadline) {
            fnPending_.option = -1;
            fnError_ = fnApplyUnconfirmed_ = true;
            return;
        }
        if (now < fnPending_.nextRead) return;
        fnPending_.nextRead = now + 250;
        if (m.readOption(fnItem_) != fnPending_.option) return;
        fnStamp_ = -1;
        closeFnPicker();
        if (pickerFromMenu_) app.popScreen();
    }

    void fnAdjust(CameraModel &m, int item, int step) {
        fnError_ = item < 0 || fnGroupDisabled(m, item);
        if (fnError_) return;
        if (fnSel_ == 0) {
            const int selection = indexOf(kModeOrder, kModeOrderN, currentPick(m.state()));
            if (!m.state().capturing)
                fnError_ = !m.setSetting(SET_EXPOSURE_MODE, kModeOrder[(selection + step + kModeOrderN) % kModeOrderN]);
        } else if (kMenuItems[item].group != 25) {
            const int current = m.readOption(item);
            // Start at the end when stepping backwards from an unknown value.
            const int next = nextFnOption(m, item, current < 0 && step < 0 ? 0 : current, step, true);
            if (next >= 0 && next != current) {
                const int applied = m.applySetting(item, next);
                fnError_ = applied != APPLY_OK && applied != APPLY_PENDING;
            }
        }
        fnStamp_ = -1;
    }

    void fnAction(Action a, CameraModel &m) {
        const int item = menuItemIndex(kFnCells[fnSel_].key);
        fnError_ = false;
        switch (a) {
            case ACT_MENU: case ACT_BACK: case ACT_FN: fnOpen_ = false; break;
            case ACT_NAV_RIGHT: fnSel_ = (fnSel_ + 1) % FN_COUNT; break;
            case ACT_NAV_LEFT: fnSel_ = (fnSel_ + FN_COUNT - 1) % FN_COUNT; break;
            case ACT_NAV_DOWN: case ACT_NAV_UP: fnSel_ = (fnSel_ + FN_COLS) % FN_COUNT; break;
            case ACT_DIAL_MAIN_CW: case ACT_DIAL_SUB_CW: fnAdjust(m, item, 1); break;
            case ACT_DIAL_MAIN_CCW: case ACT_DIAL_SUB_CCW: fnAdjust(m, item, -1); break;
            case ACT_CONFIRM:
                if (item < 0) fnError_ = true;
                else if (fnSel_ == 0) {
                    fnError_ = fnDisabled(m.itemAvail(item, -1));
                    if (!fnError_) openModal(MOD_MODE, m);
                } else if (kMenuItems[item].group == 25) {
                    fnError_ = m.itemAvail(item, -1) != AV_OK || !stockItem(m, kMenuItems[item].key);
                    if (!fnError_) fnStamp_ = -1;
                } else openFnPicker(m, item);
                break;
            default: break;
        }
    }

    static const char *fnOptionLabel(const MenuItem &row, int index) {
        if (index == row.nOpts) return "세부 설정 열기";
        if (row.group == 7) {
            switch (row.opts[index].eng) {
                case 5: return "셀프타이머 10초";
                case 6: return "셀프타이머 2초";
                case 7: return "연속 셀프타이머 3장";
                case 8: return "연속 셀프타이머 5장";
                case 13: return "연속 브래킷 0.3 EV";
                case 17: return "연속 브래킷 0.7 EV";
                case 19: return "연속 브래킷 1.0 EV";
                case 20: return "연속 브래킷 2.0 EV";
                case 21: return "연속 브래킷 3.0 EV";
                case 23: return "단일 브래킷 0.3 EV";
                case 27: return "단일 브래킷 0.7 EV";
                case 29: return "단일 브래킷 1.0 EV";
                case 30: return "단일 브래킷 2.0 EV";
                case 31: return "단일 브래킷 3.0 EV";
                case 32: return "WB 브래킷 Lo";
                case 33: return "WB 브래킷 Hi";
                case 34: return "DRO 브래킷 Lo";
                case 35: return "DRO 브래킷 Hi";
                default: break;
            }
        }
        return row.opts[index].label;
    }

    template <size_t N>
    static const char *fnFallbackAt(const char *const (&labels)[N], int option) {
        return option >= 0 && static_cast<size_t>(option) < N ? labels[option] : "-";
    }

    static const char *fnEnglishValue(const MenuItem &row, int option) {
        const int raw = row.opts[option].eng;
        switch (row.group) {
            case 7: {
                static const char *const values[] = {
                    "Single", "Continuous", "Speed priority", "Self-timer 10 s", "Self-timer 2 s",
                    "Timer 3 shots", "Timer 5 shots", "Cont. bracket 0.3 EV", "Cont. bracket 0.7 EV",
                    "Cont. bracket 1 EV", "Cont. bracket 2 EV", "Cont. bracket 3 EV",
                    "Single bracket 0.3 EV", "Single bracket 0.7 EV", "Single bracket 1 EV",
                    "Single bracket 2 EV", "Single bracket 3 EV", "WB bracket Lo", "WB bracket Hi",
                    "DRO bracket Lo", "DRO bracket Hi"
                };
                return fnFallbackAt(values, option);
            }
            case 8: {
                static const char *const values[] = { "Off", "Auto", "Fill", "Slow sync", "Rear sync" };
                return fnFallbackAt(values, option);
            }
            case 13: {
                static const char *const values[] = { "AF-S", "AF-C", "DMF", "MF" };
                return fnFallbackAt(values, option);
            }
            case 21: return raw == 34 ? "Multi Frame NR" : row.opts[option].label;
            case 22: {
                static const char *const values[] = { "Multi", "Center", "Spot" };
                return fnFallbackAt(values, option);
            }
            case 23: {
                static const char *const values[] = {
                    "Auto", "Daylight", "Shade", "Cloudy", "Incandescent", "Warm white",
                    "Cool white", "Day white", "Fluor. daylight", "Flash", "Underwater",
                    "Color temp/filter", "Custom"
                };
                return fnFallbackAt(values, option);
            }
            case 25: {
                static const char *const values[] = { "Standard", "Vivid", "Portrait", "Landscape", "Sunset", "B/W", "Sepia" };
                return fnFallbackAt(values, option);
            }
            case 187: {
                static const char *const values[] = { "Wide", "Zone", "Center", "Flexible S", "Flexible M", "Flexible L" };
                return fnFallbackAt(values, option);
            }
            default: return row.opts[option].label;
        }
    }

    static void fnValueText(const MenuItem &row, int option, bool fonts, bool compact, char *value, int size) {
        if (option < 0 || option >= row.nOpts) {
            snprintf(value, size, "-");
            return;
        }
        const int raw = row.opts[option].eng;
        if (row.group == 24 && (compact || !fonts)) {
            if (raw == 0) snprintf(value, size, "%s", fonts ? "끔" : "Off");
            else if (raw == 1 || raw == 7) snprintf(value, size, "%s Auto", raw == 1 ? "DRO" : "HDR");
            else if (raw < 7) snprintf(value, size, "DRO Lv%d", raw - 1);
            else snprintf(value, size, "HDR %d EV", raw - 7);
        } else if (row.group == 8 && compact && fonts) {
            static const char *const values[] = { "끔", "자동", "필", "저속", "후막" };
            snprintf(value, size, "%s", fnFallbackAt(values, option));
        } else if (row.group == 21 && compact && (raw == 1 || raw == 34)) {
            snprintf(value, size, "%s", raw == 1 ? "AUTO" : fonts ? "다중 NR" : "MFNR");
        } else if (row.group == 13 && compact) {
            snprintf(value, size, "%s", fnEnglishValue(row, option));
        } else if (row.group == 25) {
            snprintf(value, size, "%s", fonts ? row.opts[option].label : fnEnglishValue(row, option));
        } else if (row.group == 7 && compact && raw >= 0 && raw <= 4) {
            const char *label = raw == 0 ? (fonts ? "단일" : "Single") :
                                raw == 1 ? (fonts ? "연속" : "Cont.") : (fonts ? "속도우선" : "Speed");
            snprintf(value, size, "%s", label);
        } else {
            snprintf(value, size, "%s", fonts ? fnOptionLabel(row, option) : fnEnglishValue(row, option));
        }
    }

    static const char *fnModeText(const CameraState &state, bool fonts) {
        const int mode = currentPick(state);
        if (const char *letter = modeLetter(mode)) return letter;
        if (fonts) {
            if (const char *label = modeLabelKo(mode)) return label;
        }
        switch (mode) {
            case MODE_PICK_MOVIE_P: return "Movie P";
            case MODE_PICK_MOVIE_A: return "Movie A";
            case MODE_PICK_MOVIE_S: return "Movie S";
            case MODE_PICK_MOVIE_M: return "Movie M";
            case MODE_PICK_PANORAMA: return "Panorama";
            case 0: return "Auto";
            case 24: return "Anti blur";
            case 23: return "Twilight";
            case 2: return "Portrait";
            case 3: return "Landscape";
            case 12: return "Sports";
            case 31: return "Macro";
            case 5: return "Night port.";
            case 4: return "Night";
            case 9: return "Sunset";
            default: return "-";
        }
    }

    static void fnLiveText(const CameraState &s, const MenuItem &row, int option,
                           bool fonts, bool compact, char *value, int size) {
        if (row.group == 193) snprintf(value, size, "%s", fnModeText(s, fonts));
        else if (row.group == 23 && option >= 0 && option < row.nOpts &&
                 row.opts[option].eng == 11 && s.whiteBalanceKelvin > 0)
            snprintf(value, size, "%d K", s.whiteBalanceKelvin);
        else fnValueText(row, option, fonts, compact, value, size);
    }

    void readFnValues(CameraModel &m) {
        if (fnStamp_ == m.state().stampMs) return;
        fnStamp_ = m.state().stampMs;
        for (int i = 0; i < FN_COUNT; ++i) {
            const int item = menuItemIndex(kFnCells[i].key);
            fnAvail_[i] = item < 0 ? AV_HIDDEN : m.itemAvail(item, -1);
            fnValues_[i] = i == 0 || item < 0 ? -1 : m.readOption(item);
        }
    }

    static int fnIcon(const MenuItem &row, int option, const CameraState &s) {
        if (row.group == 193) return modeIcon(currentPick(s));
        if (option < 0 || option >= row.nOpts) return -1;
        const int raw = row.opts[option].eng;
        switch (row.group) {
            case 7:
                switch (raw) {
                    case 0: return driveIcon(0, 0);
                    case 1: return driveIcon(1, 0);
                    case 4: return driveIcon(3, 0);
                    case 5: return driveIcon(0, 10);
                    case 6: return driveIcon(0, 2);
                    case 13: return driveIcon(2, 0);
                    default: return -1;
                }
            case 13: return raw == 0 ? focusIcon(0, 1) : raw == 2 ? focusIcon(0, 2) : focusIcon(raw == 4 ? 10 : 6, 0);
            case 20: return ICON_S_16_DD_PARTS_OSD_ICON_EV;
            case 21: return ICON_S_16_DD_PARTS_OSD_ICON_ISO;
            default: return -1;
        }
    }

    void drawFnGrid(Canvas &c, const Gfx &g, CameraModel &m) {
        readFnValues(m);
        const CameraState &s = m.state();
        const Color panel = rgb(19, 25, 31), tile = rgb(35, 43, 52), selected = rgb(61, 51, 36);
        const Color accent = rgb(255, 188, 74), dim = rgb(140, 147, 155);
        const int x = 12, y = 281, width = PANEL_W - 2 * x;
        const int pad = 8, gap = 3, rowHeight = 56;
        const int cellWidth = (width - 2 * pad - (FN_COLS - 1) * gap) / FN_COLS;
        const bool fonts = g.hasFonts();
        const int captionFont = fonts ? GF_UI_12 : GF_OSD_15;
        c.fillRect(x, y, width, 188, panel);
        c.rectOutline(x, y, width, 188, rgb(74, 87, 98));
        const FnCell &cell = kFnCells[fnSel_];
        const int entryIndex = menuItemIndex(cell.key);
        const MenuItem *entry = entryIndex >= 0 ? &kMenuItems[entryIndex] : 0;
        const char *name = fonts ? (entry ? entry->label : cell.label) : cell.fallback;
        g.text(c, GF_UI_24, x + pad + 5, y + 29, name, accent, false);
        char value[80], fitted[80];
        if (entry) fnLiveText(s, *entry, fnValues_[fnSel_], fonts, false, value, sizeof value);
        else snprintf(value, sizeof value, "-");
        if (entry && entry->group == 25 && s.styleContrast >= -3 && s.styleContrast <= 3 &&
            s.styleSharpness >= -3 && s.styleSharpness <= 3) {
            const size_t length = strlen(value);
            const bool saturation = s.styleRaw >= 0 && s.styleRaw <= 12 && s.styleRaw != 6;
            if (saturation && s.styleSaturation >= -3 && s.styleSaturation <= 3)
                snprintf(value + length, sizeof value - length, "   %+d / %+d / %+d",
                         s.styleContrast, s.styleSaturation, s.styleSharpness);
            else snprintf(value + length, sizeof value - length, "   %+d / - / %+d", s.styleContrast, s.styleSharpness);
        }
        const int valueX = x + pad + 20 + g.textWidth(GF_UI_24, name);
        fitPx(g, GF_UI_19, value, x + width - pad - valueX, fitted, sizeof fitted);
        g.text(c, GF_UI_19, valueX, y + 28, fitted, fnDisabled(fnAvail_[fnSel_]) ? dim : kWhite, false);

        for (int i = 0; i < FN_COUNT; ++i) {
            const int cx = x + pad + (i % FN_COLS) * (cellWidth + gap);
            const int cy = y + 40 + (i / FN_COLS) * (rowHeight + gap);
            const bool active = i == fnSel_;
            const bool disabled = fnDisabled(fnAvail_[i]);
            const int rowIndex = menuItemIndex(kFnCells[i].key);
            const MenuItem *row = rowIndex >= 0 ? &kMenuItems[rowIndex] : 0;
            c.fillRect(cx, cy, cellWidth, rowHeight, active ? selected : tile);
            if (active) c.rectOutline(cx, cy, cellWidth, rowHeight, accent);
            const char *label = fonts ? kFnCells[i].label : kFnCells[i].fallback;
            fitPx(g, captionFont, label, cellWidth - 10, fitted, sizeof fitted);
            g.text(c, captionFont, cx + 5, cy + 17, fitted, disabled ? dim : active ? accent : kWhite, false);
            if (row) fnLiveText(s, *row, fnValues_[i], fonts, true, value, sizeof value);
            else snprintf(value, sizeof value, "-");

            int valueOffset = 5;
            const int icon = row ? fnIcon(*row, fnValues_[i], s) : -1;
            int iw = 0, ih = 0;
            if (g.iconSize(icon, &iw, &ih)) {
                const int iconHeight = 22;
                const int iconWidth = iw * iconHeight / ih;
                g.iconScaled(c, icon, cx + valueOffset, cy + 24, iconHeight, ih, 0, 0, disabled ? 112 : 255);
                if (row->group == 193 || row->group == 13) continue;
                valueOffset += iconWidth + 4;
            }
            fitPx(g, GF_UI_19, value, cellWidth - valueOffset - 5, fitted, sizeof fitted);
            g.text(c, GF_UI_19, cx + valueOffset, cy + 45, fitted, disabled ? dim : kWhite, false);
        }
        const char *hint = fonts ? "방향 이동   휠 변경   OK 설정   MENU 닫기" : "Arrows Move   Wheel Adjust   OK Options   MENU Close";
        if (fnError_ || fnDisabled(fnAvail_[fnSel_]))
            hint = fonts ? "현재 설정에서는 변경할 수 없습니다" : "Unavailable in this mode";
        else if (entry && entry->group == 25)
            hint = fonts ? "방향 이동   OK 세부 설정   MENU 닫기" : "Arrows Move   OK Style Details   MENU Close";
        g.text(c, GF_UI_19, x + pad + 5, y + 175, hint, fnError_ ? accent : dim, false);
    }

    int initialDriveOption(CameraModel &m, int family, int live) {
        if (live >= 0 && fnDriveFamily(live) == family && railOptionAvail(m, fnItem_, live) == AV_OK) return live;
        int visible = fnDriveOption(family, 0);
        for (int i = 0; i < kFnDriveFamilies[family].count; ++i) {
            const int option = fnDriveOption(family, i);
            const int avail = railOptionAvail(m, fnItem_, option);
            if (avail == AV_OK) return option;
            if (avail != AV_HIDDEN) visible = option;
        }
        return visible;
    }

    struct FnRailContext {
        ShootingScreen *screen;
        CameraModel *model;
        const Gfx *gfx;
        mutable char label[96];
        int current;
    };

    static LeftRailRow fnRailRow(const void *data, int column, int index) {
        const FnRailContext &ctx = *static_cast<const FnRailContext *>(data);
        ShootingScreen &screen = *ctx.screen;
        const int item = screen.fnItem_;
        const MenuItem &row = kMenuItems[item];
        const bool fonts = ctx.gfx && ctx.gfx->hasFonts();
        if (row.group == 7 && column == 0) {
            const FnDriveFamily &family = kFnDriveFamilies[index];
            bool enabled = false, visible = false;
            for (int i = 0; i < family.count; ++i) {
                const int avail = screen.railOptionAvail(*ctx.model, item, family.first + i);
                enabled |= avail == AV_OK;
                visible |= avail != AV_HIDDEN;
            }
            const bool current = ctx.current >= 0 && fnDriveFamily(ctx.current) == index;
            const bool selected = screen.fnOption_ >= 0 && fnDriveFamily(screen.fnOption_) == index;
            const int iconOption = selected ? screen.fnOption_ : current ? ctx.current : family.first;
            LeftRailRow result = { fonts ? family.label : family.fallback,
                                   fnIcon(row, iconOption, ctx.model->state()), enabled, current, visible, false };
            return result;
        }

        int opt = index;
        if (row.group == 7) {
            opt = fnDriveOption(fnDriveFamily(screen.fnOption_), index);
            static const char *const variants[] = {
                "Single", "Continuous", "Speed Priority", "10 s", "2 s", "3 shots", "5 shots",
                "0.3 EV", "0.7 EV", "1.0 EV", "2.0 EV", "3.0 EV",
                "0.3 EV", "0.7 EV", "1.0 EV", "2.0 EV", "3.0 EV", "Lo", "Hi", "Lo", "Hi"
            };
            static const char *const variantsKo[] = {
                "단일 촬영", "연속 촬영", "속도우선 연속", "10초", "2초", "3장", "5장",
                "0.3 EV", "0.7 EV", "1.0 EV", "2.0 EV", "3.0 EV",
                "0.3 EV", "0.7 EV", "1.0 EV", "2.0 EV", "3.0 EV", "낮음", "높음", "낮음", "높음"
            };
            snprintf(ctx.label, sizeof ctx.label, "%s",
                     fonts ? fnFallbackAt(variantsKo, opt) : fnFallbackAt(variants, opt));
        } else if (index == row.nOpts) {
            snprintf(ctx.label, sizeof ctx.label, "%s", fonts ? "세부 설정 열기" : "Open details");
        } else if (row.group == 187 && index == 3) {
            snprintf(ctx.label, sizeof ctx.label, "%s", fonts ? "플렉스블 스팟  >" : "Flexible Spot  >");
        } else fnValueText(row, opt, fonts, false, ctx.label, sizeof ctx.label);
        const int avail = screen.railOptionAvail(*ctx.model, item, opt);
        const int current = row.group == 187 && ctx.current > 3 ? 3 : ctx.current;
        LeftRailRow result = { ctx.label, row.group == 7 ? -1 : fnIcon(row, opt, ctx.model->state()),
                               !fnDisabled(avail), current == opt, avail != AV_HIDDEN, false };
        return result;
    }

    LeftRail makeFnRail(FnRailContext &ctx) {
        const MenuItem &row = kMenuItems[fnItem_];
        const bool fonts = ctx.gfx && ctx.gfx->hasFonts();
        refreshFnRail(*ctx.model, fnItem_);
        const bool enabled = !fnGroupDisabled(row, fnRailState_.group) && fnOption_ >= 0;
        ctx.current = fnRailState_.current;
        LeftRail rail = LeftRail();
        rail.title = row.label;
        if (!fonts) {
            for (int i = 0; i < FN_COUNT; ++i)
                if (!strcmp(kFnCells[i].key, row.key)) { rail.title = kFnCells[i].fallback; break; }
            if (row.group == 20) rail.title = "Exposure Compensation";
            if (row.group == 187) rail.title = "Focus Area";
        }
        const bool details = fnOption_ >= 0 && fnNeedsDetails(row, fnOption_);
        rail.footer = details ? (fonts ? "OK 세부 설정   MENU 뒤로" : "OK Details   MENU Back")
                              : (fonts ? "휠 선택   OK 적용   MENU 뒤로" : "Wheel   OK Apply   MENU Back");
        if (fnPending_.option >= 0)
            rail.status = fonts ? "설정 확인 중" : "Checking setting";
        else if (fnApplyUnconfirmed_)
            rail.status = fonts ? "설정 결과 확인 실패" : "Setting could not be confirmed";
        else if (fnError_)
            rail.status = fonts ? "현재 설정에서는 변경할 수 없습니다" : "Unavailable in this mode";
        rail.rowAt = fnRailRow;
        rail.context = &ctx;
        rail.columnCount = row.group == 7 ? 2 : 1;
        rail.activeColumn = rail.columnCount == 2 ? fnColumn_ : 0;
        if (rail.columnCount == 2) {
            rail.footer = fonts ? "좌우 열 이동   휠 선택   OK 적용   MENU 뒤로"
                                : "Left/Right Column   Wheel   OK Apply   MENU Back";
            const int family = fnDriveFamily(fnOption_);
            const int count = std::max(0, std::min(kFnDriveFamilies[family].count,
                                                   row.nOpts - kFnDriveFamilies[family].first));
            LeftRailColumn modes = { fonts ? "촬영 방식" : "Drive Mode", 188, kFnDriveFamilyCount, family, enabled };
            LeftRailColumn variants = { fonts ? "옵션" : "Options", 206, count,
                                        fnDriveVariant(family, fnOption_), enabled && count > 1 };
            rail.columns[0] = modes;
            rail.columns[1] = variants;
        } else {
            LeftRailColumn choices = { 0, 0, fnOptionCount(row), fnOption_, enabled };
            rail.columns[0] = choices;
        }
        return rail;
    }

    void drawFnPicker(Canvas &c, const Gfx &g, CameraModel &m) {
        FnRailContext context = { this, &m, &g, {}, 0 };
        const LeftRail rail = makeFnRail(context);
        drawLeftRail(c, g, rail);
    }

    void qbAdjust(CameraModel &m, int dir) {
        const QbSlot &sl = kQbSlots[qbSel_];
        const SettingDef *d = catalogDef(sl.id);
        if (!d) return;
        int cur = 0; bool has = m.state().get(sl.id, &cur);
        int nxt = qbCycle(d, cur, dir);
        if (nxt != cur || !has) m.setSetting(sl.id, nxt);   // set + re-read; SDCom = RAM-only
    }

    void draw(Canvas &c, App &app) {
        const Gfx &g = app.gfx();
        const CameraState &s = app.model().state();
        long now = app.nowMs();
        if (fnItem_ >= 0 && app.stockScreenOpen()) return;
        takeModeGrid(app);
        if (target_ != T_MAIN && now - lastUse_ > kTargetTimeoutMs) target_ = T_MAIN;
        c.clear(rgba(0, 0, 0, 0));                  // live view shows through

        if (!app.model().online()) {                // not connected / no snapshot yet
            static long lastRcLog = -100000;        // diag (issue 3): confirm if this branch is live
            if (now - lastRcLog > 2000) { logf("osd: READING CAMERA branch (online=0 conn=%d)", app.cameraConnected() ? 1 : 0); lastRcLog = now; }
            g.text(c, GF_OSD_16, 20, 40, app.cameraConnected() ? "READING CAMERA..." : "CAMERA NOT CONNECTED", rgb(255, 160, 80));
            return;
        }
        const bool still32 = s.aspectRaw == 0 && s.modeMark != MODE_MARK_MOVIE && s.modeMark != MODE_MARK_PANORAMA;
        drawGrid(c, s.monitorGrid, still32 ? 50 : 0, still32 ? 540 : c.width());
        if (s.spotArea) drawSpotArea(c);
        if (s.sweepPermille >= 0) {
            drawSweep(c, g, s);
            drawCardSession(c, g, s);
            drawOffRefused(c, g, s);
            return;
        }
        drawFlash(c, app.model(), now);
        if (!(displayMask(s) & (1u << disp_))) cycleDisplay(s);
        const bool leftPicker = fnItem_ >= 0 || modal_ == MOD_DRIVE;
        if (!leftPicker && (disp_ == DISP_GRAPHIC || disp_ == DISP_ALL_INFO)) drawTop(c, g, s, now);
        if (!leftPicker && (disp_ != DISP_NO_INFO || s.monitorDisplayMask)) drawBottom(c, g, s, app);
        if (!leftPicker) drawZoom(c, g, s, now);
        if (!leftPicker && disp_ == DISP_GRAPHIC) {
            if (s.monitorDisplayMask && s.modeMark != MODE_MARK_PANORAMA) drawExposureScales(c, g, s);
            drawBars(c, g, s, now);
            if (s.exposureGuide && now < exposureGuideUntil_ && !qbOpen_ && !fnOpen_ && fnItem_ < 0 && modal_ == MOD_NONE &&
                shootKeymap().func(SK_CENTER) == SF_MODE_PICKER)
                g.text(c, GF_UI_24, 345, 262, "촬영 모드 전환", kWhite);
        }
        if (s.modeMark == MODE_MARK_PANORAMA && s.panoDir >= 0) drawPanoramaGuide(c, g, s);
        if (!leftPicker && disp_ == DISP_ALL_INFO) drawDisplayDetails(c, g, s, app, now);
        if (!leftPicker && disp_ == DISP_HISTOGRAM) drawHistogram(c, app, now);
        else histogramVisible_ = false;
        if (s.smile.sensitivity >= 0) drawSmile(c, s.smile);
        drawCautions(c, g, s, now);
        if (s.dialGuide && !s.capturing && !qbOpen_ && !fnOpen_ && fnItem_ < 0 && modal_ == MOD_NONE) drawDialGuide(c, g, s, app.model());
        drawFocusFrame(c, s);
        int cd = app.model().countdownSec();
        if (cd > 0) drawCountdown(c, g, cd);
        drawCardSession(c, g, s);
        drawStartNotice(c, g, s, app, now);
        if (fnItem_ >= 0) drawFnPicker(c, g, app.model());
        else if (fnOpen_ && modal_ == MOD_NONE) drawFnGrid(c, g, app.model());
        if (qbOpen_) drawQuickBar(c, g, s);         // overlay: live view + OSD stay underneath
        if (modal_ != MOD_NONE) drawModal(c, g, app.model());
        drawOffRefused(c, g, s);
    }

private:
    static void gridPixel(Canvas &c, int x, int y, u8 gray = 17, u8 alpha = 136) {
        u8 *p = c.pixels() + (y * c.width() + x) * 4;
        p[0] = p[1] = p[2] = gray;
        p[3] = alpha;
    }

    static void drawGridDiagonals(Canvas &c, int x0, int width) {
        const int subpixel = 16;
        const int lastY = c.height() - 1;
        for (int y = 0; y <= lastY; ++y) {
            const int center = y * width * subpixel / lastY;
            const int near = center / subpixel;
            for (int x = near - 2; x <= near + 3; ++x) {
                if (x < 0 || x >= width) continue;
                const int delta = x * subpixel - center;
                const int distance = delta < 0 ? -delta : delta;
                // Fit the stock black stroke's tapered footprint in RGBA4444 alpha levels.
                const int coverage = (38 - distance) * 3 / subpixel;
                if (coverage <= 0) continue;
                const u8 alpha = (coverage > 5 ? 5 : coverage) * 17;
                gridPixel(c, x0 + x, y, 0, alpha);
                gridPixel(c, x0 + width - 1 - x, y, 0, alpha);
            }
        }
    }

    // x0, width: the picture area. Stock fits the grid to 3:2 stills (x = 50..589), measured.
    static void drawGrid(Canvas &c, MonitorGrid mode, int x0, int width) {
        if (mode == GRID_OFF) return;
        const int height = c.height();
        // The canvas has just been cleared. Write straight RGBA so the panel compositor
        // blends the guide over live view after RGBA4444 conversion.
        if (mode == GRID_DIAGONAL_SQUARE) drawGridDiagonals(c, x0, width);
        const int rows = mode == GRID_THIRDS ? 3 : 4;
        // The stock diagonal guide divides the picture into four rows and four columns.
        const int columns = mode == GRID_SQUARE ? 6 : rows;
        for (int col = 1; col < columns; ++col) {
            const int x = x0 + col * width / columns;
            for (int y = 0; y < height; ++y) {
                gridPixel(c, x - 1, y);
                gridPixel(c, x, y);
            }
        }
        for (int row = 1; row < rows; ++row) {
            const int y = row * height / rows;
            for (int x = x0; x < x0 + width; ++x) {
                gridPixel(c, x, y - 1);
                gridPixel(c, x, y);
            }
        }
    }

    // The spot metering circle of the stock view (ACT_IconSpotMeteringArea): x 296..343, y 209..270, measured.
    static void drawSpotArea(Canvas &c) {
        int lastY = -1;
        for (int x = 0; x < 24; ++x) {                             // one quadrant from the centre outward
            const int y = int(30.5 * sqrt(1 - (x + 0.5) * (x + 0.5) / (23.75 * 23.75)) + 0.5);
            for (int v = lastY > y ? lastY - 1 : y; v >= y; --v) {
                gridPixel(c, 320 + x, 239 - v); gridPixel(c, 319 - x, 239 - v);
                gridPixel(c, 320 + x, 240 + v); gridPixel(c, 319 - x, 240 + v);
            }
            lastY = y;
        }
        for (int v = 0; v < lastY; ++v) {
            gridPixel(c, 343, 239 - v); gridPixel(c, 296, 239 - v); gridPixel(c, 343, 240 + v); gridPixel(c, 296, 240 + v);
        }
    }

    static unsigned displayMask(const CameraState &s) {
        const unsigned enabled = s.monitorDisplayMask & ((1u << DISP_COUNT) - 1);
        return enabled ? enabled : (1u << DISP_GRAPHIC) | (1u << DISP_NO_INFO);
    }

    void cycleDisplay(const CameraState &s) {
        const unsigned enabled = displayMask(s);
        do {
            disp_ = (disp_ + 1) % DISP_COUNT;
        } while (!(enabled & (1u << disp_)));
        histogramAt_ = -1000;
        infoAt_ = -1000;
        histogramVisible_ = false;
    }

    // Stock: one decimal below F10 ("F5.0"), none from there on.
    static void fmtAperture(int x100, char *out, int n) {
        if (x100 >= 1000) snprintf(out, n, "F%d", x100 / 100);
        else snprintf(out, n, "F%d.%d", x100 / 100, x100 % 100 / 10);
    }

    static int exposureScale(double value, double low, double high) {
        if (value <= low) return 0;
        if (value >= high) return 1000;
        return int(1000 * log(value / low) / log(high / low));
    }

    void drawExposureScales(Canvas &c, const Gfx &g, const CameraState &s) {
        if (!s.shutterBulb && s.shutterNum > 0 && s.shutterDen > 0) {
            char label[24];
            fmtShutter(s, label, sizeof label);
            const double speed = double(s.shutterDen) / s.shutterNum;
            drawExposureBar(c, g, 294, "30\"", "1/4000",
                            exposureScale(speed, 1.0 / 30, 4000), label);
        }
        if (s.apertureX100 > 0) {
            char label[24];
            fmtAperture(s.apertureX100, label, sizeof label);
            const int low = s.apertureMinX100, high = s.apertureMaxX100;
            if (low > 0 && high > low && s.apertureX100 >= low && s.apertureX100 <= high) {
                char lowLabel[16], highLabel[16];
                fmtAperture(low, lowLabel, sizeof lowLabel);
                fmtAperture(high, highLabel, sizeof highLabel);
                drawExposureBar(c, g, 326, lowLabel, highLabel,
                                exposureScale(s.apertureX100, low, high), label);
            }
        }
    }

    static void drawExposureBar(Canvas &c, const Gfx &g, int base, const char *low,
                                const char *high, int permille, const char *value) {
        // Both lanes share a track and label columns, even when just one lane is visible.
        const int endpointFont = GF_OSD_21, valueFont = GF_OSD_26;
        const int trackLeft = 140, trackWidth = dp(180) - 16, gap = 12;
        const int highLeft = trackLeft + trackWidth + gap;
        const int valueLeft = highLeft + g.textWidth(endpointFont, "1/4000") + gap;
        const int valueWidth = g.textWidth(valueFont, "1/4000");
        const int align = valueWidth - g.textWidth(valueFont, value);

        g.text(c, endpointFont, trackLeft - gap - g.textWidth(endpointFont, low), base, low, kWhite);
        drawBarTrack(c, trackLeft, base - 9, trackWidth, permille);
        g.text(c, endpointFont, highLeft, base, high, kWhite);
        g.text(c, valueFont, valueLeft + (align > 0 ? align : 0), base, value, kWhite);
    }

    enum { INFO_ROWS = 8, DETAIL_PANELS = 2, STYLE_AXES_ROW = 4 };

    static void fitDetailValue(const Gfx &g, int font, char *value, int width) {
        if (g.textWidth(font, value) <= width) return;
        const size_t size = strlen(value);
        size_t len = size > 3 ? size - 2 : 0;
        while (len) {
            do { --len; } while (len && (static_cast<unsigned char>(value[len]) & 0xc0) == 0x80);
            memcpy(value + len, "...", 4);
            if (g.textWidth(font, value) <= width) return;
        }
        value[0] = 0;
    }

    // All Info keeps the centre open for the live image and AF frame. The two
    // panels keep labels, values and baselines aligned even when fields are absent.
    void drawDisplayDetails(Canvas &c, const Gfx &g, const CameraState &s, App &app, long now) {
        enum { PANEL_WIDE = 212, TOP = 155, HEADER_H = 29, INSET = 10, ROW_H = 24, FONT = GF_UI_19 };
        static const struct { const char *key, *label; } fields[DETAIL_PANELS][INFO_ROWS] = {
            {{ "focus-area", "초점 영역" }, { "face-detect", "얼굴 감지" }, { "lock-on-af", "Lock-on AF" },
             { "pre-af", "사전 AF" }, { "af-illuminator", "AF 보조광" }, { "flash-mode", "플래시" },
             { "flash-comp", "플래시 보정" }},
            {{ "metering", "측광" }, { "white-balance", "WB" }, { "dro-hdr", "DRO/HDR" },
             { "creative-style", "스타일" }, { 0, 0 }, { "picture-effect", "효과" }, { "movie-format", "영상 형식" },
             { "movie-rec", "영상 화질" }},
        };
        static const char *const titles[DETAIL_PANELS] = { "초점 / 플래시", "이미지 / 영상" };
        if (now - infoAt_ >= 1000) {
            infoAt_ = now;
            for (int p = 0; p < DETAIL_PANELS; ++p) {
                for (int i = 0; i < INFO_ROWS; ++i) {
                    if (!fields[p][i].key) continue;
                    const int item = menuItemIndex(fields[p][i].key);
                    const int option = app.model().readOption(item);
                    info_[p][i] = item >= 0 && option >= 0 && option < kMenuItems[item].nOpts
                        ? kMenuItems[item].opts[option].label : 0;
                }
            }
        }

        for (int p = 0; p < DETAIL_PANELS; ++p) {
            char values[INFO_ROWS][100] = {};
            int rows = 0;
            for (int i = 0; i < INFO_ROWS; ++i) {
                char (&value)[100] = values[i];
                const char *option = info_[p][i];
                if (p == 1 && i == 1 && (option || s.whiteBalanceKelvin > 0)) {
                    char ab[16] = {}, gm[16] = {};
                    if (s.whiteBalanceAB) snprintf(ab, sizeof ab, " AB%+d", s.whiteBalanceAB);
                    if (s.whiteBalanceGM) snprintf(gm, sizeof gm, " GM%+d", s.whiteBalanceGM);
                    if (s.whiteBalanceKelvin > 0)
                        snprintf(value, sizeof value, "%dK%s%s", s.whiteBalanceKelvin, ab, gm);
                    else snprintf(value, sizeof value, "%s%s%s", option, ab, gm);
                } else if (p == 1 && i == STYLE_AXES_ROW) {
                    static const char *const labels[] = { "대비", "채도", "선명" };
                    static const char *const fallback[] = { "Ctr", "Sat", "Shp" };
                    const int axes[] = { s.styleContrast, s.styleSaturation, s.styleSharpness };
                    // Stock enables saturation for model IDs 0–12 except B&W (6).
                    // Sepia (14) also hides saturation while leaving the other axes visible.
                    const bool saturationVisible = s.styleRaw >= 0 && s.styleRaw <= 12 && s.styleRaw != 6;
                    for (int axis = 0; axis < 3; ++axis) {
                        if (axis == 1 && !saturationVisible) continue;
                        if (axes[axis] < -3 || axes[axis] > 3) continue;
                        const char *name = g.hasFonts() ? labels[axis] : fallback[axis];
                        char part[24];
                        snprintf(part, sizeof part, "%s%s%+d", value[0] ? " " : "", name, axes[axis]);
                        strncat(value, part, sizeof value - strlen(value) - 1);
                    }
                } else if (option && !(p == 1 && i >= 6 && s.movieState != MOVIE_IDLE)) {
                    snprintf(value, sizeof value, "%s", option);
                }
                if (value[0]) ++rows;
            }
            if (!rows) continue;

            const int x = p == 0 ? (s.smile.sensitivity >= 0 ? 64 : 16) : PANEL_W - PANEL_WIDE - 16;
            const int right = x + PANEL_WIDE - INSET;
            c.fillRect(x, TOP + HEADER_H, PANEL_WIDE, rows * ROW_H + 6, rgba(13, 18, 24, 202));
            c.fillRect(x, TOP, PANEL_WIDE, HEADER_H, rgba(13, 18, 24, 235));
            g.text(c, FONT, x + INSET, TOP + 20, titles[p], kWhite, false);
            c.fillRect(x + INSET, TOP + HEADER_H, PANEL_WIDE - INSET * 2, 1, rgba(255, 255, 255, 52));
            int y = TOP + 49;
            for (int i = 0; i < INFO_ROWS; ++i) {
                char *value = values[i];
                if (!value[0]) continue;
                const char *label = fields[p][i].label;
                const int room = right - x - INSET - (label ? g.textWidth(FONT, label) + 8 : 0);
                fitDetailValue(g, FONT, value, room);
                if (label) g.text(c, FONT, x + INSET, y, label, rgb(190, 201, 214), false);
                g.text(c, FONT, right - g.textWidth(FONT, value), y, value, kWhite, false);
                y += ROW_H;
            }
        }
    }

    void drawHistogram(Canvas &c, App &app, long now) {
        if (now - histogramAt_ >= 250) {
            histogramAt_ = now;
            histogramVisible_ = app.camera() && app.camera()->readLiveHistogram(histogram_);
        }
        if (!histogramVisible_) return;
        unsigned peak = 0;
        for (int bin = 0; bin < LUMA_HISTOGRAM_BINS; ++bin) {
            if (histogram_[bin] > peak) peak = histogram_[bin];
        }
        if (!peak) return;

        const int barWidth = 4, height = 72;
        const int width = barWidth * LUMA_HISTOGRAM_BINS;
        const int x = PANEL_W - width - 24, bottom = PANEL_H - 68;
        c.fillRect(x - 1, bottom - height - 1, width + 2, height + 2, rgba(0, 0, 0, 160));
        c.rectOutline(x - 1, bottom - height - 1, width + 2, height + 2, rgba(255, 255, 255, 160));
        for (int bin = 0; bin < LUMA_HISTOGRAM_BINS; ++bin) {
            int h = histogram_[bin] * height / peak;
            if (h) c.fillRect(x + bin * barWidth, bottom - h, barWidth, h, kWhite);
        }
    }

    // Track A quick bar: a bottom strip of setting cells (label over value), the selected cell in the
    // Sony accent (#D34100). Draw cost is deliberately cheap -- one opaque-ish strip blit over a bounded
    // bottom band plus a few small cell rects and short text runs; no supersampling or full-screen alpha.
    void drawQuickBar(Canvas &c, const Gfx &g, const CameraState &s) {
        const Color kPanel   = { 0x10, 0x10, 0x10, 0xf0 };   // near-opaque: covers the OSD rows under it in one blit
        const Color kAccentBg= { 0xd3, 0x41, 0x00, 255 };
        const Color kCellBg  = { 255, 255, 255, 0x2e };
        const Color kLabel   = { 0xb8, 0xb8, 0xb8, 255 };
        const Color kSelLabel= { 0x2a, 0x0d, 0x00, 255 };
        const Color kBlack   = { 0, 0, 0, 255 };
        const Color kHint    = { 0x9a, 0x9c, 0xa0, 255 };
        const int lf = GF_UI_19, vf = GF_UI_26, hf = GF_UI_20;
        const int padX = dp(10), gap = dp(4), minCW = dp(72);
        const int cellH = 58, barH = 96, barTop = PANEL_H - barH, cellTop = barTop + 8;

        char val[8][24];
        int  cw[8], cellX[8];
        int  x = 0;
        for (int i = 0; i < kQbCount; i++) {
            int cur = 0; s.get(kQbSlots[i].id, &cur);
            qbValueLabel(kQbSlots[i].id, cur, val[i], sizeof val[i]);
            int lw = g.textWidth(lf, kQbSlots[i].name), vw = g.textWidth(vf, val[i]);
            int w = (lw > vw ? lw : vw) + 2 * padX;
            if (w < minCW) w = minCW;
            cw[i] = w; cellX[i] = x; x += w + gap;
        }
        int contentW = x - gap;                      // drop the trailing gap
        const int margin = dp(6);
        int originX;
        if (contentW <= PANEL_W - 2 * margin) originX = (PANEL_W - contentW) / 2;
        else {                                       // too wide: centre the selected cell, clamped
            int selC = cellX[qbSel_] + cw[qbSel_] / 2;
            originX = PANEL_W / 2 - selC;
            int maxO = margin, minO = PANEL_W - margin - contentW;
            if (originX > maxO) originX = maxO;
            if (originX < minO) originX = minO;
        }

        c.fillRect(0, barTop, PANEL_W, barH, kPanel);
        c.fillRect(0, barTop, PANEL_W, 2, kAccentBg);     // thin accent edge at the top of the strip
        for (int i = 0; i < kQbCount; i++) {
            int cx = originX + cellX[i];
            if (cx + cw[i] < 0 || cx > PANEL_W) continue; // off-screen cell: skip
            bool sel = i == qbSel_;
            c.fillRect(cx, cellTop, cw[i], cellH, sel ? kAccentBg : kCellBg);
            const char *nm = kQbSlots[i].name;
            int lw = g.textWidth(lf, nm), vw = g.textWidth(vf, val[i]);
            g.text(c, lf, cx + (cw[i] - lw) / 2, cellTop + 22, nm,     sel ? kSelLabel : kLabel);
            g.text(c, vf, cx + (cw[i] - vw) / 2, cellTop + cellH - 12, val[i], sel ? kBlack : kWhite);
        }
        // hint: "◀▶ 항목   WHEEL 값   ●/MENU 닫기"; on the Fn cell "◀▶ 항목   ● 열기   MENU 닫기"
        const char *hint = kQbSlots[qbSel_].id == QB_FN
            ? "\xe2\x97\x80\xe2\x96\xb6 \xed\x95\xad\xeb\xaa\xa9    \xe2\x97\x8f \xec\x97\xb4\xea\xb8\xb0    MENU \xeb\x8b\xab\xea\xb8\xb0"
            : "\xe2\x97\x80\xe2\x96\xb6 \xed\x95\xad\xeb\xaa\xa9    WHEEL \xea\xb0\x92    \xe2\x97\x8f/MENU \xeb\x8b\xab\xea\xb8\xb0";
        int hw = g.textWidth(hf, hint);
        g.text(c, hf, (PANEL_W - hw) / 2, PANEL_H - 8, hint, kHint);
    }

    void drawModal(Canvas &c, const Gfx &g, CameraModel &m) {
        if (modal_ == MOD_MODE) drawModeGrid(c, g, m.state());
        else drawDrivePicker(c, g, m);
    }

    // OptionPicker.openGridScreen: a full-screen black grid of GRID_COLS icon+name cells. The whole
    // screen is an opaque black fill (the app pauses the live view behind it) -- cheap: one memset-like
    // clear plus the small per-cell rects/icons/text, no alpha blend or supersampling.
    void drawModeGrid(Canvas &c, const Gfx &g, const CameraState &s) {
        const Color kBlack  = { 0, 0, 0, 255 };
        const Color kRule   = { 0x9a, 0x9a, 0x9a, 255 };
        const Color kSel    = { 0xe8, 0x60, 0x0c, 255 };          // OptionPicker ACCENT
        const Color kCur    = { 0x60, 0x3a, 0x12, 255 };          // 0x60e8600c flattened onto black
        const Color kCell   = { 0x2b, 0x2b, 0x2b, 255 };          // 0x30ffffff flattened onto black
        const Color kName    = { 0xe0, 0xe0, 0xe0, 255 };
        const Color kCurName = { 0xff, 0x9a, 0x2e, 255 };
        const Color kHint   = { 0xd0, 0xd0, 0xd0, 255 };
        const int HEADER_H = 58, FOOTER_H = 44, SIDE = 20, CELL_H = 68;

        c.fillRect(0, 0, PANEL_W, PANEL_H, kBlack);
        g.text(c, GF_UI_27, 28, 38, "촬영 모드", kWhite);
        c.fillRect(0, HEADER_H, PANEL_W, 2, kRule);

        const int cur = currentPick(s);
        int n = kModeOrderN;
        int rows = (n + GRID_COLS - 1) / GRID_COLS;
        int selRow = modalSel_ / GRID_COLS;
        int firstRow = selRow - GRID_ROWS / 2;
        if (firstRow > rows - GRID_ROWS) firstRow = rows - GRID_ROWS;
        if (firstRow < 0) firstRow = 0;
        int colW = (PANEL_W - 2 * SIDE) / GRID_COLS;
        int gridTop = HEADER_H + 4 + 14;                          // header + gap + more-up band
        const int hf = GF_UI_20;
        if (firstRow > 0) { const char *u = "\xe2\x96\xb2"; int w = g.textWidth(hf, u); g.text(c, hf, PANEL_W / 2 - w / 2, HEADER_H + 18, u, kHint); }

        for (int r = 0; r < GRID_ROWS; r++) {
            for (int col = 0; col < GRID_COLS; col++) {
                int idx = (firstRow + r) * GRID_COLS + col;
                if (idx >= n) continue;
                int v = kModeOrder[idx];
                bool sel = idx == modalSel_, isCur = v == cur;
                int cx = SIDE + col * colW + 3, cy = gridTop + r * CELL_H + 3;
                int cwd = colW - 6, chd = CELL_H - 6;
                c.fillRect(cx, cy, cwd, chd, sel ? kSel : (isCur ? kCur : kCell));
                Color nameCol = sel ? kWhite : (isCur ? kCurName : kName);
                const int SLOT = 40;                               // fixed icon slot
                // P/A/S/M + scene modes all have Sony OSD pictograms (modeIcon) -- use the
                // icon, centred in the slot. Only fall back to a letter glyph if the icon
                // atlas lacks it (keeps the row aligned either way).
                int ic = modeIcon(v), iw = 0, ih = 0;
                if (v >= MODE_PICK_MOVIE_P) {
                    drawModeMark(c, cx + 4, cy + (chd - 34) / 2, v == MODE_PICK_PANORAMA ? MODE_MARK_PANORAMA : MODE_MARK_MOVIE);
                } else if (g.hasIcons() && ic >= 0 && g.iconSize(ic, &iw, &ih)) {
                    int sw = iw * 7 / 8, sh = ih * 7 / 8;        // ~87%: pictograms a touch smaller in-cell
                    g.iconScaled(c, ic, cx + 6 + (SLOT - sw) / 2, cy + (chd - sh) / 2, 7, 8);
                } else {
                    const char *letter = modeLetter(v);
                    if (letter) {
                        int lw = g.textWidth(GF_UI_27, letter);
                        g.text(c, GF_UI_27, cx + 6 + (SLOT - lw) / 2, cy + chd / 2 + 10, letter, nameCol, false);
                    }
                }
                int tx = cx + 6 + SLOT + 8;
                char lb[48]; fitPx(g, GF_UI_26, modeLabelKo(v), cx + cwd - tx - 4, lb, sizeof lb);
                g.text(c, GF_UI_26, tx, cy + chd / 2 + 9, lb, nameCol, false);
            }
        }
        int lastRow = firstRow + GRID_ROWS;
        if (lastRow < rows) { const char *d = "\xe2\x96\xbc"; int w = g.textWidth(hf, d); g.text(c, hf, PANEL_W / 2 - w / 2, PANEL_H - FOOTER_H - 4, d, kHint); }
        c.fillRect(0, PANEL_H - FOOTER_H, PANEL_W, 1, kRule);
        // guide: "▲▼◀▶ 선택   ● 확인   MENU 취소"
        const char *gd = "\xe2\x96\xb2\xe2\x96\xbc\xe2\x97\x80\xe2\x96\xb6 \xec\x84\xa0\xed\x83\x9d   \xe2\x97\x8f \xed\x99\x95\xec\x9d\xb8   MENU \xec\xb7\xa8\xec\x86\x8c";
        int gw = g.textWidth(GF_UI_24, gd);
        g.text(c, GF_UI_24, PANEL_W - 30 - gw, PANEL_H - 16, gd, kHint, false);
    }

    struct DriveRailContext {
        ShootingScreen *screen;
        CameraModel *model;
        const Gfx *gfx;
        int item;
    };

    static int driveOptionFor(const MenuItem &row, int raw) {
        for (int i = 0; i < row.nOpts; ++i)
            if (row.opts[i].eng == raw) return i;
        return -1;
    }

    static LeftRailRow driveRailRow(const void *data, int column, int index) {
        const DriveRailContext &ctx = *static_cast<const DriveRailContext *>(data);
        const bool fonts = ctx.gfx && ctx.gfx->hasFonts();
        const int item = ctx.item;
        const bool groupEnabled = item >= 0 && ctx.screen->fnRailState_.group == AV_OK;
        static const int modes[] = { 0, 1, 4, 13 };
        static const int timers[] = { -1, 6, 5 };
        const int raw = column == 0 ? modes[index] : timers[index];
        bool enabled = groupEnabled;
        if (raw >= 0 && enabled) {
            const int option = driveOptionFor(kMenuItems[item], raw);
            enabled = option >= 0 && ctx.screen->railOptionAvail(*ctx.model, item, option) == AV_OK;
        }
        int drive = 0, timer = 0;
        ctx.model->state().get(SET_DRIVE, &drive);
        ctx.model->state().get(SET_SELF_TIMER, &timer);
        if (column == 0) {
            static const char *const fallback[] = { "Single", "Continuous", "Speed Priority", "Bracket" };
            const int mode = kDriveOrder[index];
            const int icon = driveIcon(mode, 0);
            const char *label = fonts ? driveLabelKo(mode) : fallback[index];
            LeftRailRow result = { label, icon, enabled, mode == drive, true, false };
            return result;
        }
        static const char *const fallback[] = { "Off", "2 s", "10 s" };
        const int seconds = kTimerOrder[index];
        const char *label = fonts ? timerLabelKo(seconds) : fallback[index];
        LeftRailRow result = { label, -1, enabled && !ctx.screen->bracketSel(),
                               seconds == timer && !ctx.screen->bracketSel(), true, false };
        return result;
    }

    LeftRail makeDriveRail(const DriveRailContext &ctx) {
        const bool fonts = ctx.gfx && ctx.gfx->hasFonts();
        const bool bracket = bracketSel();
        LeftRail rail = LeftRail();
        rail.title = fonts ? "드라이브 모드" : "Drive Mode";
        rail.footer = fonts ? "◀▶ 열   ▲▼ 선택   OK 확인   MENU 취소" : "Left/Right Column   OK   MENU Back";
        if (driveError_)
            rail.status = fonts ? "현재 설정에서는 변경할 수 없습니다" : "Unavailable in this mode";
        const int item = ctx.item;
        if (item >= 0) refreshFnRail(*ctx.model, item);
        const bool enabled = item >= 0 && !fnGroupDisabled(kMenuItems[item], fnRailState_.group);
        if (!enabled)
            rail.status = fonts ? "현재 설정에서는 변경할 수 없습니다" : "Unavailable in this mode";
        const char *timer = fonts ? (bracket ? "셀프타이머 (사용 불가)" : "셀프타이머")
                                  : (bracket ? "Self-timer (Unavailable)" : "Self-timer");
        LeftRailColumn drive = { fonts ? "드라이브" : "Drive", 182, kDriveOrderN, dSel_, enabled };
        LeftRailColumn delay = { timer, 226, kTimerOrderN, tSel_, enabled && !bracket };
        rail.columns[0] = drive;
        rail.columns[1] = delay;
        rail.columnCount = 2;
        rail.activeColumn = dCol_;
        rail.rowAt = driveRailRow;
        rail.context = &ctx;
        return rail;
    }

    void drawDrivePicker(Canvas &c, const Gfx &g, CameraModel &m) {
        DriveRailContext context = { this, &m, &g, menuItemIndex("drive") };
        const LeftRail rail = makeDriveRail(context);
        drawLeftRail(c, g, rail);
    }

    void drawTop(Canvas &c, const Gfx &g, const CameraState &s, long now) {
        int mv = 0, dr = 0, st = 0, fm = 0, af = 1;
        s.get(SET_EXPOSURE_MODE, &mv); s.get(SET_DRIVE, &dr); s.get(SET_SELF_TIMER, &st);
        s.get(SET_FOCUS_MODE, &fm); s.get(SET_AF_MODE, &af);
        int mi = modeIcon(mv);
        int x = 17;
        if (s.superiorAuto) {
            const char *label = "AUTO+";
            const int width = g.textWidth(GF_OSD_16, label) + 12;
            c.rectOutline(x, 16, width, 30, kActive);
            g.text(c, GF_OSD_16, x + 6, 38, label, kActive);
        } else if (s.modeMark != MODE_MARK_NONE) {
            drawModeMark(c, x, 14, s.modeMark);
            if (s.modeMark == MODE_MARK_MOVIE) g.text(c, GF_OSD_21, x + 49, 48, modeText(mv), kWhite);   // the movie's own P / A / S / M
        } else if (g.hasIcons() && mi >= 0) {
            g.icon(c, mi, x, 10);
            if (s.programShift) g.text(c, GF_OSD_26, x + 43, 40, "*", kWhite);
        } else {                                    // boxed text fallback (Track A: 16sp bold, 2dp white box)
            const char *t = modeText(mv);
            int w = g.textWidth(GF_OSD_26, t) + dp(12);
            c.rectOutline(x, 14, w, 36, kWhite);
            c.rectOutline(x + 1, 15, w - 2, 34, kWhite);
            g.text(c, GF_OSD_26, x + dp(6), 42, t, kWhite);
        }
        int di = driveIcon(dr, st), fi = focusIcon(fm, af);
        if (g.hasIcons()) {
            const char *l1, *l2;
            if (s.movieState != MOVIE_IDLE) {}                          // a movie has no drive mode
            else if (driveBadge(s.driveRaw, &l1, &l2)) { g.text(c, GF_OSD_15, 84, 28, l1, kWhite); g.text(c, GF_OSD_15, 84, 45, l2, kWhite); }
            else g.icon(c, di, 87, 15);
            g.icon(c, fi, 148, 15);
        } else {
            const char *ft = fm == 6 ? "MF" : fm == 10 ? "DMF" : (af == 2 ? "AF-C" : "AF-S");
            g.text(c, GF_OSD_26, 90, 40, ft, kWhite);
        }

        if (s.flashMark != FLASH_MARK_NONE) drawFlashMark(c, 212, 18, s.flashMark == FLASH_MARK_READY || now / 625 % 2 == 0);

        // Right side, right-aligned at 640-dp(10): [REC] [shots] [battery 26dp*0.75 x 13dp] [13sp pct]
        const int rowCy = 41;                       // vertical centre of the top row's content
        int rx = PANEL_W - dp(10);
        char buf[24];
        if (s.batteryPct >= 0) {
            snprintf(buf, sizeof buf, "%d%%", s.batteryPct);
            int w = g.textWidth(GF_OSD_21, buf);
            g.text(c, GF_OSD_21, rx - w, rowCy + 7, buf, kWhite);
            rx -= w + 8;
            int bw = 31, bh = dp(13);            // (int)(dp(26)*0.75) at the battery's measured scale
            drawBattery(c, rx - bw, rowCy - bh / 2, bw, bh, s.batteryPct);
            rx -= bw + dp(12);
        }
        if (s.airplaneMode) {
            const int width = 29;
            drawAirplane(c, rx - width / 2 - 1, rowCy - 16);
            rx -= width + dp(12);
        } else if (s.wifiStatus != WIFI_NONE) {
            int ww = wifiWidth(g, s.wifiStatus);
            drawWifi(c, g, s.wifiStatus, now, rx - ww, rowCy);
            rx -= ww + dp(12);
        }
        bool movie = s.movieState != MOVIE_IDLE;
        // Movie mode replaces its remaining time with the same marks (display/0016 s20). A movie
        // started from a still mode keeps its time: the marks there follow the still rules.
        const bool cardMarks = !movie || s.modeMark == MODE_MARK_MOVIE;
        if (cardMarks && s.mediaAbsent) {
            const char *mark = "NO CARD";
            const int w = g.textWidth(GF_OSD_24, mark);
            if (now / 625 % 2 == 0) g.text(c, GF_OSD_24, rx - w, rowCy + 7, mark, rgb(255, 162, 0));
            rx -= w + dp(12);
        } else if (cardMarks && (s.mediaMark == MEDIA_MARK_UNAVAILABLE || s.mediaMark == MEDIA_MARK_ERROR)) {
            // Stock icon variants 2 ("----", e.g. a locked card) and 0 (an unusable card); both blink.
            const char *mark = s.mediaMark == MEDIA_MARK_UNAVAILABLE ? "----" : "CARD ERROR";
            const int w = g.textWidth(GF_OSD_24, mark);
            if (now / 625 % 2 == 0) g.text(c, GF_OSD_24, rx - w, rowCy + 7, mark, rgb(221, 136, 0));
            rx -= w + dp(12);
        } else if (movie ? s.movieRemainSec >= 0 : s.shotsRemaining >= 0) {   // shots left, or card time during a movie
            const bool lastMinute = movie && s.movieRemainSec < 60;
            if (movie) fmtMovieCapacity(s.movieRemainSec, buf, sizeof buf);
            else snprintf(buf, sizeof buf, "%d", s.shotsRemaining);
            int w = g.textWidth(GF_OSD_24, buf);
            const bool noShots = !movie && s.shotsRemaining == 0;
            // Stock leaves the last-minute label white until recording begins.
            const bool warn = noShots || (lastMinute && s.movieState == MOVIE_REC);
            if (!warn || now / 625 % 2 == 0)
                g.text(c, GF_OSD_24, rx - w, rowCy + 7, buf, warn ? rgb(221, 102, 0) : kWhite);
            rx -= w + dp(12);
        }
        if (movie) {
            if (s.movieState == MOVIE_REC) { char t[16]; fmtTime(s.movieSec, t, sizeof t); snprintf(buf, sizeof buf, "REC %s", t); }
            else snprintf(buf, sizeof buf, s.movieState == MOVIE_STARTING ? "REC ..." : "STBY");
            int w = g.textWidth(GF_OSD_24, buf);
            g.text(c, GF_OSD_24, rx - w, rowCy + 7, buf, rgb(255, 48, 48));
            rx -= w + dp(12);
        }
        if (s.nfcMark) {
            c.rectOutline(rx - 19, rowCy - 11, 19, 22, kWhite);
            g.text(c, GF_OSD_16, rx - 14, rowCy + 6, "N", kWhite);
        }
        int x2 = 87;                                // second row: movie or picture format, then SteadyShot
        if (movie) x2 = drawMovieSettings(c, g, s);
        else if (s.modeMark != MODE_MARK_PANORAMA && s.imageSize >= 0 && s.imageQuality >= 0) {
            const char *size = s.imageQuality == 0 ? "" : optLabel("image-size", s.imageSize);       // RAW alone has one size
            char f[64];
            snprintf(f, sizeof f, "%s  %s%s%s", s.aspectRaw == 1 ? "16:9" : "3:2", size, size[0] ? "  " : "",
                     s.imageQuality == 0 ? "RAW" : s.imageQuality == 1 ? "RAW+J" : s.imageQuality == 3 ? "FINE" : "STD");
            g.text(c, GF_OSD_19, x2, 89, f, kWhite);
            x2 += g.textWidth(GF_OSD_19, f) + 14;
        }
        if (s.steadyShot >= 0 || s.shakeWarning) drawSteadyShot(c, g, x2, s.steadyShot, s.shakeWarning && now / 625 % 2 == 0);
        if (s.scene != SCENE_NONE) drawScene(c, g, s);
        int ael = 0;
        if (s.get(SET_AE_LOCK, &ael) && ael) {         // AE lock tag under the mode icon
            c.rectOutline(17, 70, 52, 28, kWhite);
            g.text(c, GF_OSD_21, 23, 91, "AEL", kWhite);
        }
        if (s.liveViewEffectsOff && s.movieState == MOVIE_IDLE) {
            const ExposureKind kind = exposureKindOf(mv);
            if (kind == EXK_PROGRAM || kind == EXK_APERTURE || kind == EXK_SHUTTER || kind == EXK_MANUAL) {
                const int x = (c.width() - 42) / 2 + 13;
                c.fillRect(x, 87, 42, 24, kWhite);
                const int textWidth = g.textWidth(GF_OSD_16, "VIEW");
                g.text(c, GF_OSD_16, x + (42 - textWidth) / 2, 105, "VIEW", rgb(0, 0, 0));
            }
        }
        int markX = s.smile.sensitivity >= 0 ? 72 : 20;
        if (s.autoFramed) {
            g.text(c, GF_OSD_16, markX, 144, "AUTO FRAME", kWhite);
            markX += g.textWidth(GF_OSD_16, "AUTO FRAME") + 12;
        }
        if (s.focusMagnifier) {
            g.text(c, GF_OSD_16, markX, 144, "FOCUS MAG", kWhite);
            markX += g.textWidth(GF_OSD_16, "FOCUS MAG") + 12;
        }
        if (s.afIlluminator)                       // the stock lamp mark has no blink
            g.text(c, GF_OSD_16, markX, 144, "AF ILLUM", kWhite);
    }

    static void drawCautions(Canvas &c, const Gfx &g, const CameraState &s, long now) {
        const Color warning = rgb(255, 196, 0);
        if (s.steadyShotError) {                   // ACT_IconSteadyShotError sets no blink
            const char *label = "SteadyShot ERR";
            const int w = g.textWidth(GF_OSD_16, label) + 12;
            c.fillRect(322, 27, w, 28, warning);
            g.text(c, GF_OSD_16, 328, 47, label, rgb(0, 0, 0));
        }
        if (now / 625 % 2 != 0) return;
        if (s.hotWarning) {
            const char *label = "고온";
            c.fillRect(252, 27, 62, 28, warning);
            g.text(c, GF_UI_19, 283 - g.textWidth(GF_UI_19, label) / 2, 48, label, rgb(0, 0, 0), false);
        }
        if (s.imageDatabaseError) {
            const char *label = "IMAGE DB";
            const int x = PANEL_W - dp(10) - g.textWidth(GF_OSD_16, label);
            g.text(c, GF_OSD_16, x, 144, label, warning);
        }
    }

    // Second row during a movie: file format, record setting, and the microphone or wind mark as on the stock screen.
    // SteadyShot hand as on the stock screen: shake marks beside it when on, "OFF" when off, "!" when the shutter is slow.
    static void drawSteadyShot(Canvas &c, const Gfx &g, int x, int state, bool warn) {
        if (state >= 0) {
            static const signed char kTop[4] = { 76, 73, 72, 74 };
            for (int i = 0; i < 4; i++) c.fillRect(x + 8 + i * 4, kTop[i], 3, 84 - kTop[i], kWhite);      // fingers
            c.fillRect(x + 8, 82, 15, 9, kWhite);                                                     // palm
            c.fillRect(x + 4, 80, 3, 5, kWhite); c.fillRect(x + 6, 84, 3, 4, kWhite);                 // thumb
            c.fillRect(x, 73, 2, 6, kWhite); c.fillRect(x + 1, 71, 2, 3, kWhite);
            c.fillRect(x + 26, 73, 2, 6, kWhite); c.fillRect(x + 25, 71, 2, 3, kWhite);
            x += 33;
            if (state == 0) { g.text(c, GF_OSD_16, x, 91, "OFF", kWhite); x += g.textWidth(GF_OSD_16, "OFF") + 6; }
        }
        if (warn) { c.fillRect(x, 71, 14, 21, kWhite); c.fillRect(x + 6, 74, 3, 10, rgb(0, 0, 0)); c.fillRect(x + 6, 86, 3, 3, rgb(0, 0, 0)); }
    }

    // Scene found by the auto modes, with the process Superior Auto uses for it.
    static void drawScene(Canvas &c, const Gfx &g, const CameraState &s) {
        static const char *const kName[SCENE_COUNT] = { 0, "역광", "풍경", "야경", "삼각대 사용 야경", "손으로 들고 야경촬영", "낮은 조명",
            "매크로", "스포트라이트", "역광 인물", "야간 인물", "인물", "아기" };
        const char *how = 0;
        switch (s.sceneProcess) {
            case 4: case 5: how = "연속 촬영"; break;
            case 6:  how = "자동 HDR"; break;
            case 8:  how = "4장"; break;
            case 10: how = "저속 동기"; break;
            case 11: how = "주간 동기"; break;
            case 14: how = "저속 셔터"; break;
        }
        char t[96];
        snprintf(t, sizeof t, "%s%s%s", kName[s.scene], how ? "  " : "", how ? how : "");
        g.text(c, GF_UI_24, 87, 122, t, kWhite);
    }

    int drawMovieSettings(Canvas &c, const Gfx &g, const CameraState &s) {
        char buf[48];
        snprintf(buf, sizeof buf, "%s  %s", optLabel("movie-format", s.movieFormat), optLabel("movie-rec", s.movieRecSetting));
        int x = 87;
        g.text(c, GF_OSD_21, x, 91, buf, kWhite);
        x += g.textWidth(GF_OSD_21, buf) + 14;
        if (s.movieAudioOff) {
            c.fillRect(x + 4, 71, 6, 13, kWhite);                                        // microphone
            c.fillRect(x, 78, 2, 7, kWhite); c.fillRect(x + 12, 78, 2, 7, kWhite);
            c.fillRect(x + 1, 85, 12, 2, kWhite); c.fillRect(x + 6, 87, 2, 5, kWhite);
            g.text(c, GF_OSD_16, x + 18, 91, "OFF", kWhite);
        } else if (s.movieWindCut) {
            static const int wave[24] = { 0,0,1,2,3,3,3,3,2,1,0,0,0,0,1,2,3,3,3,3,2,1,0,0 };
            c.fillRect(x, 70, 2, 22, kWhite);                                            // wind flag
            for (int i = 0; i < 24; i++) { c.fillRect(x + 2 + i, 71 + wave[i], 1, 2, kWhite); c.fillRect(x + 2 + i, 82 + wave[i], 1, 2, kWhite); }
            c.fillRect(x + 25, 71, 2, 13, kWhite);
        }
        return x + (s.movieAudioOff ? 18 + g.textWidth(GF_OSD_16, "OFF") + 12 : s.movieWindCut ? 41 : 0);
    }
    static const char *optLabel(const char *key, int raw) {
        const MenuItem &it = kMenuItems[menuItemIndex(key)];
        for (int i = 0; i < it.nOpts; i++) if (it.opts[i].eng == raw) return it.opts[i].label;
        return "";
    }

    // emuNAND card-session tag, right-aligned under the top row (settings/0006 s9). Nothing in a stock
    // boot (CARD_NONE) or a healthy session that is in sync, so the stock look is unchanged.
    void drawCardSession(Canvas &c, const Gfx &g, const CameraState &s) {
        const char *t = 0; Color col = kWhite;
        switch (s.cardSession) {
            case CARD_DETACHED: t = "CARD DETACHED"; col = rgb(255, 48, 48); break;
            case CARD_LATCHED:  t = "CARD LATCHED";  col = rgb(255, 48, 48); break;
            case CARD_AWAY:     t = "CARD AWAY";     col = rgb(255, 196, 0); break;
            default: if (s.cardSession == CARD_UP && s.settingsSyncPending) { t = "CARD SYNC..."; col = rgb(255, 196, 0); } break;
        }
        if (t) drawCardStatusTag(c, g, t, col, 70);
    }

    // Once per start, from the first frame the panel shows of us: is the card session up (boot/0035)?
    // Settings still loading: says so, and says "ready" once they are. Drawing only: no key is read,
    // taken or delayed.
    enum { kNoticeUpMs = 2000, kNoticeDownMs = 5000 };
    void drawStartNotice(Canvas &c, const Gfx &g, const CameraState &s, const App &app, long now) {
        if (noticeOver_) return;
        if (noticeFrom_ < 0) {
            if (app.panelShown() != 1) return;
            noticeFrom_ = now;
        }
        const bool up = s.cardSession == CARD_UP, sync = up && s.settingsSyncPending;
        if (noticeSync_ && !sync) noticeFrom_ = now;
        noticeSync_ = sync;
        if (now - noticeFrom_ >= (up ? kNoticeUpMs : kNoticeDownMs)) { noticeOver_ = !sync; return; }
        const char *t = up ? sync ? "화면 준비 완료, 설정 불러오는 중" : "emuNAND 준비 완료"
                           : s.cardSession == CARD_NONE ? "emuNAND 꺼짐: 본체 설정 사용 중" : "emuNAND 중단됨: 카드 확인";
        const Color col = up ? rgb(0x3e, 0xcf, 0x6e) : rgb(255, 48, 48);
        const int w = g.textWidth(GF_UI_26, t) + 40, x = (PANEL_W - w) / 2, y = 364, h = 44;
        c.fillRect(x, y, w, h, rgb(17, 17, 17));
        c.fillRect(x, y, 6, h, col);
        g.text(c, GF_UI_26, x + 23, y + 31, t, kWhite, false);
    }

    static void drawOffRefused(Canvas &c, const Gfx &g, const CameraState &s) {
        if (s.mechanicalOffRefused)
            drawCardStatusTag(c, g, "POWER OFF BLOCKED", rgb(255, 48, 48), 102);
    }

    static void drawCardStatusTag(Canvas &c, const Gfx &g, const char *text, Color col, int y) {
        int w = g.textWidth(GF_OSD_21, text);
        int x = PANEL_W - dp(10) - w - 8;
        c.rectOutline(x - 6, y, w + 12, 28, col);
        g.text(c, GF_OSD_21, x, y + 21, text, col);
    }

    // Wi-Fi status icon (own design): dot + 3 concentric arcs (+-48 deg), white with the OSD shadow.
    // Geometry is in "square" units (x is pre-squeezed 3/4 for the stretched LCD) and rasterised with
    // 4x4 coverage sampling, so the arcs/dot are anti-aliased after the x1.333 stretch too.
    enum { WIFI_W = 26, WIFI_H = 26 };
    // coverage 0..16 of pixel (x,y) in the WIFI_W x WIFI_H box; arcMask bit i = arc i, dot always;
    // grow widens every band/dot (for the shadow).
    static int wifiCov(int x, int y, int arcMask, float grow) {
        static const float rIn[3] = { 7.0f, 12.5f, 18.0f }, T = 3.0f, DOT = 3.2f;
        const float ox = 13.0f, oy = 22.5f;
        int hit = 0;
        for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) {
            float px = (x + (i + 0.5f) / 4 - ox) * (4.0f / 3.0f), py = oy - (y + (j + 0.5f) / 4);
            float d2 = px * px + py * py;
            bool on = d2 <= (DOT + grow) * (DOT + grow);
            if (!on && py + grow > 0) {
                float ax = px < 0 ? -px : px;
                if (py + grow >= ax * 0.9f - grow)
                    for (int k = 0; k < 3 && !on; k++) {
                        float r0 = rIn[k] - grow, r1 = rIn[k] + T + grow;
                        if ((arcMask >> k & 1) && d2 >= r0 * r0 && d2 < r1 * r1) on = true;
                    }
            }
            hit += on;
        }
        return hit;
    }
    static void wifiPass(Canvas &c, int x0, int y0, int arcMask, Color col, float grow) {
        for (int y = 0; y < WIFI_H; y++) for (int x = 0; x < WIFI_W; x++) {
            int cv = wifiCov(x, y, arcMask, grow);
            if (!cv) continue;
            c.setPixel(x0 + x, y0 + y, rgba(col.r, col.g, col.b, (u8)(col.a * cv / 16)));
        }
    }

    // Width reserved by the icon (0 for NONE) and its right-aligned draw; vertical centre = cy.
    static int wifiWidth(const Gfx &g, int st) {
        return st == WIFI_NONE ? 0 : WIFI_W + (st == WIFI_AP ? 3 + g.textWidth(GF_OSD_21, "AP") : 0);
    }
    void drawWifi(Canvas &c, const Gfx &g, int st, long now, int x, int cy) {
        if (st == WIFI_NONE) return;
        int lit = st == WIFI_CONNECTING ? (int)((now / 350) % 4) : 3;      // arcs lit: sweeps while connecting
        int litMask = (1 << lit) - 1;
        const int y = cy - 14;                    // bbox of dot+arcs spans box rows ~1.5..25.7 -> centre 13.6
        wifiPass(c, x, y, 7, rgba(0, 0, 0, 110), 1.3f);                 // soft shadow
        if (st == WIFI_CONNECTING) {
            wifiPass(c, x, y, 7, rgba(255, 255, 255, 80), 0);           // dim full fan
            wifiPass(c, x, y, litMask, kWhite, 0);
        } else wifiPass(c, x, y, 7, kWhite, 0);
        if (st == WIFI_AP) g.text(c, GF_OSD_21, x + WIFI_W + 3, cy + 7, "AP", kWhite);
    }

    static void drawAirplane(Canvas &c, int cx, int y) {
        c.fillRect(cx - 1, y,     3, 2,  kWhite);
        c.fillRect(cx - 2, y + 2, 5, 25, kWhite);
        c.fillRect(cx - 1, y + 27, 3, 4, kWhite);
        for (int row = 0; row < 7; ++row) {
            int half = 2 + 2 * row;
            c.fillRect(cx - half, y + 10 + row, 2 * half + 1, 1, kWhite);
        }
        for (int row = 0; row < 3; ++row) {
            int inner = 4 + 3 * row;
            c.fillRect(cx - 14, y + 17 + row, 14 - inner, 1, kWhite);
            c.fillRect(cx + inner + 1, y + 17 + row, 14 - inner, 1, kWhite);
        }
        for (int row = 0; row < 4; ++row) {
            int half = 2 + row;
            c.fillRect(cx - half, y + 28 + row, 2 * half + 1, 1, kWhite);
        }
    }

    static void fmtTime(int sec, char *out, int n) {   // 0:12, 29:00, 1:05:00
        if (sec < 0) sec = 0;
        int h = sec / 3600, m = sec / 60 % 60, ss = sec % 60;
        if (h > 0) snprintf(out, n, "%d:%02d:%02d", h, m, ss); else snprintf(out, n, "%d:%02d", m, ss);
    }

    // The native card capacity label uses whole hours and minutes.
    static void fmtMovieCapacity(int sec, char *out, int n) {
        const int minutes = sec / 60;
        if (minutes < 60) snprintf(out, n, "%d min", minutes);
        else snprintf(out, n, "%d h %02d min", minutes / 60, minutes % 60);
    }

    // W--o--T zoom bar (after a zoom lever press) and NEAR--o--FAR bar (MF / DMF).
    void drawBars(Canvas &c, const Gfx &g, const CameraState &s, long now) {
        if (s.mfBarPermille >= 0) {                  // the engine decides when it shows (focus/0004 s11)
            char t[16] = "";                         // label steps of the stock bar (viewUnified2 0x2BB9D4)
            if (s.mfDistMm < 0) snprintf(t, sizeof t, "INF");
            else if (s.mfDistMm > 949) snprintf(t, sizeof t, "%dm", (s.mfDistMm + 500) / 1000);
            else if (s.mfDistMm > 0) snprintf(t, sizeof t, "0.%dm", s.mfDistMm < 100 ? 1 : (s.mfDistMm + 50) / 100);
            drawBar(c, g, 372, GF_OSD_24, "NEAR", "FAR", s.mfBarPermille, t);
        }
    }

    // Zoom in every display: the bar while it moves; the magnification stays, but not over an empty screen.
    void drawZoom(Canvas &c, const Gfx &g, const CameraState &s, long now) {
        const int y = disp_ == DISP_HISTOGRAM ? 320 : 408;      // the histogram is at the lower right
        if (s.zoomPermille != zoomSeen_) {           // also moves with the lever on the lens
            if (zoomSeen_ >= 0 && s.zoomPermille >= 0) zoomUntil_ = now + kZoomShowMs;
            zoomSeen_ = s.zoomPermille;
        }
        char mark[16], t[32];
        const char *kind = s.zoomKind == 1 ? "S" : s.zoomKind == 2 ? "C" : "D";
        if (s.zoomKind) snprintf(mark, sizeof mark, "%s x%d.%d", kind, s.zoomMag10 / 10, s.zoomMag10 % 10);
        if (s.zoomKind && now >= zoomUntil_ && disp_ != DISP_NO_INFO)
            g.text(c, GF_OSD_26, (PANEL_W - g.textWidth(GF_OSD_26, mark)) / 2, y, mark, kWhite);
        if (s.zoomPermille >= 0 && now < zoomUntil_) {      // stock: "50mm" then the kind mark (display/0016 s21)
            if (s.zoomKind && s.focalMm > 0) snprintf(t, sizeof t, "%dmm  %s", s.focalMm, mark);
            else if (s.zoomKind) snprintf(t, sizeof t, "%s", mark);
            else if (s.focalMm > 0 && s.zoomMag10 > 0) snprintf(t, sizeof t, "%dmm  x%d.%d", s.focalMm, s.zoomMag10 / 10, s.zoomMag10 % 10);
            else if (s.focalMm > 0) snprintf(t, sizeof t, "%dmm", s.focalMm);
            else t[0] = 0;
            drawBar(c, g, y, GF_OSD_26, "W", "T", s.zoomPermille, t);
        }
    }

    static void drawBarTrack(Canvas &c, int x, int cy, int width, int permille) {
        const int bh = dp(14);
        c.fillRect(x, cy - 1, width, 3, rgba(255, 255, 255, 192));
        const int kx = x + width * permille / 1000;
        c.fillRect(kx - 3, cy - bh / 2 + 1, 6, bh - 2, rgb(0xff, 0x9a, 0x2e));
    }

    // ZoomBar row of Track A: label, dp(180) x dp(14) track + knob (6px wide, 2px inset), label, 12dp, 16sp text.
    static void drawBar(Canvas &c, const Gfx &g, int base, int lf, const char *l, const char *r, int permille, const char *txt) {
        const int bw = dp(180);
        const int tf = GF_OSD_26;
        int wl = g.textWidth(lf, l), wr = g.textWidth(lf, r);
        int wt = txt[0] ? g.textWidth(tf, txt) + dp(12) : 0;
        int total = wl + bw + wr + wt;
        int x = (PANEL_W - total) / 2;
        g.text(c, lf, x, base, l, kWhite); x += wl;
        drawBarTrack(c, x + 8, base - 9, bw - 16, permille);
        x += bw;
        g.text(c, lf, x, base, r, kWhite); x += wr;
        if (txt[0]) g.text(c, tf, x + dp(12), base, txt, kWhite);
    }

    // Shutter blackout: a short dark pulse over the live view right after a capture.
    void drawFlash(Canvas &c, const CameraModel &m, long now) {
        if (!m.lastCaptureMs()) return;
        long age = now - m.lastCaptureMs();
        if (age < 0 || age >= kFlashMs) return;
        c.fillRect(0, 0, PANEL_W, PANEL_H, rgba(0, 0, 0, (u8)(230 - 230 * age / kFlashMs)));
    }

    // Self-timer: large orange seconds in the middle (Track A: 96dp, #ff7a2e).
    void drawCountdown(Canvas &c, const Gfx &g, int sec) {
        char t[8]; snprintf(t, sizeof t, "%d", sec);
        g.textBig(c, GF_OSD_40, PANEL_W / 2, PANEL_H / 2 + 4, t, rgb(0xff, 0x7a, 0x2e), 4, 4, false);   // golden: no shadow on the countdown
    }

    // OsdIcons.Battery: stroked body (stroke = max(1.5, h/8)), nub 0.1w at 30..70% h, fill inset 1.6*stroke.
    // Bolt + orange lamp, as on the stock screen. The lamp blinks while the flash charges.
    // A solid arrow centred on (cx, cy); r = half its length.
    static void drawArrow(Canvas &c, int cx, int cy, int r, int dir) {
        const bool flat = dir == PANO_RIGHT || dir == PANO_LEFT;
        const int sign = dir == PANO_RIGHT || dir == PANO_DOWN ? 1 : -1;
        for (int i = -r; i <= r; i++) {                         // i runs tail -> tip
            const int half = i < 0 ? r * 2 / 5 : r - i;
            if (flat) c.fillRect(cx + sign * i, cy - half, 1, 2 * half + 1, kWhite);
            else      c.fillRect(cx - half, cy + sign * i, 2 * half + 1, 1, kWhite);
        }
    }
    static void centred(Canvas &c, const Gfx &g, int font, int y, const char *t) {
        g.text(c, font, (PANEL_W - g.textWidth(font, t)) / 2, y, t, kWhite);
    }
    static void drawPanoramaGuide(Canvas &c, const Gfx &g, const CameraState &s) {
        drawArrow(c, PANEL_W / 2, 214, 26, s.panoDir);
        c.fillRect(70, 268, PANEL_W - 140, 84, rgba(0, 0, 0, 150));
        centred(c, g, GF_UI_24, 302, "셔터 버튼을 누르고");
        centred(c, g, GF_UI_24, 336, "화살표 방향으로 움직이세요");
        g.text(c, GF_OSD_24, 262, 48, s.panoWide ? "WIDE" : "STD", kWhite);
    }
    // While the camera sweeps: the covered part of the track, the current frame and where to move.
    static void drawSweep(Canvas &c, const Gfx &g, const CameraState &s) {
        const bool flat = s.panoDir != PANO_UP && s.panoDir != PANO_DOWN;
        const bool back = s.panoDir == PANO_LEFT || s.panoDir == PANO_UP;
        const int len = flat ? 400 : 260, wide = 56, frame = flat ? 64 : 48;
        const int x0 = (PANEL_W - (flat ? len : wide)) / 2, y0 = flat ? 300 : 76;
        int at = (len - frame) * s.sweepPermille / 1000;
        if (back) at = len - frame - at;
        centred(c, g, GF_UI_26, 44, "파노라마 촬영 중");
        c.fillRect(x0, y0, flat ? len : wide, flat ? wide : len, rgba(0, 0, 0, 150));
        const int fx = flat ? x0 + at : x0, fy = flat ? y0 : y0 + at, fw = flat ? frame : wide, fh = flat ? wide : frame;
        const Color done = rgba(255, 255, 255, 90);
        if (flat) c.fillRect(back ? fx + fw : x0, y0, back ? x0 + len - fx - fw : fx - x0, wide, done);
        else      c.fillRect(x0, back ? fy + fh : y0, wide, back ? y0 + len - fy - fh : fy - y0, done);
        for (int i = 0; i < 3; i++) c.rectOutline(fx + i, fy + i, fw - 2 * i, fh - 2 * i, kWhite);
        const int ahead = 30;
        const int ax = flat ? (back ? fx - ahead : fx + fw + ahead) : x0 + wide / 2;
        const int ay = flat ? y0 + wide / 2 : (back ? fy - ahead : fy + fh + ahead);
        const int lead = flat ? (back ? ax - x0 : x0 + len - ax) : (back ? ay - y0 : y0 + len - ay);
        if (lead >= 18) drawArrow(c, ax, ay, 16, s.panoDir < 0 ? PANO_RIGHT : s.panoDir);
        c.fillRect(70, 372, PANEL_W - 140, 50, rgba(0, 0, 0, 150));
        centred(c, g, GF_UI_24, 405, "화살표 쪽으로 천천히 움직이세요");
    }

    // Panorama: a frame with the long sides bent inwards. Movie: a film frame with perforations.
    static void drawModeMark(Canvas &c, int x, int y, int mark) {
        const int w = 44, h = 34;
        if (mark == MODE_MARK_PANORAMA) {
            for (int i = 0; i < w; i++) {
                int d = 2 * i - (w - 1), bend = 7 - 7 * d * d / ((w - 1) * (w - 1));
                c.fillRect(x + i, y + bend, 1, 3, kWhite);
                c.fillRect(x + i, y + h - 3 - bend, 1, 3, kWhite);
            }
            c.fillRect(x, y, 3, h, kWhite); c.fillRect(x + w - 3, y, 3, h, kWhite);
            return;
        }
        for (int side = 0; side < 2; side++) {
            int sx = side ? x + w - 10 : x;
            c.fillRect(sx, y, 2, h, kWhite); c.fillRect(sx + 8, y, 2, h, kWhite);
            for (int i = 0; i < 5; i++) c.fillRect(sx, y + i * 8, 10, 2, kWhite);
        }
        c.fillRect(x + 10, y, w - 20, 2, kWhite); c.fillRect(x + 10, y + h - 2, w - 20, 2, kWhite);
    }

    static void drawFlashMark(Canvas &c, int x, int y, bool lamp) {
        for (int i = 0; i < 26; i++) {
            if (i < 13) c.fillRect(x + 8 - i * 8 / 13, y + i, 6, 1, kWhite);
            else        c.fillRect(x + 8 - (i - 13) * 8 / 13, y + i, 6 - (i - 13) / 3, 1, kWhite);
        }
        if (!lamp) return;
        static const int half[5] = { 5, 5, 4, 3, 2 };            // 10 x 10 disc
        for (int i = 0; i < 5; i++) { c.fillRect(x + 24 - half[i], y + 18 + i, 2 * half[i], 1, rgb(255, 140, 0)); c.fillRect(x + 24 - half[i], y + 17 - i, 2 * half[i], 1, rgb(255, 140, 0)); }
    }

    static void drawBattery(Canvas &c, int x, int y, int w, int h, int pct) {
        int st = h / 8; if (st < 2) st = 2;
        int nub = w / 10; if (nub < 2) nub = 2;
        int bw = w - nub;
        c.fillRect(x, y, bw, st, kWhite);                       // body outline
        c.fillRect(x, y + h - st, bw, st, kWhite);
        c.fillRect(x, y, st, h, kWhite);
        c.fillRect(x + bw - st, y, st, h, kWhite);
        c.fillRect(x + bw, y + h * 3 / 10, nub, h * 4 / 10, kWhite);
        int inset = (st * 16 + 5) / 10;
        Color f = pct <= 20 ? rgb(255, 64, 64) : kWhite;
        int fw = (bw - 2 * inset) * pct / 100;
        if (fw > 0) c.fillRect(x + inset, y + inset, fw, h - 2 * inset, f);
    }

    void drawDialGuide(Canvas &c, const Gfx &g, const CameraState &s, const CameraModel &m) {
        const Axis axis = static_cast<Axis>(activeAxis(s));
        if (!m.adjustable(axis)) return;
        const char *label = axis == AXIS_PROGRAM ? "P*" : axis == AXIS_APERTURE ? "Av" :
                            axis == AXIS_SHUTTER ? "Tv" : axis == AXIS_ISO ? "ISO" : "EV";
        const int cx = 34, cy = 392;
        for (int y = -10; y <= 10; ++y) {
            for (int x = -8; x <= 8; ++x) {
                const int distance = 4 * x * x + 3 * y * y;
                if (distance >= 120 && distance <= 280) c.setPixel(cx + x, cy + y, kWhite);
            }
        }
        g.text(c, GF_OSD_21, cx + 17, cy + 7, label, kWhite);
    }

    void drawBottom(Canvas &c, const Gfx &g, const CameraState &s, App &app) {
        const CameraModel &m = app.model();
        int act = activeAxis(s);
        const int base = 462;
        // text pieces
        char ss[24], ap[16], ev[16], iso[16];
        fmtShutter(s, ss, sizeof ss);
        if (s.apertureX100 > 0) {
            fmtAperture(s.apertureX100, ap, sizeof ap);
        } else ap[0] = 0;
        int evv = 0; bool hasEv = s.get(SET_EV, &evv);
        if (hasEv) fmtEv(evv, ev, sizeof ev); else ev[0] = 0;
        const bool metered = s.meteredMark != METERED_NONE;
        if (metered) {
            const int a = s.meteredTenths < 0 ? -s.meteredTenths : s.meteredTenths;
            ev[0] = 0;
            if (s.meteredMark != METERED_UNKNOWN)
                snprintf(ev, sizeof ev, "%s%d.%d", s.meteredTenths > 0 ? "+" : s.meteredTenths < 0 ? "-" : "\xc2\xb1", a / 10, a % 10);
        }
        int isov = 0; bool hasIso = s.get(SET_ISO, &isov);
        if (hasIso) { if (isov == 0) snprintf(iso, sizeof iso, "AUTO"); else snprintf(iso, sizeof iso, "%d", isov); }
        else iso[0] = 0;

        bool enS = m.adjustable(AXIS_SHUTTER), enA = m.adjustable(AXIS_APERTURE);
        bool enE = m.adjustable(AXIS_EV), enI = m.adjustable(AXIS_ISO);

        // Track A bottom row is a centred LinearLayout: shutter, 26dp, aperture, 26dp, [EV icon 6dp EV],
        // 26dp, ISO icon, 5dp, ISO value. The spacers stay even when a text is hidden (no aperture ->
        // a double gap), so the row geometry is reproduced exactly instead of closing the gaps.
        const int F = GF_OSD_40;
        const int gap = dp(26), padEv = dp(6), padIso = dp(5);
        int evIcon = ICON_S_16_DD_PARTS_OSD_ICON_EV, isoIcon = ICON_S_16_DD_PARTS_OSD_ICON_ISO;
        int evW = 0, isoW = 0, evH = 0, isoH = 0;
        bool icons = g.hasIcons();
        if (icons) { g.iconSize(evIcon, &evW, &evH); g.iconSize(isoIcon, &isoW, &isoH); }

        int wS = ss[0] ? g.textWidth(F, ss) : 0;
        int wA = ap[0] ? g.textWidth(F, ap) : 0;
        int tE = ev[0] ? g.textWidth(F, ev) : 0;
        const int mmW = metered ? g.textWidth(GF_OSD_26, "M.M.") : 0;
        int wE = metered ? mmW + padEv + tE : ev[0] ? tE + (icons ? evW + padEv : 0) : 0;
        int isoLabelW = icons ? isoW : g.textWidth(GF_OSD_26, "ISO");
        int wI = isoLabelW + padIso + (iso[0] ? g.textWidth(F, iso) : 0);
        int total = wS + gap + wA + gap + wE + gap + wI;
        int x = (PANEL_W - total) / 2 + 1;
        const int iconCy = base - 16;                  // compound drawable / ImageView centre

        if (wS) g.text(c, F, x, base, ss, color(act == AXIS_SHUTTER, enS));
        x += wS + gap;
        if (wA) g.text(c, F, x, base, ap, color(act == AXIS_APERTURE, enA));
        x += wA + gap;
        if (metered) {
            g.text(c, GF_OSD_26, x, base, "M.M.", kWhite);
            x += mmW + padEv;
            if (s.meteredMark != METERED_OVER || app.nowMs() / 625 % 2 == 0) g.text(c, F, x, base, ev, kWhite);
        } else if (wE) {
            if (icons) { g.icon(c, evIcon, x, iconCy - evH / 2, enE ? 255 : 90); x += evW + padEv; }
            g.text(c, F, x, base, ev, color(act == AXIS_EV, enE));
        }
        x += (wE ? tE : 0) + gap;
        if (icons) g.icon(c, isoIcon, x, iconCy - isoH / 2, enI ? 255 : 90);
        else g.text(c, GF_OSD_26, x, base, "ISO", color(act == AXIS_ISO, enI));
        x += isoLabelW + padIso;
        if (iso[0]) g.text(c, F, x, base, iso, color(act == AXIS_ISO, enI));
        if (m.busy()) {                              // async shift in flight (~2 s)
            c.fillRect(PANEL_W / 2 - 12, base + 8, 24, 3, kActive);
        }
    }

    static Color color(bool active, bool enabled) { return !enabled ? kDisabled : active ? kActive : kWhite; }

    static void put(Canvas &c, int x, int y, int w, int h, int r, int g, int b, int a) {
        for (int j = y < 0 ? 0 : y; j < y + h && j < PANEL_H; ++j)
            for (int i = x < 0 ? 0 : x; i < x + w && i < PANEL_W; ++i) {
                u8 *p = c.pixels() + (j * c.width() + i) * 4;
                p[0] = r; p[1] = g; p[2] = b; p[3] = a;
            }
    }
    // One corner: a horizontal and a vertical stroke that start at the corner point and run inwards.
    static void corner(Canvas &c, const AfFrame &f, int k, int inset, int lx, int ly, int tx, int ty, int grow, int r, int g, int b, int a) {
        const bool right = k & 1, low = k & 2;
        const int x = right ? f.x + f.w - inset - lx : f.x + inset, y = low ? f.y + f.h - inset - ty : f.y + inset;
        put(c, x - grow, y - grow, lx + 2 * grow, ty + 2 * grow, r, g, b, a);
        const int vx = right ? f.x + f.w - inset - tx : f.x + inset, vy = low ? f.y + f.h - inset - ly : f.y + inset;
        put(c, vx - grow, vy - grow, tx + 2 * grow, ly + 2 * grow, r, g, b, a);
    }
    // The focus mark of the stock view, measured: x offsets from the centre (23, 454.5) for each row.
    static void focusMark(Canvas &c, int kind) {
        static const signed char dot[9] = { 6, 6, 6, 6, 5, 5, 4, 3, 2 };
        static const signed char in[13][2] = { {9,11}, {9,11}, {9,10}, {9,10}, {9,10}, {9,10}, {8,10}, {8,9}, {7,9}, {6,8}, {5,7}, {5,7}, {6,6} };
        static const signed char outer[17][2] = { {13,14}, {13,14}, {13,14}, {13,14}, {13,14}, {13,14}, {12,14}, {12,13}, {12,13}, {11,13}, {11,12}, {10,12}, {9,11}, {8,10}, {7,10}, {7,9}, {7,8} };
        for (int pass = 0; pass < 2; ++pass) {               // a black edge of one pixel, then green
            const int e = pass ? 0 : 1, green = pass ? 0xDD : 0;
            for (int d = 0; d < 17; ++d)
                for (int low = 0; low < 2; ++low) {
                    const int y = (low ? 455 + d : 454 - d) - e, h = 1 + 2 * e;
                    if (kind == AF_MARK_DOT) {
                        if (d < 9) put(c, 23 - dot[d] - e, y, 2 * dot[d] + 1 + 2 * e, h, 0, green, 0, 255);
                        continue;
                    }
                    for (int side = -1; side <= 1; side += 2) {
                        wave(c, side, outer[d], y, e, h, green);
                        if (d < 13) wave(c, side, in[d], y, e, h, green);
                    }
                }
        }
    }
    static void wave(Canvas &c, int side, const signed char *r, int y, int e, int h, int green) {
        put(c, (side < 0 ? 23 - r[1] : 23 + r[0]) - e, y, r[1] - r[0] + 1 + 2 * e, h, 0, green, 0, 255);
    }

    // The AF frames of the stock view, corners only (focus/0004 s13).
    static void drawAfFrames(Canvas &c, const CameraState &s) {
        for (int i = 0; i < s.afFrameN; ++i) {
            const AfFrame &f = s.afFrames[i];
            if (f.kind == AF_MARK_DOT || f.kind == AF_MARK_WAVES) { focusMark(c, f.kind); continue; }
            for (int k = 0; k < 4; ++k) {
                if (f.kind == AF_FRAME_OK) {
                    corner(c, f, k, 2, 11, 14, 3, 4, 2, 0, 0, 0, 255);
                    corner(c, f, k, 2, 11, 14, 3, 4, 0, 0, 0xDD, 0, 255);
                } else if (f.kind == AF_FRAME_ZONE) {
                    corner(c, f, k, 1, 16, 16, 6, 6, 0, 0x77, 0x77, 0x77, 0x88);
                    corner(c, f, k, 2, 14, 14, 4, 4, 0, 0x22, 0x22, 0x22, 0xBB);
                } else {
                    corner(c, f, k, 2, 11, 14, 3, 4, 0, 0x22, 0x22, 0x22, 0xBB);
                }
            }
        }
    }

    // Smile Shutter: face icon for the sensitivity, level bar, and the release point (display/0016 s1).
    static void drawSmile(Canvas &c, const SmileMeter &m) {
        const int top = 146;                                // the stock has 137: below our AEL tag
        const Color face = rgb(221, 221, 221), frame = rgb(68, 68, 68);
        for (int i = 0; i < 2; i++) {                       // brackets
            int bx = i ? 43 : 10, ex = i ? 47 : 10;
            c.fillRect(ex, top - 42, 3, 34, face);
            c.fillRect(bx, top - 42, 7, 3, face); c.fillRect(bx, top - 11, 7, 3, face);
        }
        static const signed char kHalf[24] = { 4, 6, 8, 9, 10, 10, 11, 11, 12, 12, 12, 12, 12, 12, 12, 12, 11, 11, 10, 10, 9, 8, 6, 4 };
        const int cx = 30, fy = top - 37;
        for (int y = 0; y < 24; y++) c.fillRect(cx - kHalf[y], fy + y, kHalf[y] * 2, 1, face);
        const Color hole = rgb(0, 0, 0);
        c.fillRect(cx - 6, fy + 6, 3, 5, hole); c.fillRect(cx + 3, fy + 6, 3, 5, hole);
        for (int y = 0; y < (m.sensitivity + 1) * 2; y++) { // mouth: opens with the smile that is asked for
            int w = 8 - y - (m.sensitivity == 0 ? y * 2 : 0);
            c.fillRect(cx - w, fy + 14 + y, w * 2, 1, hole);
        }
        c.fillRect(20, top, 20, 226, frame);
        static const short kCell[5][2] = { { 182, 220 }, { 137, 176 }, { 93, 131 }, { 48, 87 }, { 4, 42 } };
        const Color on[5] = { rgb(204, 204, 187), rgb(221, 221, 136), rgb(221, 204, 85), rgb(221, 170, 34), rgb(255, 153, 51) };
        const int level = top + 222 - m.score * 218 / 100;
        for (int i = 0; i < 5; i++) {
            const int a = top + kCell[i][0], b = top + kCell[i][1] + 1, l = level < a ? a : level > b ? b : level;
            c.fillRect(23, a, 14, l - a, rgb(17, 17, 17));
            c.fillRect(23, l, 14, b - l, on[i]);
        }
        static const short kPoint[3] = { 134, 88, 45 };     // a cell border, not the height of the threshold
        for (int i = 0; i < 11; i++) c.fillRect(49 + i, top + kPoint[m.sensitivity] - i * 2 / 3, 1, i * 2 / 3 * 2 + 1, kWhite);
    }

    void drawFocusFrame(Canvas &c, const CameraState &s) {
        if (s.afFrameN >= 0) { drawAfFrames(c, s); return; }
        if (s.focusState == FOCUS_IDLE) return;
        // Track A FocusFrames: focused = green #3ecf6e, could not confirm = orange #ff9a2e.
        Color col = s.focusState == FOCUS_OK ? rgb(0x3e, 0xcf, 0x6e) : s.focusState == FOCUS_FAIL ? rgb(0xff, 0x9a, 0x2e) : kWhite;
        int w = 96, h = 72, x = (PANEL_W - w) / 2, y = (PANEL_H - h) / 2;
        Color dark = rgba(0, 0, 0, 150);
        c.rectOutline(x - 1, y - 1, w + 2, h + 2, dark);
        c.rectOutline(x + 1, y + 1, w - 2, h - 2, dark);
        c.rectOutline(x, y, w, h, col);
    }

    Target target_;
    long   lastUse_, zoomUntil_;
    int    zoomSeen_;                   // last bar position
    int    disp_;
    long   histogramAt_;
    long   infoAt_;                     // all-info display: last read of the menu values
    const char *info_[DETAIL_PANELS][INFO_ROWS];
    bool   histogramVisible_;
    long   exposureGuideUntil_;
    long   noticeFrom_;                 // start notice: first frame on the panel, -1 = not yet
    bool   noticeSync_, noticeOver_;    // settings were still loading / shown, never again
    unsigned histogram_[LUMA_HISTOGRAM_BINS];
    bool   qbOpen_;     // quick bar (DOWN) is showing
    int    qbSel_;      // selected quick-bar slot
    bool fnOpen_;
    int fnSel_, fnItem_, fnOption_, fnColumn_;
    bool fnError_, fnApplyUnconfirmed_;
    long fnStamp_;
    int fnValues_[FN_COUNT], fnAvail_[FN_COUNT];
    FnRailState fnRailState_;
    FnPendingReadback fnPending_;
    bool pickerFromMenu_;
    int    modal_;      // ModalKind: mode / drive picker (MOD_NONE = closed)
    bool   gridFromMenu_; // mode grid opened by the menu row: a cancel goes back to the menu
    int    modalSel_;   // mode grid: selected index into kModeOrder
    int    dSel_, tSel_, dCol_;
    bool   driveError_;   // drive picker: drive row, timer row, active column (0=drive,1=timer)
};

} // namespace

Screen *createShootingScreen() { return new ShootingScreen(); }

Screen *createShootingSettingPicker(App &app, int item) {
    if (item < 0 || item >= MENU_ITEMS) return 0;
    const int group = kMenuItems[item].group;
    if (group != 7 && group != 187) return 0;
    ShootingScreen *screen = new ShootingScreen();
    screen->openMenuPicker(app, item);
    return screen;
}

const char *shootModeLabel(const CameraState &s) {
    int v = 0;
    return s.get(SET_EXPOSURE_MODE, &v) ? modeLabelKo(ShootingScreen::currentPick(s)) : 0;
}

} // namespace uicore
