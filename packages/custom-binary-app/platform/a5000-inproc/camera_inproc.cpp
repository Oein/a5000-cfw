// a5000 in-process CameraControl adapter (route (b)).
//
// Reads live engine state through the stock in-process path getModelInfo(
// "model/CAMERA", selector, out) -> ParamList::get(out, id) (TRACKB_INPROCESS.md
// §13/§16; param 0x12C = shooting mode is the one empirically read in-process),
// and SETs via the global CmnViewProcessDataMgr vtable (§18, image aspect, guarded,
// visible + reversible).  SDCom (0x1002) is blocked in-guest (ret -5), so this uses
// the in-process engine path exclusively.
//
// IMPORTANT (honesty): the raw model/CAMERA param ids and value encodings are a
// DIFFERENT namespace from uicore's catalog "A-side" values (the model-param <->
// catalog "R1 conversion table" is the documented remaining RE, NATIVE_PORT_PLAN
// §7-2 / M2).  Only 0x12C is proven in-process.  So readState() exercises and LOGS
// the live getModelInfo path (proving the in-process read works from this backend),
// and renders the shooting OSD from a representative, fully-formed CameraState.
// Each live value that becomes mappable can be dropped in here with zero UI change.
#include "uicore/platform.h"
#include "uicore/keymap_shoot.h"
#include "uicore/custom_keys.h"
#include "uicore/camera_state.h"
#include "uicore/catalog.h"
#include "uicore/menu_gen.h"
#include "uicore/apply.h"
#include "uicore/log.h"
#include "playback_ops.h"
#include "stock_ops.h"
#include "cautions.h"
#include "capture_hold.h"
#include "app_ops.h"
#include "link_ops.h"
#include "wireless_ops.h"
#include "engine.h"
#include "resync.h"
#include "emunand_session.h"
#include "af_frames.h"
#include <unistd.h>
#include <fcntl.h>
#include <stdint.h>
#include <sys/mman.h>
#include <pthread.h>
#include <string.h>
#include <time.h>

using namespace uicore;

// Menu app-launch / action executor (actions_inproc.cpp -- kept out of this settings file).
namespace a5kinproc { int runSystemAction(Engine *eng, int kind, const char *arg); }
// Shutter press/release edges observed by the createEvent hook (display_rigel.cpp).
namespace a5kinproc { unsigned shutterEdgeCount(); unsigned zoomLeverCount(); }
namespace a5kinproc { bool handToStock_active(); }   // display_rigel.cpp

// SdcomClient (engine.h) crash-guard statics -- defined exactly once (this is the
// only TU that instantiates the client). Brick-0: disconnect on fatal signal.
namespace a5kinproc {
    SdcomClient *SdcomClient::s_active = 0;
    struct sigaction SdcomClient::s_old[3];
    const int SdcomClient::s_sig[3] = { SIGSEGV, SIGABRT, SIGTERM };
    bool SdcomClient::s_installed = false;
}

namespace {

// libObj BackupManager::Bkup_Read(int propId, void *buf) @0x345A5A (dynsym
// _ZN13BackupManager9Bkup_ReadEiPv, Thumb). Returns 0 on success. READ ONLY -- the store
// consistency check below never writes Backup.
static const unsigned long OFF_Bkup_Read = 0x345A5A;
static const unsigned long OFF_Bkup_Write = 0x345A2C;   // BackupManager::Bkup_Write(id, const void *)

// model/CAMERA param 0x12C carries the engine "s_exposureMode" D value (NOT the
// uicore A-side value). Map it to uicore SET_EXPOSURE_MODE (app/docs/
// settings_sdcom_map.tsv "SD s_exposureMode D=" column <-> kVals_EXPOSURE_MODE).
// a5k-supported modes only; unknown D -> AUTO. (D=11 = landscape = the stock boot
// mode, whose mountain icon the live OSD then reproduces.)
static int modeDtoUicore(int d) {
    switch (d) {
        case 1:  return 16;  // program-auto (P)
        case 2:  return 18;  // aperture-priority (A)
        case 3:  return 17;  // shutter-speed (S)
        case 4:  return 19;  // manual-exposure (M)
        case 6:  return 0;   // auto / iAuto
        case 9:  return 2;   // portrait
        case 11: return 3;   // landscape
        case 12: return 4;   // night
        case 13: return 5;   // night-portrait
        case 14: return 9;   // sunset
        case 16: return 12;  // sports / action
        case 19: return 23;  // hand-held twilight
        case 20: return 24;  // anti motion blur
        case 31: return 31;  // macro
        default: return 0;   // unknown -> AUTO (logged raw)
    }
}


// ---- live-read decode tables (re/scalar/osd_model_params.md, cross-checked by
//      the runtime group/param dump emulator/tools/mdlscan_so.c, 2026-11-16) ------
//
// Two live in-process read namespaces, both reached through the global singletons
// camera_inproc already holds (no live view object needed):
//   * PATH A = Engine::readModelParam("model/CAMERA", selector, paramId)  (0x12C pattern)
//   * PATH B = Engine::cvpdmGroupRead(eventId, &raw)  -- the CmnViewProcessDataMgr
//              singleton getParameter(eventId) the stock Wrapper getters use.
// PATH B returns the *raw* value; the stock OSD renders the *wrapper* value its
// Wrapper getter computes from raw. We replicate those (decompile-PROVEN) raw->wrapper
// conversions, then map wrapper -> uicore catalog value.

// model/CAMERA READ selectors (osd_model_params.md §1): the selector is a small
// group number that differs per param (TRACKB_INPROCESS §16.2).
enum {
    SEL_MODE     = 15,   // 0x12B/0x12C capture mode    (PATH A)
    SEL_WB       = 19,   // 0x138 WB preset             (PATH A) WrapperWhiteBalance
    SEL_APERTURE = 52,   // 0x1B5 F*100, 0x27E valid    (PATH A)
    SEL_SHUTTER  = 53,   // 0x1B8 num / 0x1B9 den, 0x27F valid (PATH A) WrapperShutterSpeed
    SEL_METERED  = 47,   // 0x19D 0 = valid, 1 = no value; 0x19F value; 0x1A0 2 = half steps (PATH A) ACT_IconExposureCompensation
    SEL_AELOCK   = 66,   // 0x1E2 metering state, 1 or 3 = not locked (PATH A, stock AEL icon)
    SEL_PSHIFT   = 87,   // 0x1B2 1 = program shift on, 0 = off (PATH A)
    SEL_ISO      = 72,   // 0x1F4 cur / 0x1F5 autoMin / 0x1F6 autoMax (PATH A) WrapperIso
};
// model/STILL_REC READ selectors ("@M00F" in the stock widgets).
enum {
    SEL_STILLREMAIN = 7, // 0x10A shots, 0x1FB ==1 valid ACT_LabelStillRemain
    SEL_LENSFOCUS   = 18, // 0x1E1 0 / 1 = no focus distance bar ACT_BarFocus_MF
    SEL_FLASHMODE   = 40, // 0x1AA 0 auto, 2 off ACT_IconFlashEmission
    SEL_FLASHPOPUP  = 41, // 0x1AB 0 = raised
    SEL_FLASHCHARGE = 42, // 0x1AC 0 done, 1 charging
    SEL_FLASHAUTO   = 43, // 0x1AD 0 = auto will fire
};
// CmnViewProcessDataMgr eventIds (= cvpdmGroupRead group) used by the OSD.
enum {
    EV_IMAGEQUAL = 2,    // storage-fmt
    EV_DRIVE     = 7,
    EV_FOCUSMODE = 13,
    EV_EXPCOMP   = 20,
    EV_FOCUSDIST = 88,   // ACT_BarFocus_MF
    EV_METERAREA = 43,   // 0x195 4 = spot circle ACT_IconSpotMeteringArea
    EV_METERING  = 22,
    EV_GRID_LINE = 49,
    EV_AIRPLANE_MODE = 181,
    EV_LIVE_VIEW_DISPLAY = 56,
    EV_EXPOSURE_GUIDE = 215,
    EV_FOCUSAREA = 187,  // WrapperFocusArea::getFocusArea (0x21F412): vtable[3](mgr,187,&raw)
};

// WrapperFocusMode::getFocusMode conversion sub_21F666 (raw -> WRAPPER_FOCUS_MODE,
// decompile-PROVEN). default 7 = invalid. [osd_model_params.md §2.3]
static int wrapFocus(int raw) {
    switch (raw) { case 0: return 2; case 1: return 3; case 2: return 4;
                   case 3: return 5; case 4: return 6; case 6: return 1; default: return 7; }
}
// WrapperMeteringMode conversion sub_2219DE (raw -> WRAPPER_METERING_MODE). default 4.
static int wrapMeter(int raw) {
    switch (raw) { case 0: case 2: return 1; case 1: return 2; case 4: return 3; default: return 4; }
}

// FOCUS AREA: WrapperFocusArea::getFocusArea (viewUnified2 0x21F412) reads the
// CmnViewProcessDataMgr singleton via vtable[3](mgr, eventId 187, &raw) -- the exact
// same read path cvpdmGroupRead uses -- then converts raw->WRAPPER_FOCUS_AREA through
// sub_21F334. Both the read slot (vtable off 12) and the conversion table are
// DISASSEMBLY-PROVEN here (arm-none-eabi-objdump of the stock .so, 2026-11-17):
//   non-flex (the area-TYPE read, flags [this+4]==[this+5]==0): tbb table ->
//     raw 0->7 1->9 2->10 3->11 4->12 5->13 6->8 ; raw>6 -> fail (wrapper stays 15).
//   (flex coordinate read uses eventId 188 + a different conv; not needed for the OSD
//    area-type indicator -- getFocusArea's a4==0 path takes eventId 187.)
// default 15 = invalid. wrapper 7=Wide 9=Zone 10=Center 11=FlexSpot (the a5000 four
// area types) 8/12/13 = expand/semi variants.
static int wrapFocusArea(int raw) {
    switch (raw) { case 0: return 7; case 1: return 9; case 2: return 10; case 3: return 11;
                   case 4: return 12; case 5: return 13; case 6: return 8; default: return 15; }
}
// raw(eventId 187) -> uicore kVals_FOCUS_AREA A-side {multi0,center1,flex-spot3,spot5,
// local6,wide11}. The a5000 menu area types map Wide/Zone/Center/FlexSpot = raw 0/1/2/3.
// Name-literal mapping (Wide->wide, Center->center, FlexSpot->flex-spot); Zone has no
// uicore entry so it folds to multi, and the expand/semi variants (raw 4-6) fold to
// flex-spot. wrapper->label is LIKELY (no device to pin wide-vs-multi); returns -1 to
// leave SET_FOCUS_AREA unset (no fabrication) on an unknown/invalid raw. [?]
// menu/0012: CORRECTED to the stock menu values of group 187 (settings tree AfAreaContrastdetectAF
// field 15, MEASURED in menu/0011: stock Zone -> 6, stock Center -> 1): Wide 0, Center 1, Flexible
// Spot 3, Zone 6. (The old table assumed 0/1/2/3 = Wide/Zone/Center/Flex and wrote Center as 2.)
static int focusAreaRawToUi(int raw) {
    switch (raw) {
        case 0:  return 11;   // Wide          -> wide
        case 6:  return 0;    // Zone          -> multi (uicore has no "zone"; the OSD shows the zone glyph for multi)
        case 1:  return 1;    // Center        -> center
        case 3:  return 3;    // Flexible Spot -> flex-spot
        default: return -1;   // unknown/invalid -> leave unset, log raw
    }
}
// INVERSE of focusAreaRawToUi (uicore kVals_FOCUS_AREA A-side -> eventId-187 raw). Used by
// the SET path (setSetting SET_FOCUS_AREA). Canonical inverse of the injective entries only:
//   wide11->0 multi0->1 center1->2 flex-spot3->3. uicore spot(5)/local(6) have NO engine-area
//   raw in focusAreaRawToUi, so they return -1 (reject, no fabrication). Group 187 is the SAME
//   singleton read slot the OSD already reads (EV_FOCUSAREA), so a round-trip is emulator-provable
//   even though the wide-vs-multi label is [?]. [V emulator group-route] / semantic [?].
static int focusAreaUiToRaw(int ui) {
    switch (ui) { case 11: return 0; case 0: return 6; case 1: return 1; case 3: return 3;
                  default: return -1; }   // spot/local/unknown -> no route (honest)
}

// ---- focus/drive/WB decode tables (RE 2026-11-16) ------------------------------
//
// Cross-RE anchor: for the PATH-B getters the CmnViewProcessDataMgr raw value EQUALS
// the stock menu "value" field (re/settings/settings_tree.txt `14=`/`15=`), confirmed
// against both the decompiled Wrapper raw->wrapper switch AND the real-device data point
// (focus MF = raw 6). So we decode the raw directly to a uicore catalog value -- no need
// for the WrapperXxx icon-remap layer.

// FOCUS MODE: eventId 13 raw == settings_tree FocusMode `14=`:
//   0=AF-S(Single) 1=AF-A(Auto) 2=AF-C(Cont) 3=AF-Z(Adv.Cont) 4=DMF 5=SemiManual(MF) 6=MF.
// Device-PROVEN: MF = raw 6 (and sub_21F666 would map it to wrapper 1 -- the old code then
// mislabelled wrapper 1 as "AF-S", the bug being fixed here). uicore split: SET_FOCUS_MODE
// {auto0,manual6,dmf10} + SET_AF_MODE {af-s1,af-c2}. (focusMode, afMode) out-params:
static void focusRawToUi(int raw, int *fmode, int *afmode) {
    switch (raw) {
        case 0: *fmode = 0;  *afmode = 1; break;   // AF-S                 PROVEN (settings 14=0)
        case 1: *fmode = 0;  *afmode = 1; break;   // AF-A -> af-s         [?] no AF-A in uicore catalog
        case 2: *fmode = 0;  *afmode = 2; break;   // AF-C                 PROVEN (settings 14=2)
        case 3: *fmode = 0;  *afmode = 2; break;   // AF-Z (adv.cont)->af-c [?]
        case 4: *fmode = 10; *afmode = 1; break;   // DMF                  PROVEN (settings 14=4)
        case 5: *fmode = 6;  *afmode = 1; break;   // SemiManual (MF)      PROVEN (settings 14=5)
        case 6: *fmode = 6;  *afmode = 1; break;   // MF                   PROVEN device (settings 14=6)
        default:*fmode = 0;  *afmode = 1; break;   // fallback AF-S
    }
}

// INVERSE of focusRawToUi: (uicore SET_FOCUS_MODE, SET_AF_MODE) -> engine eventId-13 raw.
// Used by the focus-mode SET path (setSetting below). The combined engine focus value is
// a single enum (settings_tree FocusMode `14=`): 0=AF-S 2=AF-C 4=DMF 6=MF. uicore splits
// it across SET_FOCUS_MODE {auto0,manual6,dmf10} + SET_AF_MODE {af-s1,af-c2}; recombine:
static int focusUiToRaw(int fmode, int afmode) {
    if (fmode == 6)  return 6;                    // MF
    if (fmode == 10) return 4;                    // DMF
    return (afmode == 2) ? 2 : 0;                 // auto AF: af-c -> raw2, else af-s -> raw0
}

// INVERSE of driveRawToUi (uicore SET_DRIVE value -> engine eventId-7 raw). The eventId-7
// raw IS the engine drive code = settings_tree DriveMode `15=` (single=0 continuous=1
// speed-priority-cont=4 cont-bracket=12), cross-checked against the WrapperDriveMode icon
// remap meaningful-input cases (sub_21DAD4). uicore SET_DRIVE {single0,burst1,bracket2,
// spd-prior-burst3}. Self-timer is a SEPARATE uicore setting (app-local, item 11) and not
// carried in eventId 7, so it is not combined here. Returns -1 to leave the write unmade on
// an unknown value (no fabrication). bracket raw12 = continuous-bracket [?] (vs single-
// bracket raw22); the read side folds both to bracket, so this round-trips to "bracket".
static int driveUiToRaw(int drive) {
    switch (drive) { case 0: return 0; case 1: return 1; case 2: return 12; case 3: return 4; default: return -1; }
}

// WRAPPER_ISO -> ISO integer (re/osd/shooting_osd_full.md §1-A full-stop + §1-B 1/3-stop
// ladders). raw->wrapper is decompile-PROVEN (isoRawToWrapper / WrapperIso 0x220140); the
// wrapper->number mapping is LIKELY (standard a5000 ISO ladder, anchored wrap2=ISO100 and
// the 1/3-stop resId 451..481 = 1:1 atlas sequence). Returns the ISO integer, or 0 for
// AUTO/unknown (wrapper 15 or 79 = AUTO; out-of-table = 0 -> caller leaves it AUTO/unset).
// DEVICE-PREFERRED refinement: SDCom isoGain (camera_param 269) gives the exact integer
// directly, but in-guest SDCom is blocked (ret -5), so this ladder is the in-process path.
static int isoWrapperToNumber(int wrap) {
    // §1-A full-stop branch: wrapper 2..14 (raw 0x3A..0x48).
    static const int kFull[13] = { 100, 200, 400, 800, 1600, 3200, 6400, 12800,
                                   16000, 25600, 32000, 40000, 51200 };   // index = wrap-2
    if (wrap >= 2 && wrap <= 14) return kFull[wrap - 2];
    // §1-B 1/3-stop branch: wrapper 48..78 (raw 8..38, wrapper = raw+40).
    static const int kThird[31] = { 100, 125, 160, 200, 250, 320, 400, 500, 640, 800,
                                    1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6400, 8000,
                                    10000, 12800, 16000, 20000, 25600, 32000, 40000, 51200, 64000, 80000,
                                    102400 };                             // index = wrap-48
    if (wrap >= 48 && wrap <= 78) return kThird[wrap - 48];
    return 0;                                                             // AUTO / unknown
}

// White balance mode: model/CAMERA (@M00B), selector 19, parameter 0x138.
// The stock shooting icon uses modes 11–13 for custom WB and 14 for Kelvin (display/0016).
static const int kWbColorTemp = 14;

static int wbRawToUi(int raw) {
    switch (raw) {
        case 0:  return 0;    // auto (AWB)
        case 1:  return 4;    // daylight
        case 2:  return 7;    // shade
        case 3:  return 5;    // cloudy-daylight
        case 4:  return 1;    // incandescent
        case 5:  return 3;    // fluorescent warm-white
        case 6:  return 8;    // fluorescent cool-white
        case 7:  return 9;    // fluorescent day-white
        case 8:  return 10;   // fluorescent daylight
        case 9:  return 11;   // flash
        case 10: return 16;   // underwater-auto
        case 18: return 16;   // underwater-auto, a5000
        case kWbColorTemp: return 15;
        case 11: case 12: case 13: return 14;
        default: return -1;   // unknown -> leave unset, log raw
    }
}
// The stock White Balance list (group 23) has its own option IDs (menu/0012).
static int wbUiToGroupOption(int ui) {
    switch (ui) {
        case 0:  return 0;    // auto (AWB)
        case 4:  return 1;    // daylight
        case 7:  return 2;    // shade
        case 5:  return 3;    // cloudy-daylight
        case 1:  return 4;    // incandescent
        case 3:  return 5;    // warm-fluorescent
        case 8:  return 6;    // fluorescent cool-white
        case 9:  return 7;    // fluorescent day-white
        case 10: return 8;    // fluorescent daylight
        case 11: return 9;    // flash
        case 16: return 10;   // underwater-auto
        case 15: return 11;   // color-temp / filter
        case 14: return 13;   // custom
        default: return -1;
    }
}

// DRIVE / SELF-TIMER: CmnViewProcessDataMgr eventId 7 raw == settings_tree DriveMode `15=`:
//   0=single 1=continuous 4=spd-priority-cont 5=self-timer 10=self-portrait 12=cont-bracket
//   22=single-bracket 32=WB-bracket 34=DRO-bracket 36=remote. CROSS-CHECKED two ways:
//   (1) the raw==menu-value pattern is device-PROVEN on focus (MF=raw6=FocusMode 14=6); and
//   (2) these exact raws are precisely the "meaningful" input cases of the WrapperDriveMode
//   icon remap sub_21DAD4 (input 0,1,4,5,10,12,22,32,34,36 -> icon idx 1,2,6,8,14,17,32,47,
//   50,52), so the eventId-7 raw IS the engine drive code = the menu value. The wrapper
//   (sub_21DAD4 output) is not needed. uicore SET_DRIVE {single0,burst1,bracket2,spd-prior-burst3},
//   SET_SELF_TIMER {10,2,0}. The raw carries the variant too (self-timer length, bracket step):
//   CameraState::driveRaw keeps it for the OSD.
static void driveRawToUi(int raw, int *drive, int *selftimer) {
    *drive = 0; *selftimer = 0;
    switch (raw) {
        case 0:  *drive = 0; break;                  // single              PROVEN
        case 1:  *drive = 1; break;                  // continuous/burst    PROVEN
        case 2: case 3: *drive = 1; break;           // continuous Hi/Lo    [?]
        case 4:  *drive = 3; break;                  // speed-priority cont PROVEN
        case 5:  *selftimer = 10; break;             // self-timer 10 s     PROVEN (menu/0012 s9)
        case 6:  *selftimer = 2; break;              // self-timer 2 s      PROVEN
        case 7: case 8: *selftimer = 10; break;      // self-timer 10 s, 3 / 5 pictures  PROVEN
        case 10: *drive = 0; break;                  // self-portrait -> single
        case 36: *drive = 0; break;                  // remote -> single
        default: *drive = raw >= 12 && raw <= 35 ? 2 : 0; break;   // brackets: cont. 12-21, single 22-31, WB 32-33, DRO 34-35
    }
}

// ISO: model/CAMERA(@M00B) sel 72 paramId 0x1F4 raw -> WRAPPER_ISO. The raw is an
// ASCII-coded enum (NOT the stock menu `14=` value, which is a separate namespace --
// verified), decompile-PROVEN from WrapperIso::getIso (viewUnified2 0x220140):
//   ascii branch raw 0x3A..0x45 -> wrapper 2..13, raw 0x48 -> 14;
//   int   branch raw 8..36       -> wrapper 48..76 (wrapper = raw+40);
//   anything else -> wrapper 79 = AUTO (the getter's *a3 default).
// Returns 79 for AUTO/invalid, else the WRAPPER_ISO (>=2).
static int isoRawToWrapper(int raw) {
    if (raw >= 0x3A && raw <= 0x45) return raw - 0x38;   // 0x3A->2 .. 0x45->13
    if (raw == 0x48)                return 14;           // 'H' extended
    if (raw >= 8 && raw <= 36)      return raw + 40;     // 8->48 .. 36->76
    return 79;                                           // AUTO / invalid
}
// WRAPPER_ISO -> OSD numeric STRING resource id (dword_376348[wrapper-2], viewUnified2
// 0x16D21C); -1 when none. This is a *resource id*, NOT the ISO integer -- the
// resource-id -> "ISO nnn" string table is a separate OSD string namespace that needs
// an AE-active device dump to pin. For LOG ONLY, so a device capture of raw+wrapper+resId
// against a known ISO immediately reveals the ladder. (The main still group, wrapper
// 2,4..11 -> resId 168..176, is 9 consecutive ISOs; coordinator captures the numbers.)
static int isoWrapperToResId(int wrap) {
    static const int kIsoResId[68] = {   // index = wrapper-2 (wrapper 2..69)
        168, -1,169,170,171,172,173,174,175,176, -1, -1, -1, 25, -1, -1, -1, -1,
        254,255,256,257,258,259,260, -1, -1, -1, -1, -1, -1, -1, -1, -1,261,262,
        263,264,265,266,267, -1, -1, -1, -1, -1, -1, -1, 26, 27, 28, -1, 29, -1,
        -1, 30, -1, -1, 31, -1, -1, 32, -1, -1, 33, -1, -1, 34 };
    int i = wrap - 2;
    if (i < 0 || i >= 68) return -1;
    return kIsoResId[i];
}

// ---- menu rows -> engine (docs/RE/menu/0012) ------------------------------------------------
// Every ENUM row of the menu (menu_gen.cpp, generated from uicore/tools/a5000_menu.py) is one stock
// item: its CmnViewProcessDataMgr group and, per option, the engine value the stock menu gives that
// group. Applying writes it through the group (= the stock Element's setValue, the code the stock
// menu runs for the item) and reads it back. The only row whose value needs the live state is the
// image size: the engine raw is the size class plus the base of the current aspect (MEASURED in the
// emulator: the a5000 Element accepts only the 20M-sensor raws of the current aspect --
// 3:2 L20M=21 M10M=22 S5.0M=23, 16:9 L17M=24 M8.4M=25 S4.2M=26 -- and refuses the others).
static int imageSizeBase(int aspectRaw) { return aspectRaw == 1 ? 24 : aspectRaw == 0 ? 21 : -1; }
static bool isKey(int item, const char *key) {
    return item >= 0 && item < MENU_ITEMS && !strcmp(kMenuItems[item].key, key);
}

// ---- stock settings store (backup.ko RAM image -> /setting/Backup.bin) -------------------------
// MEASURED (emulator, docs/RE/settings/0004): a CVPDM group write runs the stock
// CmnViewProcessDataElementCustom*::setValue -- the very code the stock menu runs for the same
// item (settings_tree `13=` eventId == group). That code updates the engine AND writes the
// setting's Backup properties itself (WrapperSettingUtil::writeBackup, or the engine model's
// backup-bound parameters), and backup's suspend saves them at power-off. So a menu change made
// through our UI already reaches the store exactly as a stock change does; we NEVER write Backup.
//
// What the two tables below add (brick policy, CLAUDE.md s1):
//   * WHITELIST (kStoreGroups): we only drive a CVPDM group whose stock Backup footprint is
//     established as subsystem-0x107 menu properties: MEASURED in the emulator (backup.ko RAM
//     image diff around each write), or -- where the emulator cannot exercise the Element (no
//     lens / inhibited) -- by a STATIC scan of the Element's writeBackup/Bkup_Write literals.
//     Any other group is refused before anything is written.
//   * CONSISTENCY (kStoreExpect): for values whose stored bytes were measured, the store is read
//     back (BackupManager::Bkup_Read, read-only) after a successful engine read-back and compared
//     with what the stock code stored for that value. Checked asynchronously (a stock write can
//     take > 4 s to reach the RAM image); a mismatch is logged and left alone (stock behaviour).
// NOTE: most of these properties are NOT in the static "173 menu-written 0x107" list
// (packages/data/re/backup/whitelist): that list was derived from literal Bkup_Write call
// sites only, and misses the engine-model writes (e.g. 0x01070013 file format) and the
// table-driven "Normal" Elements (e.g. 0x010706DB is in it, 0x01070150 is not). The measured
// stock-menu footprint (stock MENU change -> same RAM diff, docs/RE/settings/0004) is the truth.
struct StoreExpect { short group; short raw; unsigned propId; unsigned char len; unsigned char b[4]; };
static const StoreExpect kStoreExpect[] = {
    // image aspect (group 1): file aspect 0x01070012 (01 = 3:2, 02 = 16:9). The stock Element also
    // rewrites the flexible-spot position 0x010708DC on a change; not value-determined -> not checked.
    { 1, 0, 0x01070012, 1, { 0x01 } },
    { 1, 1, 0x01070012, 1, { 0x02 } },
    // image size (group 0): size class 0x01070015 (00 L, 01 M, 02 S) for both aspects' raws.
    { 0, 21, 0x01070015, 1, { 0x00 } }, { 0, 24, 0x01070015, 1, { 0x00 } },
    { 0, 22, 0x01070015, 1, { 0x01 } }, { 0, 25, 0x01070015, 1, { 0x01 } },
    { 0, 23, 0x01070015, 1, { 0x02 } }, { 0, 26, 0x01070015, 1, { 0x02 } },
    // quality (group 2): file format 0x01070013 (00 JPEG, 01 RAW, 02 RAW+J) + JPEG grade 0x01070014
    // (01 Fine, 00 Std), mirrored by the Element into 0x01070AA9 / 0x01070AAA.
    { 2, 0, 0x01070013, 1, { 0x01 } }, { 2, 0, 0x01070014, 1, { 0x01 } }, { 2, 0, 0x01070AA9, 1, { 0x01 } }, { 2, 0, 0x01070AAA, 1, { 0x01 } },
    { 2, 1, 0x01070013, 1, { 0x02 } }, { 2, 1, 0x01070014, 1, { 0x01 } }, { 2, 1, 0x01070AA9, 1, { 0x02 } }, { 2, 1, 0x01070AAA, 1, { 0x01 } },
    { 2, 3, 0x01070013, 1, { 0x00 } }, { 2, 3, 0x01070014, 1, { 0x01 } }, { 2, 3, 0x01070AA9, 1, { 0x00 } }, { 2, 3, 0x01070AAA, 1, { 0x01 } },
    { 2, 4, 0x01070013, 1, { 0x00 } }, { 2, 4, 0x01070014, 1, { 0x00 } }, { 2, 4, 0x01070AA9, 1, { 0x00 } }, { 2, 4, 0x01070AAA, 1, { 0x00 } },
    // grid line (group 49): 0x010706DB (00 off, 01 rule of 3rds, 02 square, 03 diag+square).
    { 49, 3, 0x010706DB, 1, { 0x00 } }, { 49, 0, 0x010706DB, 1, { 0x01 } },
    { 49, 1, 0x010706DB, 1, { 0x02 } }, { 49, 2, 0x010706DB, 1, { 0x03 } },
    // monitor brightness (group 120): auto flag 0x01070091, sunny-weather flag 0x010706C8 (4 B each).
    { 120, 0, 0x01070091, 4, { 0x01, 0, 0, 0 } },
    { 120, 1, 0x01070091, 4, { 0x00, 0, 0, 0 } }, { 120, 1, 0x010706C8, 4, { 0x00, 0, 0, 0 } },
    { 120, 2, 0x010706C8, 4, { 0x01, 0, 0, 0 } },
    // red-eye reduction (group 12): 0x01070052 (01 on, 02 off).
    { 12, 0, 0x01070052, 1, { 0x01 } }, { 12, 1, 0x01070052, 1, { 0x02 } },
    // colour space (group 41): 0x01070150 (00 sRGB, 01 AdobeRGB).
    { 41, 0, 0x01070150, 1, { 0x00 } }, { 41, 1, 0x01070150, 1, { 0x01 } },
    // flash compensation (group 9): 0x01070152, measured raws only.
    { 9, 0, 0x01070152, 1, { 0x09 } }, { 9, 3, 0x01070152, 1, { 0x06 } }, { 9, 9, 0x01070152, 1, { 0x00 } },
    // exposure compensation (group 20): 0x010700B8 + 0x01070C7F, measured raws only.
    { 20, 15, 0x010700B8, 1, { 0x00 } }, { 20, 15, 0x01070C7F, 1, { 0x00 } },
    { 20, 16, 0x010700B8, 1, { 0xFF } }, { 20, 16, 0x01070C7F, 1, { 0xFF } },
    { 20, 18, 0x010700B8, 1, { 0xFD } }, { 20, 18, 0x01070C7F, 1, { 0xFD } },
    // DRO/auto HDR (group 24): 0x01070104 for the measured raws (off, first two DRO raws).
    { 24, 0, 0x01070104, 1, { 0x00 } }, { 24, 1, 0x01070104, 1, { 0x01 } }, { 24, 2, 0x01070104, 1, { 0x02 } },
    // drive mode (group 7): 0x01070103, measured raws.
    { 7, 0, 0x01070103, 1, { 0x00 } }, { 7, 1, 0x01070103, 1, { 0x01 } }, { 7, 4, 0x01070103, 1, { 0x04 } },
    // focus area (group 187): 0x01070002 (raw + 1), measured raws.
    { 187, 0, 0x01070002, 1, { 0x01 } }, { 187, 1, 0x01070002, 1, { 0x02 } },
    // movie wind noise reduction (group 46): 0x01070144 (4 B; 01 = raw 0, 00 = raw 1).
    { 46, 0, 0x01070144, 4, { 0x01, 0, 0, 0 } }, { 46, 1, 0x01070144, 4, { 0x00, 0, 0, 0 } },    // menu/0012: the stock menu footprints MEASURED in docs/RE/menu/0011 s5 (stock change -> backup.ko RAM
    // image diff), one value per item; value-independent side writes are not listed.
    { 5, 0, 0x01070087, 1, { 0x03 } },
    { 6, 0, 0x010700A1, 1, { 0x05 } },
    { 8, 3, 0x01070156, 1, { 0x03 } },
    { 9, 8, 0x01070152, 1, { 0x01 } },
    { 16, 1, 0x0107005C, 1, { 0x01 } },
    { 21, 10, 0x010700C1, 1, { 0x0F } },
    { 21, 11, 0x010700C1, 1, { 0x10 } },
    { 22, 1, 0x01070058, 1, { 0x03 } },
    { 22, 4, 0x01070058, 1, { 0x04 } },
    { 23, 9, 0x01070019, 1, { 0x0A } },
    { 23, 10, 0x01070019, 1, { 0x12 } },
    { 23, 11, 0x01070019, 1, { 0x0E } },
    { 24, 7, 0x01070104, 1, { 0x02 } },
    { 24, 7, 0x01070105, 1, { 0x01 } },
    { 28, 2, 0x01070107, 1, { 0x01 } },
    { 31, 0, 0x0107000C, 1, { 0x01 } },
    { 42, 1, 0x01070A5D, 1, { 0x00 } },
    { 43, 1, 0x01070789, 1, { 0x00 } },
    { 51, 0, 0x01070007, 1, { 0x03 } },
    { 54, 3, 0x0107035F, 1, { 0x00 } },
    { 55, 1, 0x01070360, 1, { 0x02 } },
    { 56, 1, 0x01070788, 1, { 0x01 } },
    { 65, 0, 0x01070870, 1, { 0x01 } },
    { 68, 0, 0x01070A57, 1, { 0x02 } },
    { 108, 1, 0x010709A7, 1, { 0x01 } },
    { 124, 1, 0x01070026, 1, { 0x03 } },
    { 129, 0, 0x01070790, 1, { 0x00 } },
    { 136, 2, 0x010700B1, 1, { 0x03 } },
    { 137, 1, 0x01070046, 1, { 0x00 } },
    { 138, 1, 0x0107001F, 1, { 0x02 } },
    { 139, 1, 0x0107001E, 1, { 0x02 } },
    { 146, 1, 0x01070020, 1, { 0x01 } },
    { 151, 0, 0x01070021, 1, { 0x00 } },
    { 151, 1, 0x01070021, 1, { 0x01 } },
    { 159, 1, 0x010709E0, 1, { 0x00 } },
    { 167, 1, 0x0107085F, 1, { 0x05 } },
    { 176, 1, 0x010708BC, 1, { 0x01 } },
    { 187, 6, 0x01070002, 1, { 0x0B } },
    { 194, 8, 0x010701B9, 1, { 0x07 } },
    { 215, 1, 0x01070C75, 1, { 0x01 } },
    { 132, 0, 0x01070030, 2, { 0x08, 0x07 } },        // power save 30 min: 0x0708 s (1800)
    { 132, 5, 0x01070030, 4, { 0x0A, 0x00, 0x00, 0x00 } },
    { 112, 2, 0x01070092, 4, { 0x01, 0, 0, 0 } },  // display rotation (M3 stock run, menu/0012)
    { 128, 1, 0x01070AFA, 1, { 0x00 } },           // tile menu Off (M3 stock run)
    { 135, 0, 0x0107003D, 1, { 0x03 } },           // Demo Mode On (menu/0012)
    { 135, 1, 0x0107003D, 1, { 0x00 } },           // Demo Mode Off
    { 142, 21, 0x01070076, 1, { 0x0D } },          // language Korean -> Thai (stock S90: 0x0A -> 0x0D)
    { 216, 2, 0x0107000B, 1, { 0x05 } },           // zoom setting -> Digital Zoom (stock S46b)
    { 216, 0, 0x0107000B, 1, { 0x03 } },           // zoom setting -> Optical zoom only (stock S46c)
    { 222, 29, 0x01070AC4, 1, { 0x16 } },          // ? button -> Lock-on AF (menu/0012 key twin, stock)
    { 197, 2, 0x01070678, 1, { 0x02 } },           // Center -> Drive Mode
    { 198, 3, 0x01070A06, 1, { 0x03 } },           // Left -> Flash Mode
    { 199, 11, 0x0107067A, 1, { 0x09 } },          // Right -> Metering Mode
    { 200, 10, 0x01070AB8, 1, { 0x08 } },          // Down -> ISO
};
static const unsigned kStoreExpectN = sizeof kStoreExpect / sizeof kStoreExpect[0];
// The group whitelist. 'M' = footprint measured (all 0x107). 'S' = STATIC EVIDENCE ONLY: the stock
// Element's setValue references only literal 0x0107xxxx ids (2 call levels), but the write could not
// be exercised in the emulator (no lens / refused), so the engine-model side is NOT measured.
struct StoreGroup { short group; char how; };
static const StoreGroup kStoreGroups[] = {
    { 0, 'M' }, { 1, 'M' }, { 2, 'M' }, { 7, 'M' }, { 9, 'M' }, { 12, 'M' }, { 20, 'M' },
    { 22, 'M' }, { 24, 'M' }, { 32, 'M' }, { 41, 'M' }, { 46, 'M' }, { 49, 'M' }, { 120, 'M' },
    { 187, 'M' }, { 208, 'M' },
    // menu/0012: groups whose stock footprint was MEASURED in docs/RE/menu/0011 s5 (all subsystem 0x107,
    // or suspend-only 0x014D0000 for Airplane Mode). 8 (flash mode) moved here from static evidence;
    // 26 (picture effect) left the list: its Element stores more than the stock screen does, the row is a
    // stock hand-off now.
    { 5, 'M' }, { 6, 'M' }, { 8, 'M' }, { 16, 'M' }, { 21, 'M' }, { 23, 'M' }, { 28, 'M' },
    { 31, 'M' }, { 42, 'M' }, { 43, 'M' }, { 51, 'M' }, { 54, 'M' }, { 55, 'M' }, { 56, 'M' }, { 65, 'M' },
    { 68, 'M' }, { 108, 'M' }, { 124, 'M' }, { 129, 'M' }, { 132, 'M' }, { 136, 'M' }, { 137, 'M' },
    { 138, 'M' }, { 139, 'M' }, { 146, 'M' }, { 151, 'M' }, { 159, 'M' }, { 167, 'M' }, { 176, 'M' },
    { 181, 'M' }, { 194, 'M' }, { 215, 'M' },
    { 112, 'M' }, { 128, 'M' }, { 142, 'M' },          // measured in the menu/0012 M3 stock run
    { 216, 'M' },                                      // measured in the menu/0012 reverse-direction stock run
    // the five custom-key Elements (? 222, Center 197, Left 198, Right 199, Down 200): each setValue stores one
    // property (0x01070AC4 / 0x01070678 / 0x01070A06 / 0x0107067A / 0x01070AB8), measured in the menu/0012
    // key twin run (stock key page vs ours: same bytes; the stock run adds only menu-cursor properties).
    { 222, 'M' }, { 197, 'M' }, { 198, 'M' }, { 199, 'M' }, { 200, 'M' },
    // --- static evidence only (not measured) ---
    { 13, 'S' }, { 27, 'S' }, { 29, 'S' },
    // menu/0012: rows greyed by stock in every emulator state measured (panorama size/direction outside
    // Sweep Panorama, Auto Image Extract outside Superior Auto, Pre-AF / Auto Obj. Framing / volume / demo
    // mode with this lens, card and power state), so no stock write could be observed. The write is the
    // same Element::setValue the stock menu calls when the row is enabled; footprint unmeasured.
    { 3, 'S' }, { 4, 'S' }, { 33, 'S' }, { 72, 'S' }, { 123, 'S' }, { 135, 'S' }, { 190, 'S' },
};
static bool storeWhitelisted(int group) {
    for (unsigned i = 0; i < sizeof kStoreGroups / sizeof kStoreGroups[0]; i++)
        if (kStoreGroups[i].group == group) return true;
    return false;
}

class InprocCamera : public CameraControl {
public:
    explicit InprocCamera(a5kinproc::Engine *eng, bool replacement = false) : eng_(eng), replacement_(replacement), connected_(false), reads_(0), af_(), afN_(0), afReadAt_(0), afFullAt_(0), smileReadAt_(0), smile_(), focusBarEnd_(0), focusBarSt_(3), focusBarPos_(0), chkGroup_(-1), chkRaw_(0), chkT0_(0), aspectLast_(-1), emptySince_(0), sessLogged_(-1), movieFm_(-2), movieRec_(-2), shutEdgesSeen_(a5kinproc::shutterEdgeCount()), zoomSeen_(a5kinproc::zoomLeverCount()) {}
    ~InprocCamera() { sdcom_.disconnect(); }   // brick-0: never leave the osal queue open

    // Non-setting menu action (app launch / stock action view). Forwards to actions_inproc.cpp.
    // Brick-0: RAM/mount only, never Backup/flash/NAND.
#ifdef A5K_DEBUG
    a5kinproc::SdcomClient *debugSdcom() { return &sdcom_; }
#endif
    int systemAction(int kind, const char *arg) { return a5kinproc::runSystemAction(eng_, kind, arg); }

    bool firmwareVersion(int &major, int &minor) {
        if (!replacement_) return false;
        // The native version query reads the same two packed-BCD bytes (boot/0034).
        int fd = open("/setting/updater/dat4", O_RDONLY);
        if (fd < 0) return false;
        unsigned char raw[3];
        ssize_t size = read(fd, raw, sizeof raw);
        close(fd);
        if (size != 2) return false;
        for (int i = 0; i < 2; ++i)
            if ((raw[i] >> 4) > 9 || (raw[i] & 15) > 9) return false;
        major = (raw[1] >> 4) * 10 + (raw[1] & 15);
        minor = (raw[0] >> 4) * 10 + (raw[0] & 15);
        return true;
    }


    // A shutter edge makes the model read at once and then at the fast rate for a short while, so the
    // flash mark follows the half press and the charge state follows the capture (display/0017). A zoom
    // lever event does the same for the zoom bar (display/0016 s22). The shutter and the lever themselves
    // go to the stock camera; only the counts are read here.
    int pollEvents(CameraEvent *out, int max) {
        int k = 0;
        unsigned n = a5kinproc::shutterEdgeCount();
        if (k < max && n != shutEdgesSeen_) {
            shutEdgesSeen_ = n;
            out[k].kind = CEV_SHUTTER; out[k].msgId = 0; out[k].a = 0; out[k].b = 0; k++;
        }
        unsigned z = a5kinproc::zoomLeverCount();
        if (k < max && z != zoomSeen_) {
            zoomSeen_ = z;
            out[k].kind = CEV_ZOOM; out[k].msgId = 0; out[k].a = 0; out[k].b = 0; k++;
        }
        return k;
    }

    bool connect()        { connected_ = eng_ && eng_->ok(); return connected_; }
    void disconnect() {
        s_prepStop = 1;                                   // teardown: no prep call after our UI is gone
        for (int i = 0; i < 100 && s_prepRunning; i++) { struct timespec t = { 0, 100000000 }; nanosleep(&t, 0); }
        sdcom_.disconnect(); connected_ = false;
    }
    bool connected() const { return connected_; }
    bool dryrun() const   { return false; }

    // M0 device-info probe (test screen only): surface a couple of live params.
    int readInfo(int *ids, int *vals, int max) {
        if (!eng_ || !eng_->ok() || max <= 0) return 0;
        int n = 0, v = 0;
        if (n < max && eng_->readModelParam("model/CAMERA", 15, 0x12C, &v)) { ids[n] = 0x12C; vals[n] = v; n++; }
        return n;
    }

    bool readLiveHistogram(unsigned *bins) {
        int mem = open("/dev/mem", O_RDONLY);
        if (mem < 0) return false;
        void *mapping = mmap64(0, 0x2000, PROT_READ, MAP_SHARED, mem, 0xF3440000UL);
        if (mapping == MAP_FAILED) {
            close(mem);
            return false;
        }
        const volatile uint32_t *vph = static_cast<const volatile uint32_t *>(mapping);
        const bool enabled = vph[0x144 / 4] & 1;
        const uint32_t width = vph[0x420 / 4] & 0xfff;
        const uint32_t base = vph[0x1220 / 4];
        const uint32_t bytes = vph[0x1224 / 4];
        const uint64_t pitch = uint64_t(bytes) + vph[0x1228 / 4];
        const uint64_t lines = uint64_t(vph[0x122c / 4]) + 1;
        const uint64_t span = (lines - 1) * pitch + bytes;
        const unsigned sampleBytes = bytes == 2 * width ? 2 : 1;
        bool success = false;
        if (enabled && width && bytes == width * sampleBytes && pitch <= 8192 &&
            lines <= 2160 && base >= 0x80000000 && base + span <= 0xA0000000) {
            const uint32_t offset = base & 0xfff;
            void *frame = mmap64(0, offset + span, PROT_READ, MAP_SHARED, mem, base - offset);
            if (frame != MAP_FAILED) {
                const volatile unsigned char *pixels =
                    static_cast<const volatile unsigned char *>(frame) + offset;
                const unsigned yStep = (lines + 35) / 36;
                const unsigned xStep = (width + 63) / 64;
                unsigned counts[LUMA_HISTOGRAM_BINS] = {};
                for (unsigned y = yStep / 2; y < lines; y += yStep) {
                    const volatile unsigned char *row = pixels + y * pitch;
                    for (unsigned x = xStep / 2; x < width; x += xStep) {
                        ++counts[row[x * sampleBytes + sampleBytes - 1] >> 3];
                    }
                }
                success = vph[0x1220 / 4] == base;
                if (success) memcpy(bins, counts, sizeof counts);
                munmap(frame, offset + span);
            }
        }
        munmap(mapping, 0x2000);
        close(mem);
        return success;
    }

    // The rule of the stock flash mark (ACT_IconFlashEmission, vu 0x28A658 / 0x28A768; shooting/0004): only with
    // the pop-up raised; blinking while it charges; steady when charged and the mode will fire.
    int readFlashMark(const char *rec) {
        int up = -1, charge = -1, mode = -1, noFire = -1;
        if (!eng_->readModelParam(rec, SEL_FLASHPOPUP, 0x1AB, &up) || up != 0) return uicore::FLASH_MARK_NONE;
        if (!eng_->readModelParam(rec, SEL_FLASHCHARGE, 0x1AC, &charge)) return uicore::FLASH_MARK_NONE;
        if (charge == 1) return uicore::FLASH_MARK_CHARGING;
        if (charge != 0 || !eng_->readModelParam(rec, SEL_FLASHMODE, 0x1AA, &mode)) return uicore::FLASH_MARK_NONE;
        if (mode == 0 && (!eng_->readModelParam(rec, SEL_FLASHAUTO, 0x1AD, &noFire) || noFire)) return uicore::FLASH_MARK_NONE;
        return mode == 2 || mode < 0 || mode > 6 ? uicore::FLASH_MARK_NONE : uicore::FLASH_MARK_READY;
    }

    // The focus distance bar of the stock view (ACT_BarFocus_MF, vu 0x24A138; focus/0004 s11). model/CAMERA
    // group 88: 0x296 = 4..9 the focus moves (show, and start the 3 s timer again), 3 = hide, 0..2 = no change;
    // 0x295 = position, 119 = far end. Group 4 0x10A = distance in mm. Only in MF and DMF, not in Movie mode.
    void readFocusBar(const char *rec, bool manual, CameraState *out) {
        int lens = 0, st = 3, pos = 0, mm = 0;
        if (!manual || !eng_->readModelParam(rec, SEL_LENSFOCUS, 0x1E1, &lens) || lens == 0 || lens == 1 ||
            !eng_->readModelParam("model/CAMERA", EV_FOCUSDIST, 0x296, &st) || st == 3) { focusBarEnd_ = 0; return; }
        eng_->readModelParam("model/CAMERA", EV_FOCUSDIST, 0x295, &pos);
        const unsigned long now = monoMs();
        if (st >= 4 && st <= 9 && (focusBarEnd_ == 0 || st != focusBarSt_ || pos != focusBarPos_)) focusBarEnd_ = now + 3000;
        focusBarSt_ = st; focusBarPos_ = pos;
        if ((long)(focusBarEnd_ - now) <= 0) return;
        out->mfBarPermille = pos <= 0 ? 0 : pos >= 119 ? 1000 : pos * 1000 / 119;
        unsigned char metres[4];                                   // stock prints the number only when this is 1
        if (eng_->readModelParam("model/CAMERA", 4, 0x10A, &mm) && storeRead(0x01070CC1, metres) && metres[0] == 1)
            out->mfDistMm = mm > 999499 || mm == -1 ? -1 : mm;
    }

    // Movie state and times, as the stock labels read them (viewUnified2 ACT_LabelMovieStanby 0x2A953C,
    // ACT_LabelMovieRecTime 0x2A733C, ACT_LabelMovieRemain 0x2A827C; movie/0006).
    // The stock rule (ACT_IconExposureCompensation): only in M, and not with ISO Auto (0 or 58).
    void readMetered(CameraState *out, int modeD) {
        const char *cam = "model/CAMERA";
        int iso = 0, state = -1, value = 0, step = 0;
        if (modeD != 4 || !eng_->readModelParam(cam, SEL_ISO, 0x1F4, &iso) || iso == 0 || iso == 58) return;
        if (!eng_->readModelParam(cam, SEL_METERED, 0x19D, &state) || state < 0 || state > 1) return;
        out->meteredMark = uicore::METERED_UNKNOWN;
        if (state == 1 || !eng_->readModelParam(cam, SEL_METERED, 0x19F, &value) ||
            !eng_->readModelParam(cam, SEL_METERED, 0x1A0, &step) || (step != 1 && step != 2)) return;
        const int limit = step == 2 ? 4 : 6, n = value < 0 ? -value : value, shown = n > limit ? limit : n;
        const int tenths = step == 2 ? shown * 5 : (shown * 10 + 1) / 3;
        out->meteredMark = n > limit ? uicore::METERED_OVER : uicore::METERED_VALUE;
        out->meteredTenths = value < 0 ? -tenths : tenths;
    }
    void readMovie(CameraState *out) {
        static const char kMovie[] = "@M0D4";
        const int fm = eng_->currentFuncEventMode();
        int rec = -1, h = 0, m = 0, s = 0, left = -1;
        const bool ok = eng_->readModelParam(kMovie, 1, 0x101, &rec);
        if (fm != movieFm_ || rec != movieRec_) {
            movieFm_ = fm; movieRec_ = rec;
            logf("cam: movie funcMode %d, record state %d%s", fm, rec, ok ? "" : " (unread)");
        }
        const bool view = out->modeMark == MODE_MARK_MOVIE || (fm >= 14 && fm <= 17) || fm == 20;
        if (!ok || !view) return;
        out->movieState = rec == 2 ? MOVIE_REC : rec == 1 ? MOVIE_STARTING : MOVIE_STANDBY;
        if (rec == 2 && eng_->readModelParam(kMovie, 32, 0x300, &h) && eng_->readModelParam(kMovie, 32, 0x301, &m) &&
            eng_->readModelParam(kMovie, 32, 0x302, &s)) out->movieSec = h * 3600 + m * 60 + s;
        if (eng_->readModelParam(kMovie, 35, 0x303, &left) && left >= 0) out->movieRemainSec = left;
        int v = 0;
        if (eng_->cvpdmGroupRead(5, &v)) out->movieFormat = v;
        if (eng_->cvpdmGroupRead(6, &v)) out->movieRecSetting = v;
        out->movieAudioOff = eng_->cvpdmGroupRead(43, &v) && v == 1;
        out->movieWindCut = eng_->cvpdmGroupRead(46, &v) && v == 0;
    }

    // The marks the stock widgets show beside the exposure values (display/0016 s3): model, group and parameter are theirs.
    void readMarks(const char *rec, int mode, CameraState *out) {
        const bool movie = out->modeMark == MODE_MARK_MOVIE;
        if (!movie && mode >= 1 && mode <= 4) {
            unsigned char guide[4];
            out->dialGuide = storeRead(0x01070916, guide) && guide[0] == 0;
        }
        int v = 0, w = 0, u = 0;
        if (movie ? eng_->readModelParam("model/MOVIE_REC_MANUAL", 14, 0x215, &v) : eng_->readModelParam(rec, 30, 0x178, &v))
            out->steadyShot = v == 1 || v == 2;
        out->shakeWarning = eng_->readModelParam("@M00B", 49, 0x1A3, &v) && v == 1;
        if (!movie && mode != 5) {
            if (eng_->readModelParam(rec, 22, 0x155, &v) && v >= 0 && v <= 2) out->imageSize = v;
            if (eng_->readModelParam(rec, 22, 0x158, &v) && eng_->readModelParam(rec, 22, 0x157, &w))
                out->imageQuality = v == 1 ? 0 : v == 2 ? 1 : w == 1 ? 3 : w == 0 ? 4 : -1;        // menu codes: RAW, RAW+J, Fine, Standard
        }
        // The stock widget falls back to caution 22 when both power temperatures are clear.
        if (eng_->readModelParam("@M007", 0, 0x100, &u) &&
            eng_->readModelParam("@M007", 3, 0x10D, &v) &&
            eng_->readModelParam("@M007", 4, 0x10D, &w)) {
            if ((v >= 2 && v <= 4) || (w >= 2 && w <= 4)) {
                out->hotWarning = u == 1 || u == 2;
            } else {
                // Both native temperature flags are stored in word 49.
                out->hotWarning = eng_->hasCautionFlags(22, 49,
                    (1u << (1571 % 32)) | (1u << (1572 % 32)));
            }
        }
        out->nfcMark = eng_->readModelParam("@M0FD", 1, 0x101, &v) && v == 1;

        if (mode == 6 || mode == 7 || mode == 8 || mode == 45) {
            int who = 0, what = 0, how = 0, proc = 0;
            if (eng_->readModelParam("@M00B", 32, 0x16D, &who) && eng_->readModelParam("@M00B", 32, 0x16E, &what)) {
                eng_->readModelParam("@M00B", 32, 0x16F, &how);
                eng_->readModelParam("@M00B", 33, 0x171, &proc);
                out->scene = sceneOf(who, what, how, proc);
                if (mode == 8) out->sceneProcess = proc;
            }
        }

        // ACT_IconSteadyShotError (viewUnified2 0x29CA0C): caution 22, flag 1466 = word 45 bit 26.
        out->steadyShotError = eng_->hasCautionFlags(22, 1466 / 32, 1u << (1466 % 32));
        // ACT_IconAfLight_C (0x25DAC4): setting 23/0x15B, branch 14/0x13D, typed Ready/On 24/0x15C, 0x15D.
        out->afIlluminator = false;
        if (!movie && eng_->readModelParam(rec, 23, 0x15B, &v) && eng_->readModelParam(rec, 14, 0x13D, &w)) {
            bool lamp = false;
            if (w == 1) out->afIlluminator = v == 0 && eng_->readModelBool(rec, 24, 0x15C, &lamp) && lamp;
            else if (w == 2) out->afIlluminator = v != 1 && eng_->readModelBool(rec, 24, 0x15D, &lamp) && lamp;
        }

        out->autoFramed = eng_->readModelParam("@M00B", 129, 0x34D, &v) && v == 2 &&
                          eng_->readModelParam("@M00B", 33, 0x171, &w) && w == 17;
        int drive = -1, timer = -1, stopped = 1, elapsed = 0;
        if (!movie && eng_->cvpdmGroupRead(7, &drive) && drive == DRIVE_SELF_TIMER_2S &&
            eng_->readModelParam("@M00F", TIMER_KIND_SEL, TIMER_KIND_PARAM, &timer) && isSelfPortraitTimer(drive, timer)) {
            out->portraitTimerMs = 3000;
            if (eng_->readModelParam("@M00F", 21, 0x14C, &stopped) && stopped == 0 &&
                eng_->readModelParam("@M00F", 21, 0x14B, &elapsed) && elapsed > 0 && elapsed < 3000)
                out->portraitTimerMs = 3000 - elapsed;
        }
        if (a5kinproc::autoReviewUp(eng_, eng_->currentFuncEventMode())) out->focusView = uicore::FOCUS_VIEW_REVIEW;
        if (eng_->currentFuncEventMode() == 24) {
            int step = 0;
            const bool zoomed = eng_->readModelParam("@M00B", 111, 0x2FC, &step) && step >= 1 && step <= 3;
            out->focusView = zoomed ? uicore::FOCUS_VIEW_MAGNIFIER : uicore::FOCUS_VIEW_PLACE;
            out->magnifyStep = step;
            if (zoomed) {
                eng_->readModelParam("@M00B", 111, 0x2FF, &out->magnifyX);
                eng_->readModelParam("@M00B", 111, 0x302, &out->magnifyY);
            }
        }
        out->focusMagnifier = eng_->readModelParam("@M00B", 106, 0x2E5, &v) && (v == 0 || v == 1);

        unsigned char databaseMedium[4] = {};
        const int medium = storeRead(0x01070A44, databaseMedium) && databaseMedium[0] <= 1
            ? 1 + databaseMedium[0] : 0;
        out->imageDatabaseError = eng_->hasImageDatabaseError(medium);

        // Zoom: kind and magnification, and the bar position. With a power zoom lens the stock bar has an optical and an
        // electronic half (0x403 = 0); otherwise the whole bar is electronic zoom.
        int kind = 0, mag = 0, elec = 0, opt = 0, lens = 0;
        if (readZoomKind(&kind) && kind >= 1 && kind <= 3 && eng_->readModelParam("@M00B", 7, 0x401, &mag) && mag >= 100) {
            out->zoomKind = kind;
            out->zoomMag10 = mag < 110 ? 11 : mag / 10;
        }
        const bool power = eng_->readModelParam("@M00B", 155, 0x403, &lens) && lens == 0;
        if (eng_->readModelParam("@M00B", 7, 0x110, &elec) && elec >= 0 && elec <= 15 &&
            (!power || (eng_->readModelParam("@M00B", 7, 0x10F, &opt) && opt >= 0 && opt <= 31)))
            out->zoomPermille = power ? opt * 500 / 31 + elec * 500 / 15 : elec * 1000 / 15;
        // ACT_BarZoom_C (viewUnified2 0x24B138): focal length numerator 143/0x3CD over 10, power zoom only.
        if (power && eng_->readModelParam("@M00B", 143, 0x3CD, &v) && v >= 10) out->focalMm = v / 10;
    }
    bool readZoomKind(int *kind) { return eng_->readModelParam("@M00B", 7, 0x2E2, kind); }

    static int sceneOf(int who, int what, int how, int proc) {
        static const unsigned char kAlone[8] = { 0, 0, SCENE_BACKLIGHT, SCENE_LANDSCAPE, SCENE_NIGHT, SCENE_LOW_LIGHT, SCENE_MACRO, SCENE_SPOTLIGHT };
        if (what < 1 || what > 7) return SCENE_NONE;
        if (who == 1) return what != 4 ? kAlone[what] : how == 3 ? SCENE_NIGHT_TRIPOD : proc == 8 ? SCENE_TWILIGHT : SCENE_NIGHT;
        if (who != 2 && who != 3) return SCENE_NONE;
        return what == 2 ? SCENE_BACKLIGHT_PORTRAIT : what == 4 ? SCENE_NIGHT_PORTRAIT : what == 7 ? SCENE_SPOTLIGHT
             : who == 2 ? SCENE_PORTRAIT : SCENE_INFANT;
    }

    // Smile Shutter (display/0016 s1): shown while it is armed and the focus is not locked. The score is held
    // while the engine has no valid threshold.
    void readSmile(uicore::SmileMeter *out) {
        const unsigned long now = monoMs();
        if (!smileReadAt_ || now - smileReadAt_ >= 120) {
            smileReadAt_ = now;
            int on = 0, lock = 0, level = -1, valid = 0, score = 0;
            const bool shown = eng_ && eng_->ok() && eng_->readModelParam("@M00F", 26, 0x173, &on) && on == 2 &&
                               !(eng_->readModelParam("@M00F", 6, 0x106, &lock) && lock == 1) &&
                               eng_->readModelParam("@M00F", 19, 0x148, &level) && level >= 0 && level <= 2;
            smile_.sensitivity = shown ? level : -1;
            if (!shown) smile_.score = 0;
            else if (eng_->readModelParam("@M00F", 27, 0x1FA, &valid) && valid) {
                if (!eng_->readModelParam("@M00F", 27, 0x1F8, &valid) || !valid || !eng_->readModelParam("@M00F", 27, 0x174, &score)) score = 0;
                smile_.score = score < 0 ? 0 : score > 100 ? 100 : score;
            }
        }
        *out = smile_;
    }

    // The AF state of the stock view: STILL_REC group 6 and 14, CAMERA group 14 and 24 (focus/0004 s13).
    int readAfFrames(uicore::AfFrame *out, int max) {
        if (!eng_ || !eng_->ok()) return -1;
        const unsigned long now = monoMs();
        if (afReadAt_ && now - afReadAt_ < 120) return afCopy(out, max);
        const bool full = !afReadAt_ || now - afFullAt_ >= 600;
        afReadAt_ = now;
        const int fm = eng_->currentFuncEventMode();
        int state = 0, phase = 0;
        afN_ = 0;
        if (!(fm == 1 || (fm >= 3 && fm <= 11) || fm == 24) || !eng_->readModelParam("@M00F", 6, 0x106, &state)) return 0;
        const bool shown = fm == 24 || (eng_->readModelParam("@M00F", 14, 0x13D, &phase) && phase >= 1 && phase <= 4);
        if (full || state != af_.state) {
            int manual = 0, hide = 0, aspect = 2, servo = 0;
            unsigned char x[4], y[4];
            af_.area = 0; af_.mask = 0; af_.zone = 0; af_.flexSize = 1;
            afFullAt_ = now;
            const bool known = eng_->readModelParam("@M00B", 14, 0x126, &manual);
            af_.manual = manual == 1;
            af_.servo = eng_->readModelParam("@M00B", 14, 0x129, &servo) && servo == 3;
            af_.noDot = storeRead(0x01070B6E, x) && x[0] == 1;
            if (!known || manual != 2 ||
                (eng_->readModelParam("@M00B", 102, 0x2DA, &hide) && hide == 1) ||
                !eng_->readModelParam("@M00B", 24, 0x155, &af_.area)) af_.area = 0;
            else {
                eng_->readModelParam("@M00F", 6, 0x107, &af_.mask);
                if (af_.area == 11) eng_->readModelParam("@M00B", 24, 0x317, &af_.zone);
                if (eng_->readModelParam("@M00F", 22, 0x156, &aspect)) af_.wide = aspect == 2;
                if (af_.area == 4 || af_.area == 6) {
                    eng_->readModelParam("@M00B", 24, 0x445, &af_.flexSize);
                    if (storeRead(0x01070CC8, x) && storeRead(0x01070CC9, y)) {
                        af_.flexX = x[0] | x[1] << 8; af_.flexY = y[0] | y[1] << 8;
                    } else af_.area = 0;
                }
            }
        }
        af_.state = state;
        if (state == 1) eng_->readModelParam("@M00F", 6, 0x107, &af_.mask);       // the mask can follow the state
        // At Digital Zoom the stock shooting view still supplies the dashed AF perimeter
        // through the native overlay. Its Center model value must not add our small box.
        int zoomKind = 0;
        const bool nativeDigitalFrame = shown && af_.area == 2 &&
                                        readZoomKind(&zoomKind) && zoomKind == 3 && eng_->viewIsNative();
        if (shown && !nativeDigitalFrame) afN_ = afFrames(af_, afOut_, uicore::AF_FRAMES_MAX - 2);
        afN_ += afMark(af_, shown, now, afOut_ + afN_, uicore::AF_FRAMES_MAX - afN_);
        return afCopy(out, max);
    }
    int afCopy(uicore::AfFrame *out, int max) const {
        const int n = afN_ < max ? afN_ : max;
        memcpy(out, afOut_, n * sizeof *out);
        return n;
    }

    bool readState(CameraState *out) {
        if (!out || !eng_ || !eng_->ok()) return false;
        // The camera leaves the shooting mode for the wireless views. The stock getter of the grid line group
        // (viewUnified2 sub_237868) then finds no 0x2FC and reads address 12, which stops the whole camera.
        if (a5kinproc::g_hostedView == a5kinproc::HOSTED_NOT_SHOOTING || eng_->modelLacks("@M00B", 111, 0x2FC)) return false;
        // When a view closes to shooting (funcMode 1), the shooting model is empty for some seconds: mode 0, no focus
        // mode, no aspect ratio. Keep the last values instead of showing Auto, EV 0 and ISO AUTO.
        int probe = -1;
        if (eng_->cvpdmGroupRead(EV_FOCUSMODE, &probe) || eng_->cvpdmRead(&probe)) emptySince_ = 0;
        else {
            if (!emptySince_) emptySince_ = (long)monoMs();
            if ((long)monoMs() - emptySince_ < 10000) return false;
        }
        out->reset();
        out->valid = true;
        bool logNow = (reads_++ % 15) == 0;
        storeCheckPoll();
        pollUsbStorage(eng_);
        // Monitor DISP stores each enabled layout in its own Backup byte.
        const unsigned dispProps[DISP_COUNT] = {
            0x010706DE, 0x010706E2, 0x010706E1, 0x010706DF
        };
        unsigned dispMask = 0;
        for (unsigned layout = 0; layout < DISP_COUNT; ++layout) {
            unsigned char value[4];
            if (!storeRead(dispProps[layout], value)) {
                dispMask = 0;
                break;
            }
            if (value[0] == 1) dispMask |= 1u << layout;
        }
        out->monitorDisplayMask = dispMask;
        // Read the live guide choice from the same native group as the menu.
        int grid = -1;
        if (eng_->cvpdmGroupRead(EV_GRID_LINE, &grid) && grid >= GRID_THIRDS && grid <= GRID_OFF)
            out->monitorGrid = static_cast<MonitorGrid>(grid);
        int guide = -1, view = -1;
        out->exposureGuide = eng_->cvpdmGroupRead(EV_EXPOSURE_GUIDE, &guide) && guide == 0;
        out->liveViewEffectsOff = eng_->cvpdmGroupRead(EV_LIVE_VIEW_DISPLAY, &view) && view == 1;
        // The Backup byte updates on suspend. Use the live menu group for the shooting icon.
        int airplane = -1;
        out->airplaneMode = eng_->cvpdmGroupRead(EV_AIRPLANE_MODE, &airplane) && airplane == 0;
        // S52's property reset bytes keep the default CFW bindings for unmodified native keys.
        static const struct {
            unsigned property;
            unsigned char reset;
            ShootKey key;
            int group;
        } nativeKeys[] = {
            { 0x01070AC4, 0x32, SK_C1, 222 },
            { 0x01070678, 0x1F, SK_CENTER, 197 },
            { 0x01070A06, 0x02, SK_LEFT, 198 },
            { 0x0107067A, 0x08, SK_RIGHT, 199 },
            { 0x01070AB8, 0x01, SK_DOWN, 200 },
        };
        for (unsigned i = 0; i < sizeof nativeKeys / sizeof nativeKeys[0]; ++i) {
            unsigned char assignment[4];
            if (!storeRead(nativeKeys[i].property, assignment)) continue;
            const ShootKey key = nativeKeys[i].key;
            if (assignment[0] == nativeKeys[i].reset) continue;
            KeyFunction &f = keyFunctions_[i];
            if (f.stored != assignment[0] || f.index < 0) {
                int value = -1;
                f.stored = assignment[0];
                f.index = eng_->cvpdmGroupRead(nativeKeys[i].group, &value) ? uicore::customKeyIndex(key, value) : -1;
                logf("cam: key %d stored 0x%02x value %d -> function %d", key, assignment[0], value, f.index);
            }
            if (f.index < 0) continue;
            out->customKey[key] = f.index;
            if (uicore::customKeyAt(f.index).kind == uicore::CK_STOCK) out->nativeShootingKeys |= 1u << key;
            else out->nativeModePickerKeys |= 1u << key;
        }

        {   // emuNAND card session for the OSD / menu (settings/0006 s9); rate-limited inside
            a5kinproc::SessionInfo si;
            a5kinproc::emunandSession(&si);
            out->cardSession = si.state;               // SessionState == uicore::CardSession by value
            out->settingsSyncPending = si.resyncPending;
            out->mechanicalOffRefused = si.mechanicalOffRefused;
            if (si.state != sessLogged_) {
                logf("cam: card session %s (source %d)%s%s", a5kinproc::sessionStateName(si.state), si.source,
                     si.why[0] ? ": " : "", si.why);
                sessLogged_ = si.state;
            }
        }

        // ================= LIVE reads (real engine state) ====================
        // Each value below is read from the live engine through the stock
        // in-process path; the decode of each is backed by runtime evidence
        // (toggle-diff / boot dump, emulator/tools/mdlscan.log) and/or the
        // decompile map re/scalar/osd_model_params.md. Values with no reliable
        // in-process source/decode are left as honest placeholders (marked [?]).

        // --- exposure MODE: PATH A model/CAMERA 0x12C (PROVEN read) ----------
        int modeD = -1, aspect = -1, raw;
        bool gotMode = eng_->readModelParam("model/CAMERA", SEL_MODE, 0x12C, &modeD);
        bool gotAsp  = eng_->cvpdmRead(&aspect);
        int uiMode = gotMode ? modeDtoUicore(modeD) : 16;
        if (gotAsp && (aspect == 0 || aspect == 1)) aspectLast_ = aspect;    // the engine answers 5 while a burst is saved
        out->aspectRaw = gotAsp ? aspectLast_ : -1;
        out->spotArea = eng_->readModelParam("model/CAMERA", EV_METERAREA, 0x195, &raw) && raw == 4;
        setV(out, SET_EXPOSURE_MODE, uiMode);                                  // LIVE (enum re-derivation still open [?])
        out->superiorAuto = gotMode && modeD == 8;
        unsigned char dial[4];                                                 // the stored mode-screen position
        if (modeD == 5) {
            out->modeMark = MODE_MARK_PANORAMA;
            readPanorama(out);
        } else if (storeRead(0x010708BF, dial) && dial[0] == 0x13) out->modeMark = MODE_MARK_MOVIE;   // 0x12C keeps the movie's P/A/S/M
        readMovie(out);

        // --- focus MODE / AF-mode: PATH B eventId 13 (LIVE; labels RE-fixed) --
        // The eventId-13 raw is the engine focus value and EQUALS the stock menu
        // value (settings_tree FocusMode `14=`): 0=AF-S 1=AF-A 2=AF-C 3=AF-Z 4=DMF
        // 5=SemiManual(MF) 6=MF. Device-PROVEN: MF = raw 6. The OLD code converted the
        // raw through sub_21F666 to a WRAPPER value and then mislabelled wrapper 1 as
        // "AF-S" -- but wrapper 1 is MF (raw 6), so MF showed as AF-S. Fixed by decoding
        // the raw directly (focusRawToUi). fmWrap kept only for the cross-check log.
        int fmRaw = -1, fmWrap = 7, fmFM = 0, fmAF = 1;
        if (eng_->cvpdmGroupRead(EV_FOCUSMODE, &fmRaw)) {
            fmWrap = wrapFocus(fmRaw);
            focusRawToUi(fmRaw, &fmFM, &fmAF);
        }
        setV(out, SET_FOCUS_MODE, fmFM);
        setV(out, SET_AF_MODE, fmAF);

        // --- metering: PATH B eventId 22 (PROVEN; raw2->multi confirmed) -----
        if (eng_->cvpdmGroupRead(EV_METERING, &raw)) {
            int w = wrapMeter(raw);
            int m = (w == 1) ? 0 : (w == 2) ? 2 : (w == 3) ? 3 : -1;           // uicore METERING: multi0,cw2,cs3
            if (m >= 0) setV(out, SET_METERING, m);
        }

        // --- focus AREA: PATH B eventId 187 (LIVE; read slot + conv DISASM-PROVEN) --
        // cvpdmGroupRead(187) == the stock WrapperFocusArea::getFocusArea read. raw is
        // the engine area code (0=Wide 1=Zone 2=Center 3=FlexSpot ...). Mapped to uicore
        // best-effort (focusAreaRawToUi); unknown -> left unset (no fabrication). faWrap
        // kept for the cross-check log only.
        int faRaw = -1, faWrap = 15, faUi = -1;
        if (eng_->cvpdmGroupRead(EV_FOCUSAREA, &faRaw)) {
            faWrap = wrapFocusArea(faRaw);
            faUi   = focusAreaRawToUi(faRaw);
            if (faUi >= 0) setV(out, SET_FOCUS_AREA, faUi);
        }

        // --- storage-fmt (image quality): PATH B eventId 2 (OSD-PROVEN) ------
        // raw = settings_tree StlImageQuality `15=`: 0=RAW 1=RAW+J 2=ExtraFine 3=Fine 4=Standard
        // (emulator 2026-12-12: stock menu "Fine" reads back 3; the old decode treated only 2 as JPEG,
        // so Fine/Standard showed as unknown). Every JPEG grade -> uicore jpeg.
        if (eng_->cvpdmGroupRead(EV_IMAGEQUAL, &raw)) {
            int sf = (raw == 0) ? 1 : (raw == 1) ? 2 : (raw >= 2 && raw <= 4) ? 0 : -1;    // uicore STORAGE_FMT: jpeg0,raw1,rawjpeg2
            if (sf >= 0) setV(out, SET_STORAGE_FMT, sf);
        }

        // --- exposure compensation: PATH B eventId 20 (PROVEN numeric) ------
        // raw 15 = 0 EV, 1/3-EV steps; uicore SET_EV is a signed 1/3-EV count.
        int evRaw = -1;
        if (eng_->cvpdmGroupRead(EV_EXPCOMP, &evRaw) && evRaw >= 0 && evRaw <= 30)
            setV(out, SET_EV, 15 - evRaw);
        else setV(out, SET_EV, 0);
        readMetered(out, gotMode ? modeD : -1);
        int shifted = 0;
        out->programShift = gotMode && modeD == 1 && eng_->readModelParam("model/CAMERA", SEL_PSHIFT, 0x1B2, &shifted) && shifted == 1;

        // --- AE lock: the value the stock AEL icon reads. Measured: 1 free, 0 locked (focus/0004 s10.4)
        int ael = 1;
        if (eng_->readModelParam("model/CAMERA", SEL_AELOCK, 0x1E2, &ael))
            setV(out, SET_AE_LOCK, ael != 1 && ael != 3 ? 1 : 0);
        else setV(out, SET_AE_LOCK, 0);

        // --- aperture: PATH A sel 52 / 0x1B5 F*100, guarded by 0x27E valid --
        // Format is decompile-PROVEN (osd_model_params §2.7); only trusted when the
        // engine flags it valid (AE-active). Emulator has no lens -> usually invalid.
        const unsigned int apParams[] = { 0x1B5, 0x1B6, 0x1B7, 0x27E };
        int apValues[] = { -1, 0, 0, 0 };
        eng_->readModelParams("model/CAMERA", SEL_APERTURE, apParams, apValues, 4);
        const int apVal = apValues[0], apMin = apValues[1], apMax = apValues[2], apValid = apValues[3];
        // DEVICE FINDING (2026-11-17): the 0x27E "valid" flag reads 0 on the real device
        // even when 0x1B5 carries a live, sane aperture (ap=180=F1.8 with the f/1.8 lens).
        // The valid selector/paramId is unconfirmed, so it is NOT trusted as the gate;
        // instead the sane F-number range F1.0..F63.9 (100..6399, x100) is the gate. apValid
        // is still read and logged for the eventual valid-paramId RE. Out of range -> placeholder.
        if (apVal >= 100 && apVal < 6400) out->apertureX100 = apVal;
        if (apMin >= 100 && apMin < apMax && apMax < 6400 && apVal >= apMin && apVal <= apMax) {
            out->apertureMinX100 = apMin;
            out->apertureMaxX100 = apMax;
        }

        // The stock formatter (viewUnified2+0x194BCC) handles BULB before testing
        // the denominator. Read both fields together so a wheel step cannot mix ratios.
        const unsigned int ssParams[] = { 0x1B8, 0x1B9, 0x27F };
        int ssValues[] = { -1, -1, 0 };
        eng_->readModelParams("model/CAMERA", SEL_SHUTTER, ssParams, ssValues, 3);
        const int ssNum = ssValues[0], ssDen = ssValues[1], ssValid = ssValues[2];
        // 0x27F was zero with a valid 1/2500 on the device. Gate timed values on
        // the same existing plausible range and keep the flag for diagnostics.
        const bool ssSane = ssNum > 0 && ssDen > 0 &&
                            (ssNum < ssDen ? (ssDen / ssNum) <= 16000 : (ssNum / ssDen) <= 120);
        out->shutterBulb = ssNum == 0xFFFF;
        if (!out->shutterBulb && ssSane) {
            if (ssNum < ssDen) {                                  // fast: reduce to 1/x
                out->shutterNum = 1;
                out->shutterDen = (ssDen + ssNum / 2) / ssNum;
            } else { out->shutterNum = ssNum; out->shutterDen = ssDen; }   // slow: ratio
        }

        // --- white balance: PATH A sel 19 / 0x138 (LIVE; raw==menu value PROVEN) --
        // The shooting model returns preset IDs, which differ from the menu's option IDs.
        const unsigned int wbParams[] = { 0x138, 0x141, 0x13B, 0x13E };
        int wbValues[] = { -1, 0, 0, 0 };
        eng_->readModelParams("model/CAMERA", SEL_WB, wbParams, wbValues, 4);
        const int wbRaw = wbValues[0];
        if (wbRaw >= 0) {
            int wbUi = wbRawToUi(wbRaw);
            if (wbUi >= 0) setV(out, SET_WB, wbUi); else setV(out, SET_WB, 0);
            if (wbRaw == kWbColorTemp && wbValues[1] >= 25 && wbValues[1] <= 99)
                out->whiteBalanceKelvin = wbValues[1] * 100;
            if (wbUi > 0) {
                if (wbValues[2] >= -7 && wbValues[2] <= 7)
                    out->whiteBalanceAB = wbValues[2];
                int offset = 0;
                const bool known = wbRaw < 11 || wbRaw > 13 ||
                    eng_->readModelParam("@M00B", 21, 0x14F, &offset);
                const long long gm = -(static_cast<long long>(wbValues[3]) + offset);
                if (known && gm >= -9 && gm <= 9)
                    out->whiteBalanceGM = gm > 7 ? 7 : (gm < -7 ? -7 : gm);
            }
        } else setV(out, SET_WB, 0);                              // default auto

        // Stock All Info reads the style ID and three signed axes from this selector.
        const unsigned int styleParams[] = { 0x184, 0x187, 0x18A, 0x181 };
        const int unavailable = CameraState::STYLE_AXIS_UNAVAILABLE;
        int styleValues[] = { unavailable, unavailable, unavailable, -1 };
        eng_->readModelParams("@M00B", 40, styleParams, styleValues, 4);
        out->styleRaw = styleValues[3];
        out->styleContrast = styleValues[0] >= -3 && styleValues[0] <= 3 ? styleValues[0] : unavailable;
        out->styleSaturation = styleValues[1] >= -3 && styleValues[1] <= 3 ? styleValues[1] : unavailable;
        out->styleSharpness = styleValues[2] >= -3 && styleValues[2] <= 3 ? styleValues[2] : unavailable;

        // --- drive / self-timer: PATH B eventId 7 (LIVE; raw==menu value PROVEN) --
        int drvRaw = -1, drvUi = 0, stUi = 0;
        if (eng_->cvpdmGroupRead(EV_DRIVE, &drvRaw)) { driveRawToUi(drvRaw, &drvUi, &stUi); out->driveRaw = drvRaw; }
        setV(out, SET_DRIVE,      drvUi);
        setV(out, SET_SELF_TIMER, stUi);

        // --- ISO: PATH A sel 72 / 0x1F4 cur, 0x1F5 autoMin, 0x1F6 autoMax -------
        // raw->WRAPPER_ISO is decompile-PROVEN (isoRawToWrapper; WrapperIso 0x220140);
        // WRAPPER_ISO->OSD-resource-id is PROVEN too (isoWrapperToResId; 0x16D21C table).
        // The ONLY open link is resource-id -> ISO integer (a separate OSD string table
        // that needs an AE-active device dump; the raw 0x1F4 is ascii-coded and is NOT the
        // stock menu `14=` namespace -- verified). So the AUTO boundary (wrapper 79) IS
        // decoded and rendered, but a NUMBERED ISO is logged only (raw+wrapper+resId) and
        // left UNSET so the OSD shows the ISO icon with no (wrong) number until the device
        // capture pins the ladder. Emulator has no lens -> reads AUTO/invalid anyway.
        int isoRaw = -1, isoAutoMin = -1, isoAutoMax = -1, isoWrap = 79, isoRes = -1, isoNum = 0;
        bool isoOk = eng_->readModelParam("model/CAMERA", SEL_ISO, 0x1F4, &isoRaw);
        eng_->readModelParam("model/CAMERA", SEL_ISO, 0x1F5, &isoAutoMin);
        eng_->readModelParam("model/CAMERA", SEL_ISO, 0x1F6, &isoAutoMax);
        if (isoOk) { isoWrap = isoRawToWrapper(isoRaw); isoRes = isoWrapperToResId(isoWrap); isoNum = isoWrapperToNumber(isoWrap); }
        // SET_ISO carries the ACTUAL ISO INTEGER (shooting_osd.cpp:822 prints it directly;
        // 0 == AUTO). The old code left numbered ISO UNSET because it had no wrapper->number
        // table (OSD showed ISO icon with no number). Now mapped via isoWrapperToNumber
        // (shooting_osd_full.md §1 ladder). wrapper 15/79 = AUTO -> 0. An unknown wrapper
        // (isoNum 0 but not AUTO) still falls back to AUTO rather than a wrong number.
        // menu/0012: the ISO readout is the stock ISO SETTING, CmnViewProcessDataMgr group 21 (the stock
        // menu's own value: AUTO 1, ISO 100 = 6 ... 16000 = 28 in 1/3 steps, Multi Frame NR 34). The 0x1F4
        // ladder above was off by three thirds (raw 15 decoded as 500 while the camera was at 250,
        // menu/0011) and is kept for the log only. AUTO / Multi Frame NR -> 0 (= "ISO AUTO").
        int isoG = -1;
        if (eng_->cvpdmGroupRead(21, &isoG) && isoG >= 6 && isoG <= 28) {
            static const int kIsoSet[23] = { 100, 125, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1250, 1600,
                                             2000, 2500, 3200, 4000, 5000, 6400, 8000, 10000, 12800, 16000 };
            setV(out, SET_ISO, kIsoSet[isoG - 6]);
        } else setV(out, SET_ISO, 0);

        // --- battery %: model/POWER 2-STEP read (NOT model/CAMERA) -------------
        // RE-PROVEN (ACT_IconBattery sub_27D934 @viewUnified2 0x27D934): the fine percent is
        // model/POWER sel 1 paramId 0x10C, read with an INPUT ParamList {0x107 = (model/POWER
        // sel 0 paramId 0x105)}. Wired via the new Engine::readModelParamIn. (The stock code
        // buckets 0x10C >80/>50/>20/>0 for the 4 battery glyphs -> it is a 0..100 percent.)
        int batLvl = -1, batP = -1;
        bool batOk = false;
        if (eng_->readModelParam("model/POWER", 0, 0x105, &batLvl))     // step 1: sel-0 0x105 input value
            batOk = eng_->readModelParamIn("model/POWER", 1, 0x107, batLvl, 0x10C, &batP);  // step 2
        if (batOk && batP >= 0 && batP <= 100) out->batteryPct = batP;  // LIVE
        else out->batteryPct = -1;                                      // unknown -> no battery readout (menu/0012)

        // --- shots remaining + flash mark: what the stock widgets read (shooting/0004) ---
        const char *rec = modeD == 5 ? "model/STILL_REC_PANORAMA" : "model/STILL_REC";
        int shotsOk = 0, shotsN = -1;
        const bool shotsRead = eng_->readModelParam(rec, SEL_STILLREMAIN, 0x1FB, &shotsOk);
        if (shotsOk == 1 && eng_->readModelParam(rec, SEL_STILLREMAIN, 0x10A, &shotsN) && shotsN >= 0)
            out->shotsRemaining = shotsN > 9999 ? 9999 : shotsN;
        else
            out->shotsRemaining = -1;                                 // no usable card / unread -> hide
        if (out->modeMark != MODE_MARK_MOVIE) {
            // The stock media checks come before the count (display/0016 s19).
            out->mediaMark = readMediaMark(shotsRead ? shotsOk : -1, false);
            if (out->mediaMark != MEDIA_MARK_NONE) out->shotsRemaining = -1;
        } else {
            // ACT_LabelMovieRemain (0x2A827C) shows the same three images in place of the time;
            // a remaining time of -1 selects "----" (display/0016 s20).
            int left = 0;
            const int timeOk = !eng_->readModelParam("@M0D4", 35, 0x303, &left) ? -1 : left == -1 ? 0 : 1;
            out->mediaMark = readMediaMark(timeOk, true);
            if (out->mediaMark != MEDIA_MARK_NONE) out->movieRemainSec = -1;
        }
        out->mediaAbsent = out->mediaMark == MEDIA_MARK_NO_CARD;
        out->flashMark = readFlashMark(rec);
        readMarks(rec, gotMode ? modeD : -1, out);
        out->capturing = a5kinproc::stillCapturing(eng_);
        readFocusBar(rec, (fmFM == 6 || fmFM == 10) && out->modeMark != MODE_MARK_MOVIE, out);
        out->wifiStatus = WIFI_NONE;

        if (logNow) {
            logf("cam: LIVE mode0x12C=%s%d->ui%d asp=%d | focus raw%d->wrap%d ->FM%d/AF%d | area raw%d->wrap%d->ui%d | meter=%d qual=%d | ev raw%d | aelock=%d",
                 gotMode ? "" : "(x)", modeD, uiMode, gotAsp ? aspect : -1,
                 fmRaw, fmWrap, fmFM, fmAF,
                 faRaw, faWrap, faUi,
                 out->has[SET_METERING] ? out->v[SET_METERING] : -1,
                 out->has[SET_STORAGE_FMT] ? out->v[SET_STORAGE_FMT] : -1,
                 evRaw, out->v[SET_AE_LOCK]);
            logf("cam: LIVE drive raw%d->drv%d/st%d | wb raw%d->ui%d | ap=%d(valid%d) | ss %d/%d(valid%d)->%d/%d"
                 " | bat sel0-0x105=%d ->0x10C=%d(ok%d)->%d%% || iso raw%d->wrap%d resId%d num%d(autoMin%d,Max%d)"
                 " iso-set=%d media-valid%d shots=%d | ap-range=%d..%d",
                 drvRaw, drvUi, stUi, wbRaw, out->has[SET_WB] ? out->v[SET_WB] : -1,
                 apVal, apValid, ssNum, ssDen, ssValid, out->shutterNum, out->shutterDen,
                 batLvl, batP, batOk ? 1 : 0, out->batteryPct,
                 isoRaw, isoWrap, isoRes, isoNum, isoAutoMin, isoAutoMax,
                 out->has[SET_ISO] ? out->v[SET_ISO] : -1, shotsOk, out->shotsRemaining,
                 apMin, apMax);
            // Issue 2/3 instrument: capture the stock view state so the shooting-only OSD gating and
            // the "READING CAMERA" (model/CAMERA readable only when shooting is current-view) can be
            // pinned on device across modes (shooting / playback / stock-menu / app). camModelReadable
            // = did model/CAMERA mode read succeed this pass.
            logf("cam: VIEW native=%d funcMode=%d camModelReadable=%d",
                 eng_->viewIsNative(), eng_->currentFuncEventMode(), gotMode ? 1 : 0);
        }
        return true;
    }

    // Shoot Mode: what the stock mode screen (ViewModeDialGuide, viewUnified8 sub_2C16C and sub_2BFB8) does
    // when a mode is confirmed: the same stored bytes, the same model request, then the shooting view for that
    // mode. The scenes' bytes are those of the group-193 Element (viewUnified2 0x241E.. setValue). menu/0015.
    struct ModeRow { short ui; unsigned char exp, dial, auto_, scene; const char *view; short arg; };
    static const ModeRow *modeRow(int ui) {
        static const ModeRow k[] = {
            { 16, 1, 2, 0, 0, "@V083", 3 }, { 18, 2, 3, 0, 0, "@V083", 4 }, { 17, 3, 4, 0, 0, "@V083", 5 }, { 19, 4, 5, 0, 0, "@V083", 6 },
            { 0, 6, 1, 6, 0, "@V083", 1 }, { uicore::MODE_PICK_SUPERIOR, 8, 0x12, 8, 0, "@V083", 2 },
            { 2, 9, 6, 0, 1, "@V083", 9 },   { 12, 16, 7, 0, 1, "@V083", 9 }, { 31, 31, 8, 0, 1, "@V083", 9 }, { 3, 11, 9, 0, 1, "@V083", 9 },
            { 9, 14, 10, 0, 1, "@V083", 9 }, { 4, 12, 11, 0, 1, "@V083", 9 }, { 5, 13, 12, 0, 1, "@V083", 9 },
            { 23, 19, 13, 0, 1, "@V083", 9 }, { 24, 20, 14, 0, 1, "@V083", 9 },
            { uicore::MODE_PICK_MOVIE_P, 1, 0x13, 0, 0, "@V04F", 18 }, { uicore::MODE_PICK_MOVIE_A, 2, 0x13, 0, 0, "@V04F", 18 },
            { uicore::MODE_PICK_MOVIE_S, 3, 0x13, 0, 0, "@V04F", 18 }, { uicore::MODE_PICK_MOVIE_M, 4, 0x13, 0, 0, "@V04F", 18 },
            { uicore::MODE_PICK_PANORAMA, 0, 0x0F, 0, 0, "@V057", 21 },
        };
        for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) if (k[i].ui == ui) return &k[i];
        return 0;
    }
    struct ModeCall { a5kinproc::Engine *eng; const ModeRow *m; };
    static int modeOnView(void *p) {
        ModeCall *c = (ModeCall *)p;
        const ModeRow &m = *c->m;
        const int fm = c->eng->currentFuncEventMode();
        if (!a5kinproc::resyncFuncModeAllowed(fm)) return -1;              // only from a shooting screen
        if (a5kinproc::stillCapturing(c->eng)) return -3;                  // a change now loses the picture
        int rec = -1;
        if (c->eng->readModelParam("@M0D4", 1, 0x101, &rec) && rec > 0) return -2;   // not while a movie is recorded
        typedef int (*bk_wr)(unsigned, const void *);
        bk_wr wr = (bk_wr)((c->eng->libObj() + OFF_Bkup_Write) | 1);
        const bool movie = m.dial == 0x13;
        if (m.scene) {
            // Stock first enters Scene Selection with the stored scene, then its list stores the new one.
            typedef int (*bk_rd)(unsigned, void *);
            bk_rd rd = (bk_rd)((c->eng->libObj() + OFF_Bkup_Read) | 1);
            unsigned char dial[64] = { 0 }, last[64] = { 0 };
            if (rd(0x010708BF, dial) == 0 && rd(0x0107015E, last) == 0 && (dial[0] < 6 || dial[0] > 14)) wr(0x01070009, last);
            wr(0x0107015E, &m.exp);
        } else if (m.exp) {
            wr(movie ? 0x01070314 : 0x01070009, &m.exp);                     // the movie view reads its P/A/S/M from 0x314
        }
        wr(0x010708BF, &m.dial);
        if (m.auto_) wr(0x01070A5E, &m.auto_);
        if (m.exp) c->eng->modelSet1("model/CAMERA", 0x10, 0x12A, m.exp);
        else c->eng->modelSet1("model/STILL_REC_PANORAMA", 0x2E, 0x1DF, 0);
        if (m.scene) {
            const unsigned char off = 0;
            wr(0x0107019D, &off);
            c->eng->modelSet1("model/STILL_REC", 0x18, 0x171, 0);
        }
        c->eng->openStockView(m.view, m.arg);
        return 1;
    }
    bool setShootMode(int ui) {
        const ModeRow *m = modeRow(ui);
        if (!m || !eng_ || !eng_->ok() || a5kinproc::resyncPending()) return false;   // (as in applySetting)
        ModeCall c = { eng_, m };
        int r = 0, vr = a5kinproc::callOnViewThread(eng_, modeOnView, &c, sizeof c, &r);
        logf("cam: shoot mode %d -> dial %d, 0x12A %d, %s %d: vt %d ret %d", ui, m->dial, m->exp, m->view, m->arg, vr, r);
        return vr == a5kinproc::VT_RAN && r == 1;
    }

    // SET (catalog, the OSD quick bar / dial): every route below is the stock menu item's own
    // CmnViewProcessDataMgr group (Element setValue: the value the stock menu stores, menu/0012), accepted
    // only when the group read-back shows it. A setting with no group route returns false (honest).
    bool setSetting(int catalogId, int val) {
        // Group-mapped catalog settings also reachable through the OSD quick bar
        // (shooting_osd.cpp kQbSlots) drive the CmnViewProcessDataMgr group route, not SDCom.
        // In-guest SDCom is blocked, so without this the metering quick bar silently no-ops in
        // the emulator even though a read-back-verified in-process route exists (TRACKB §23.3).
        // catalog value -> group internal maps are the confirmed apply_gen tables (items 29 / 2).
        // RAM-only + read-back guarded: a wrong map or a mode-inhibited write just returns false.
        // FOCUS MODE / AF MODE: the engine focus value is a single enum read via PATH B
        // eventId 13 (0=AF-S 2=AF-C 4=DMF 6=MF). uicore drives it as two catalog settings
        // (SET_FOCUS_MODE auto/manual/dmf + SET_AF_MODE af-s/af-c); set() carries only one,
        // so read the CURRENT focus raw to preserve the other half, recombine, and write the
        // SAME CmnViewProcessDataMgr singleton via group 13 (the write path metering/storage
        // already use) + read-back. PROOF CASE for the SET->engine route: toggling AF<->MF
        // here must make the group-13 read-back change. RAM-only, reversible, read-back guarded.
        if (catalogId == SET_FOCUS_MODE || catalogId == SET_AF_MODE) {
            if (!eng_ || !eng_->ok()) return false;
            int cur = -1, curFM = 0, curAF = 1;
            if (eng_->cvpdmGroupRead(EV_FOCUSMODE, &cur) && cur >= 0) focusRawToUi(cur, &curFM, &curAF);
            int fm = (catalogId == SET_FOCUS_MODE) ? val : curFM;
            int af = (catalogId == SET_AF_MODE)    ? val : curAF;
            int raw = focusUiToRaw(fm, af);
            int rb = groupSetChecked(EV_FOCUSMODE, raw);
            logf("cam: set focus cat%d val%d (fm%d af%d) -> group13 raw%d read-back %d",
                 catalogId, val, fm, af, raw, rb);
            return rb == raw;
        }
        // DRIVE: eventId-7 raw is the engine drive code (settings_tree DriveMode `15=`),
        // read via PATH B. Write the inverse (driveUiToRaw) through CmnViewProcessDataMgr
        // group 7 + read-back. Same W1 route-B path as metering/focus (RE_SETTINGS §2 grp7
        // -> SET_DRIVE_MODE_CMD). RAM-only, reversible, read-back guarded.
        if (catalogId == SET_DRIVE) {
            if (!eng_ || !eng_->ok()) return false;
            int raw = driveUiToRaw(val);
            if (raw < 0) return false;
            int rb = groupSetChecked(7, raw);
            logf("cam: set drive val%d -> group7 raw%d read-back %d", val, raw, rb);
            return rb == raw;
        }
        // EXPOSURE COMPENSATION: eventId-20 raw, 0 EV = raw 15, 1/3-EV steps (PROVEN numeric).
        // readState decodes uiEv = 15 - raw, so the write is raw = 15 - uiEv. Group 20 +
        // read-back. (SET_EV is also dial-driven; the menu item routes here too.)
        if (catalogId == SET_EV) {
            if (!eng_ || !eng_->ok()) return false;
            int raw = 15 - val;
            if (raw < 0 || raw > 30) return false;
            int rb = groupSetChecked(20, raw);
            logf("cam: set EV val%d -> group20 raw%d read-back %d", val, raw, rb);
            return rb == raw;
        }
        // FOCUS AREA: eventId-187 raw is the engine area code, read via PATH B (EV_FOCUSAREA,
        // the exact read slot WrapperFocusArea::getFocusArea uses). Write the inverse
        // (focusAreaUiToRaw) through CmnViewProcessDataMgr group 187 + read-back -- the SAME
        // W1 route-B path metering/drive use. Emulator round-trip provable; label semantic [?].
        if (catalogId == SET_FOCUS_AREA) {
            if (!eng_ || !eng_->ok()) return false;
            int raw = focusAreaUiToRaw(val);
            if (raw < 0) { logf("cam: set focus-area val%d -> no engine raw (reject)", val); return false; }
            int rb = groupSetChecked(EV_FOCUSAREA, raw);
            logf("cam: set focus-area val%d -> group187 raw%d read-back %d", val, raw, rb);
            return rb == raw;
        }
        // White Balance uses the stock list's group 23 options (menu/0012).
        if (catalogId == SET_WB) {
            if (!eng_ || !eng_->ok()) return false;
            int raw = wbUiToGroupOption(val);
            if (raw < 0) { logf("cam: set WB val%d -> no engine raw (reject)", val); return false; }
            int rb = groupSetChecked(23, raw);
            logf("cam: set WB val%d -> group23 raw%d read-back %d", val, raw, rb);
            return rb == raw;
        }
        // ISO: the stock ISO item, group 21 (AUTO 1, 100 = 6 ... 16000 = 28). val = ISO integer, 0 = AUTO.
        if (catalogId == SET_ISO) {
            if (!eng_ || !eng_->ok()) return false;
            static const int kIso[23] = { 100, 125, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1250, 1600,
                                          2000, 2500, 3200, 4000, 5000, 6400, 8000, 10000, 12800, 16000 };
            int raw = val == 0 ? 1 : -1;
            for (int i = 0; i < 23 && raw < 0; i++) if (kIso[i] == val) raw = 6 + i;
            if (raw < 0) { logf("cam: set ISO %d -> not an a5000 ISO (reject)", val); return false; }
            int rb = groupSetChecked(21, raw);
            logf("cam: set ISO %d -> group21 raw%d read-back %d", val, raw, rb);
            return rb == raw;
        }
        if (catalogId == SET_METERING || catalogId == SET_STORAGE_FMT) {
            int group, internal = -1;
            if (catalogId == SET_METERING) {                 // group 22: multi0->2, cw2->1, spot3->4
                group = 22;
                if (val == 0) internal = 2; else if (val == 2) internal = 1; else if (val == 3) internal = 4;
            } else {                                         // group 2: jpeg0->Fine3, raw1->0, rawjpeg2->1
                group = 2;                                   // (2 = Extra fine, not an a5000 option)
                if (val == 0) internal = 3; else if (val == 1) internal = 0; else if (val == 2) internal = 1;
                int cur = -1;                                // jpeg: keep the current JPEG grade (Fine/Std)
                if (val == 0 && eng_ && eng_->ok() && eng_->cvpdmGroupRead(2, &cur) && cur >= 2 && cur <= 4) return true;
            }
            if (internal < 0 || !eng_ || !eng_->ok()) return false;
            int rb = groupSetChecked(group, internal);
            logf("cam: set catalog %d group %d = %d -> read-back %d", catalogId, group, internal, rb);
            return rb == internal;
        }
        if (catalogId != SET_EXPOSURE_MODE) return false;
        return setShootMode(val);
    }

    // Menu commit (docs/RE/menu/0012): an ENUM row's option -> the engine value of the item's group,
    // written through the stock Element (whitelist-gated, read back). APPLY_OK only on a matching
    // read-back; a value the engine refuses in the current state is APPLY_REJECTED (the stock menu
    // greys the same value there). Hand-off rows are not values (systemAction runs them).
    static bool directFnOption(const MenuItem &mi, int value) {
        if (mi.route != MR_STOCK_ITEM || value < 0 || value >= mi.nOpts) return false;
        const int raw = mi.opts[value].eng;
        // These Fn controls use the same measured settings groups as the shooting OSD.
        return mi.group == 7 || mi.group == 31 ||
               (mi.group == 23 && raw >= 0 && raw <= 10) ||
               (mi.group == 187 && (raw == 0 || raw == 1 || (raw >= 3 && raw <= 6)));
    }

    int applySetting(int item, int value) {
        if (item < 0 || item >= MENU_ITEMS) return APPLY_UNMAPPED;
        const MenuItem &mi = kMenuItems[item];
        if (mi.type == MT_ENUM && mi.route == MR_MODEL) return applyModelPage(item, value);
        if ((mi.type != MT_ENUM || mi.route != MR_GROUP) && !directFnOption(mi, value)) return APPLY_LOCAL;
        if (value < 0 || value >= mi.nOpts || mi.group < 0) return APPLY_UNMAPPED;
        if (!eng_ || !eng_->ok()) return APPLY_NO_ROUTE;
        int raw = mi.opts[value].eng;
        if (isKey(item, "image-size")) {                  // size class -> raw of the live aspect
            int asp = -1;
            int base = eng_->cvpdmGroupRead(1, &asp) ? imageSizeBase(asp) : -1;
            if (base < 0) { logf("cam: apply %s -> aspect unreadable (%d), refused", mi.key, asp); return APPLY_REJECTED; }
            raw = base + raw;
        }
        // The stock menu never lets a greyed item or option be picked (menu/0011: SteadyShot with the
        // kit lens is greyed in stock, yet a direct Element setValue still stored Off). Refuse here too,
        // so every caller (menu, quick bar, debug channel) gets the stock behaviour.
        int av = itemAvail(item, -1), avo = itemAvail(item, value);
        if (av == AV_GREYED || av == AV_HIDDEN || avo == AV_GREYED || avo == AV_HIDDEN) {
            logf("cam: apply S%02d %s opt%d -> greyed in stock (item %d opt %d), refused", mi.stock, mi.key, value, av, avo);
            return APPLY_REJECTED;
        }
        if (mi.group == 32) {
            if (!resyncBeforeWrite(32)) return APPLY_REJECTED;
            const int level = raw ? 4 - raw : 0;          // group 1 High, 2 Mid, 3 Low; stored 1 to 3 from Low
            const bool sent = eng_->softSkin(level);
            int now = -1;
            for (int i = 0; sent && now != raw && i < 30; ++i) {
                usleep(100 * 1000);
                uicore::beat();
                if (!eng_->cvpdmGroupRead(32, &now)) now = -1;
            }
            logf("cam: soft skin raw %d level %d -> sent %d read-back %d", raw, level, sent, now);
            return now == raw ? APPLY_OK : APPLY_REJECTED;
        }
        bool invoked = false;
        const bool deferredReadback = mi.group == EV_FOCUSAREA || mi.group == 31 || isKey(item, "zoom-setting");
        int rb = groupSetChecked(mi.group, raw, -1, deferredReadback ? &invoked : 0);
        logf("cam: apply S%02d %s opt%d (%s) -> group %d raw %d read-back %d", mi.stock, mi.key, value,
             mi.opts[value].label, mi.group, raw, rb);
        if (rb == raw) return APPLY_OK;
        // Focus Area, Face Detection and Zoom Setting can post a change before the synchronous check sees it.
        return invoked ? APPLY_PENDING : APPLY_REJECTED;
    }

    // MR_MODEL row (menu/0012 s3.4, Lens Comp.): the stock menu page's own call,
    // CmnMRUtil::requestModelExecute("model/CAMERA", cmd, {param = value}), which runs the model case
    // and stores the value itself (CmnMRUtil write_backup). We write nothing to Backup; the stored id is
    // only READ back (Bkup_Read) to confirm, polled like a group write. arg = "param:backupId".
    static bool modelArg(const MenuItem &mi, unsigned *param, unsigned *bk) {
        if (!mi.arg) return false;
        char *e = 0;
        *param = (unsigned)strtoul(mi.arg, &e, 0);
        if (!e || *e != ':') return false;
        *bk = (unsigned)strtoul(e + 1, 0, 0);
        return *param && (*bk >> 16) == 0x107;
    }
    int modelPageRead(const MenuItem &mi) {
        unsigned param, bk; unsigned char b[4];
        if (!modelArg(mi, &param, &bk) || !storeRead(bk, b)) return -1;
        return b[0];
    }
    int applyModelPage(int item, int value) {
        const MenuItem &mi = kMenuItems[item];
        unsigned param, bk;
        if (value < 0 || value >= mi.nOpts || !modelArg(mi, &param, &bk)) return APPLY_UNMAPPED;
        if (!eng_ || !eng_->ok()) return APPLY_NO_ROUTE;
        if (a5kinproc::resyncPending()) {
            logf("cam: apply %s -> engine not re-synced after the card reload, refused", mi.key);
            return APPLY_REJECTED;
        }
        int v = mi.opts[value].eng;
        int r = eng_->mrModelSet1("model/CAMERA", (unsigned long)mi.group, param, v);
        int rb = -1;
        for (int i = 0; i < 30 && r == 0; i++) {
            usleep(100 * 1000);
            uicore::beat();                                   // the worker waits here: keep the heartbeat (input/0004)
            if ((rb = modelPageRead(mi)) == v) break;
        }
        logf("cam: apply S%02d %s opt%d (%s) -> CmnMRUtil model/CAMERA cmd 0x%x {0x%x=%d} ret %d, stored 0x%08x = %d",
             mi.stock, mi.key, value, mi.opts[value].label, mi.group, param, v, r, bk, rb);
        return rb == v ? APPLY_OK : APPLY_REJECTED;
    }

    // settings/0005 §3: a write before the re-sync would store the engine's boot values back.
    bool resyncBeforeWrite(int group) {
        if (!a5kinproc::resyncPending()) return true;
        char why[160] = "";
        if (a5kinproc::engineResync(eng_, logf, why, sizeof why) != a5kinproc::RESYNC_OK) {
            logf("cam: settings reloaded from the card, engine not re-synced (%s) -> group %d write refused", why, group);
            return false;
        }
        logf("cam: engine re-synced before the first setting write (%s)", why);
        return true;
    }

    // ---- options with values of their own (settings/0007) ----
    static int wbPreset(int raw) { return raw <= 11 ? raw + 1 : raw; }        // group 23 -> wrapper enum
    // Creative Style axes: one signed byte per style in three tables of the group-25 Element.
    static unsigned styleProp(int axis, int style) {
        static const unsigned char contrast[] = { 0x35, 0x36, 0x3a, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x37, 0x38, 0x39 };
        if (style < 0 || style > 13 || style == 12) return 0;
        return 0x01070700u + contrast[style == 13 ? 12 : style] + 13u * axis;
    }
    // Picture Effect: @M00B 0x5B takes the effect kind and, for some kinds, one variant parameter. The
    // stock picker remembers the last variant of each kind in a property of its own.
    struct Effect { int kind, param, variant; unsigned prop; };
    static Effect effectOf(int raw) {
        static const struct { signed char first, last, kind; short param; unsigned prop; } rows[] = {
            { 0, 0, 0, 0, 0 }, { 2, 6, 1, 0x2B6, 0x010706EB }, { 7, 7, 2, 0, 0 }, { 9, 10, 3, 0x2B9, 0x010706E8 }, { 11, 11, 4, 0, 0 }, { 12, 12, 5, 0, 0 },
            { 14, 17, 6, 0x2BC, 0x010706E6 }, { 18, 18, 7, 0, 0 }, { 20, 22, 8, 0x2C2, 0x010706EA }, { 24, 26, 9, 0x2C5, 0x010706E7 }, { 27, 27, 10, 0, 0 },
            { 29, 35, 11, 0x2C8, 0x010706E4 }, { 36, 36, 12, 0, 0 }, { 38, 40, 13, 0x32C, 0x01070A08 } };
        static const signed char miniature[] = { 0, 4, 5, 6, 3, 2, 1 };
        for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; ++i) {
            if (raw < rows[i].first || raw > rows[i].last) continue;
            Effect e = { rows[i].kind, rows[i].param, raw - rows[i].first, rows[i].prop };
            if (e.kind == 3) e.variant = 1 - e.variant;
            if (e.kind == 11) e.variant = miniature[e.variant];
            return e;
        }
        Effect none = { -1, 0, 0, 0 };
        return none;
    }

    int readTune(int item, int option, int *v) {
        if (item < 0 || item >= MENU_ITEMS || !eng_ || !eng_->ok()) return 0;
        const MenuItem &mi = kMenuItems[item];
        if (option < 0 || option >= mi.nOpts) return 0;
        const int raw = mi.opts[option].eng;
        unsigned char b[4];
        if (mi.group == 120) {
            if (raw != 1 || !storeRead(0x01070055, b) || b[0] > 4) return 0;
            v[0] = (int)b[0] - 2;
            return 1;
        }
        if (mi.group == 25) {
            for (int i = 0; i < 3; ++i) {
                const unsigned prop = styleProp(i, raw);
                if (!prop || !storeRead(prop, b)) return 0;
                v[i] = (signed char)b[0];
                if (v[i] < -3 || v[i] > 3) return 0;
            }
            return 3;
        }
        if (mi.group == 26) {                             // the option of this kind that was used last
            const Effect want = effectOf(raw);
            if (!want.prop || !storeRead(want.prop, b)) return 0;
            for (int i = 0; i < mi.nOpts; ++i) {
                const Effect e = effectOf(mi.opts[i].eng);
                if (e.kind == want.kind && e.variant == b[0]) { v[0] = i; return 1; }
            }
            return 0;
        }
        if (mi.group == 23) {
            int kelvin = 0, ab = 0, gm = 0;
            if (!eng_->whiteBalance(false, wbPreset(raw), &kelvin, &ab, &gm)) return 0;
            if (ab < -7 || ab > 7 || gm < -7 || gm > 7) return 0;
            v[0] = ab; v[1] = gm;
            if (raw != 11) return 2;
            v[2] = kelvin;
            return 3;
        }
        return 0;
    }

    int applyTune(int item, int option, const int *v, bool verify) {
        if (item < 0 || item >= MENU_ITEMS) return APPLY_UNMAPPED;
        const MenuItem &mi = kMenuItems[item];
        if (option < 0 || option >= mi.nOpts) return APPLY_UNMAPPED;
        if (!eng_ || !eng_->ok()) return APPLY_NO_ROUTE;
        if (mi.group != 120 && mi.group != 25 && mi.group != 23 && mi.group != 26) return APPLY_UNMAPPED;
        const int raw = mi.opts[option].eng;
        const int whole = itemAvail(item, -1), one = itemAvail(item, option);
        if (whole == AV_GREYED || whole == AV_HIDDEN || one == AV_GREYED || one == AV_HIDDEN) return APPLY_REJECTED;
        if (!resyncBeforeWrite(mi.group)) return APPLY_REJECTED;
        bool sent = false;
        if (mi.group == 120) {
            int now = -1;
            sent = (eng_->cvpdmGroupRead(120, &now) && now == raw) || eng_->cvpdmGroupWrite(120, raw);
            if (sent && raw == 1 && v[0] >= -2 && v[0] <= 2)
                sent = eng_->modelSet1("@M006", 0x11, 0x12006011, v[0] + 2) == 0;
        } else if (mi.group == 25) {
            for (int i = 0; i < 3; ++i) if (v[i] < -3 || v[i] > 3) return APPLY_REJECTED;
            sent = styleProp(0, raw) && eng_->styleWrite(raw, v[0], v[1], v[2]);
        } else if (mi.group == 23) {
            int ab = v[0], gm = v[1], kelvin = raw == 11 ? v[2] : 0;
            sent = eng_->whiteBalance(true, wbPreset(raw), &kelvin, &ab, &gm);
        } else {
            const Effect e = effectOf(raw);
            if (e.prop && !eng_->settingWrite(e.prop, e.variant)) return APPLY_REJECTED;
            sent = e.kind >= 0 && eng_->modelSet2("@M00B", 0x5B, 0x2B3, e.kind, e.param, e.variant) == 0;
        }
        bool same = false;
        for (int i = 0; sent && verify && !same && i < 50; ++i) {
            usleep(100 * 1000);
            uicore::beat();
            int now = -1, got[TUNE_AXES] = {};
            if (!eng_->cvpdmGroupRead(mi.group, &now) || now != raw) continue;
            const int n = mi.group == 26 ? 0 : readTune(item, option, got);
            same = true;
            for (int a = 0; a < n; ++a) same = same && got[a] == v[a];
        }
        logf("cam: tune S%02d %s opt%d raw %d {%d %d %d} -> %s", mi.stock, mi.key, option, raw, v[0], v[1], v[2],
             !sent ? "refused" : !verify ? "sent" : same ? "read back" : "not read back");
        return !sent ? APPLY_REJECTED : !verify || same ? APPLY_OK : APPLY_PENDING;
    }

    // Live option index of an ENUM row (reverse direction: a value set in the stock menu or kept from
    // a previous session shows in our menu). -1 = unreadable / a value with no option on this model.
    int readSettingOption(int item) { return readNativeOption(item, true); }
    int readSettingOptionForConfirmation(int item) { return readNativeOption(item, false); }

    int readNativeOption(int item, bool displayFallback) {
        if (item < 0 || item >= MENU_ITEMS) return -1;
        const MenuItem &mi = kMenuItems[item];
        if (mi.route == MR_PB) {
            if (mi.group == 111) {                             // image index: Backup 1 = 30 images, else 12
                unsigned char count = 0;
                if (!eng_ || !eng_->storeByte(0x01070042, &count)) return -1;
                for (int i = 0; i < mi.nOpts; ++i) if (mi.opts[i].eng == (count == 1 ? 18 : 19)) return i;
            }
            if (mi.group != 110) return -1;
            // Stock playback initialization modes map to the S70 action codes.
            const int modeToCode[] = { 9, 10, 11, 8 };
            int mode = a5kinproc::stockPlaybackViewMode(eng_);
            if (mode < 0 || mode >= 4) return -1;
            for (int i = 0; i < mi.nOpts; ++i)
                if (mi.opts[i].eng == modeToCode[mode]) return i;
            return -1;
        }
        if (mi.type == MT_ENUM && mi.route == MR_MODEL) {
            int raw = modelPageRead(mi);
            for (int i = 0; i < mi.nOpts; i++) if (mi.opts[i].eng == raw) return i;
            return -1;
        }
        bool shown = mi.type == MT_ACTION && mi.nOpts > 0;         // hand-off row: the value is only displayed
        if ((mi.type != MT_ENUM && !shown) || mi.group < 0 || !eng_ || !eng_->ok()) return -1;
        if (eng_->cvpdmCall(a5kinproc::Engine::CVPDM_CURINV, mi.group)) return -1;   // no meaning in this mode: the stock shows "-"
        int raw = -1;
        if (!eng_->cvpdmGroupRead(mi.group, &raw)) return -1;
        if (displayFallback && isKey(item, "zoom-setting") && raw < 0) raw = 0;       // with RAW the Element answers -1 and the stock shows "Optical zoom only"
        if (isKey(item, "image-size")) raw = (raw >= 21 && raw <= 26) ? (raw - 21) % 3 : -1;   // -> class
        for (int i = 0; i < mi.nOpts; i++) if (mi.opts[i].eng == raw) return i;
        return -1;
    }

    // What ViewSettingMenu does when it opens, before its Elements are asked (docs/RE/menu/0013): bring
    // up the browser model through setInitForPlay + setInitForRec (resync.cpp browserPrepare). Without it
    // the playback Elements grey themselves in a session that never opened the stock menu.
    // Runs on a thread of its own (boot/0029 s5b): on the UI worker the two view-thread calls plus the
    // @M010 wait (up to 4 s) stalled the frame loop, the input heartbeat went stale and keys pressed then
    // reached the stock camera. If the stock is not on a shooting screen (e.g. funcMode 23) the prep is
    // retried every second until it is (up to 2 min) instead of being skipped for the session; the menu
    // re-reads availability when it has been made (prepDone()).
    static void *prepThread(void *arg) {
        a5kinproc::Engine *eng = (a5kinproc::Engine *)arg;
        for (int i = 0; i < 120 && !s_prepStop; i++) {
            a5kinproc::ResyncLog lg = 0; if (i == 0 || i % 20 == 0) lg = logf;
            int r = a5kinproc::browserPrepare(eng, lg);
            if (r != -2) {                                // made / not needed / hard failure: done
                if (i > 0) logf("menu-prep: result %d on retry %d", r, i);
                if (r == 1) invalidateMenuRows();
                break;
            }
            struct timespec t = { 1, 0 }; nanosleep(&t, 0);
        }
        s_prepRunning = 0;
        return 0;
    }
    static volatile int s_prepRunning;
    static volatile int s_prepStop;
    static volatile int s_prepGen;
    void menuOpened() {
        if (!eng_ || !eng_->ok() || s_prepStop) return;
        if (!__sync_bool_compare_and_swap(&s_prepRunning, 0, 1)) return;
        pthread_t t;
        if (pthread_create(&t, 0, prepThread, eng_) == 0) pthread_detach(t);
        else s_prepRunning = 0;
    }
    bool opBegin(int op) { return a5kinproc::opBegin(eng_, op); }
    void opStatus(OpStatus *out) { a5kinproc::opStatus(eng_, out); }
    void opAnswer(bool yes) { a5kinproc::opAnswer(eng_, yes); }
    void opEnd() { a5kinproc::opEnd(eng_); }
    AppCatalog *appCatalog() { return a5kinproc::appOps(); }
    MediaLink *mediaLink() { return a5kinproc::linkOps(eng_); }
    Wireless *wireless() { return a5kinproc::wirelessOps(eng_); }
    void opStep(int dir) { a5kinproc::opStep(eng_, dir); }

    // ---- clock, area, DISP button, Lock-on target (menu/0019, menu/0021) ----
    bool readClock(ClockValue *v) {
        static const char *const M = "@M018";
        static const unsigned ids[] = { 0x101, 0x102, 0x103, 0x104, 0x105, 0x106 };
        if (!eng_ || !eng_->ok()) return false;
        int t[6], dst = 0;
        unsigned char format = 0;
        bool valid = false;
        const bool first = a5kinproc::clockAsked();             // not set yet: the date reads, the rest may not
        if ((!first && (!eng_->readModelBool(M, 0, 0x100, &valid) || !valid)) || eng_->readModelParams(M, 0, ids, t, 6) != 6) return false;
        const bool area = eng_->readModelParamIn(M, 3, 0x107, 0, 0x108, &v->offset);
        const bool summer = eng_->readModelParamIn(M, 4, 0x107, 0, 0x109, &dst, true);
        if (first && !area) v->offset = 540;
        if (first && !summer) dst = 0;
        if ((!first && (!area || !summer)) || !eng_->storeByte(0x01070040, &format)) return false;
        v->year = t[0]; v->month = t[1]; v->day = t[2]; v->hour = t[3]; v->minute = t[4]; v->second = t[5];
        v->dst = dst != 0;
        v->format = format & 3;
        if (!eng_->readModelParam(M, 5, 0x10A, &v->dstMinutes)) v->dstMinutes = 60;
        if (!eng_->readModelParam(M, 1, 0x101, &v->minYear)) v->minYear = 2013;
        return v->month >= 1 && v->month <= 12 && v->day >= 1 && v->day <= 31;
    }
    static long clockMinutes(const ClockValue &v) {
        return ((v.year * 12L + v.month) * 31 + v.day) * 1440 + v.hour * 60 + v.minute;
    }
    bool writeClock(const ClockValue &want) {
        ClockValue now;
        if (!readClock(&now) || !resyncBeforeWrite(143)) return false;
        if (a5kinproc::clockAsked())                          // the model takes its first clock as one command
            return a5kinproc::setFirstClock(eng_, &want) &&
                   (want.format == now.format || eng_->settingWrite(0x01070040, want.format));
        const bool area = want.offset != now.offset, dst = want.dst != now.dst;
        bool sent = true;
        if (want.format != now.format) sent = eng_->settingWrite(0x01070040, want.format);
        if (area) {
            const int home[] = { 0x107, 0 }, offset[] = { 0x107, 0, 0x108, want.offset };
            sent = sent && eng_->modelSetN("@M018", 5, home, 1) >= 0 && eng_->modelSetN("@M018", 6, offset, 2) >= 0;
        }
        if (area || dst) {
            const int summer[] = { 0x107, 0, 0x109 | a5kinproc::Engine::AS_BOOL, want.dst };
            sent = sent && eng_->modelSetN("@M018", 7, summer, 2) >= 0;
        }
        if (area || dst || clockMinutes(want) != clockMinutes(now)) {
            const int t[] = { 0x101, want.year, 0x102, want.month, 0x103, want.day, 0x104, want.hour, 0x105, want.minute, 0x106, want.second };
            sent = sent && eng_->modelSetN("@M018", 4, t, 6) >= 0;
        }
        bool same = false;
        for (int i = 0; sent && !same && i < 30; ++i) {
            usleep(100 * 1000);
            uicore::beat();
            if (!readClock(&now)) continue;
            const long late = clockMinutes(now) - clockMinutes(want);
            same = now.offset == want.offset && now.dst == want.dst && now.format == want.format && late >= 0 && late <= 1;
        }
        logf("cam: clock %04d-%02d-%02d %02d:%02d area %d dst %d format %d -> %s", want.year, want.month, want.day, want.hour,
             want.minute, want.offset, want.dst, want.format, same ? "read back" : "not read back");
        return same;
    }
    bool setDisplayMask(unsigned mask) {
        static const unsigned props[DISP_COUNT] = { 0x010706DE, 0x010706E2, 0x010706E1, 0x010706DF };
        if (!mask || !eng_ || !eng_->ok() || !resyncBeforeWrite(52)) return false;
        bool same = true;
        for (int i = 0; i < DISP_COUNT; ++i) {
            unsigned char b[4];
            const int want = mask >> i & 1;
            same = same && eng_->settingWrite(props[i], want) && storeRead(props[i], b) && b[0] == want;
        }
        logf("cam: DISP button mask %x -> %d", mask, same);
        return same;
    }
    void lockOnAim(bool on) {
        if (!eng_ || !eng_->ok()) return;
        const int focus[] = { 0x1BF, on ? 1 : 2, 0x1C0, 0 }, frame[] = { 0x212, on ? 1 : 0 };
        eng_->modelSetN("@M00B", 0x30, focus, 2);
        eng_->modelSetN("@M00F", 0x37, frame, 1);
        if (!on) a5kinproc::g_liveFramesOn = 1;
    }
    bool lockOnTarget() {
        int aspect = 0;
        if (!eng_ || !eng_->ok()) return false;
        eng_->readModelParam("@M00F", 22, 0x156, &aspect);
        const int r = eng_->lockOnTarget(320, aspect == 1 ? 214 : 240);
        logf("cam: lock-on target, aspect %d -> %d", aspect, r);
        return r >= 0;
    }
    // ---- AF Micro Adj. and face registration (menu/0022) ----
    void afAdjustAim(bool on) { lockOnAim(on); }              // the stock screen sends the same two commands
    bool readAfAdjust(AfAdjust *v) {
        typedef a5kinproc::Engine E;
        int kind = 0, state = 0, lens = 0, valid = 0;
        unsigned char stored = 0;
        if (!eng_ || !eng_->ok() || !eng_->storeByte(0x01070716, &stored)) return false;
        eng_->readModelParam("@M00B", 115, 0x30B, &kind);
        eng_->readModelParam("@M00B", 95, 0x2AC, &state);
        eng_->readModelParam("model/CAMERA", 96, 0x2B1, &valid);
        const bool lensId = valid && eng_->readModelParam("model/CAMERA", 96, 0x2B2, &lens) && eng_->afAdjTable(E::AFA_VALID, lens) != 0;
        v->on = state == 1 || (state != 2 && stored == 1);
        v->supported = lensId && kind != 0 && kind != 2;
        v->lenses = eng_->afAdjTable(E::AFA_COUNT);
        v->settable = lensId && (v->lenses < 30 || eng_->afAdjTable(E::AFA_KNOWN, lens) != 0);
        v->amount = lensId ? eng_->afAdjTable(E::AFA_GET, lens) : 0;
        return true;
    }
    bool afAdjustIs(bool on, int amount, const char *what) {
        AfAdjust now;
        unsigned char stored = 0;
        bool same = false;
        for (int i = 0; !same && i < 30; ++i) {
            usleep(100 * 1000);
            uicore::beat();
            same = readAfAdjust(&now) && now.on == on && now.amount == amount && eng_->storeByte(0x01070716, &stored) && (stored == 1) == on;
        }
        logf("cam: AF micro adjustment %s on %d amount %d -> on %d amount %d lenses %d %s", what, on, amount, now.on, now.amount, now.lenses,
             same ? "read back" : "not read back");
        return same;
    }
    bool setAfAdjust(bool on, int amount) {
        AfAdjust now;
        if (amount < -20 || amount > 20 || !readAfAdjust(&now) || !resyncBeforeWrite(78)) return false;
        bool sent = true;
        if (on != now.on) sent = eng_->settingWrite(0x01070716, on) && eng_->modelSet1("@M00B", 0x5A, 0x2AB, on ? 1 : 2) >= 0;
        if (sent && on && amount != now.amount) {
            int lens = 0;
            if (!now.supported || !now.settable || !eng_->readModelParam("model/CAMERA", 96, 0x2B2, &lens)) return false;
            sent = eng_->modelSet1("@M00B", 0x5A, 0x2AE, amount) >= 0;
            eng_->afAdjTable(a5kinproc::Engine::AFA_SET, lens, amount);
        }
        return sent && afAdjustIs(on, amount, "set");
    }
    bool clearAfAdjust() {
        AfAdjust now;
        if (!readAfAdjust(&now) || !resyncBeforeWrite(78)) return false;
        const int zero[] = { 0x2AE, 0, 0x2AB, now.on ? 1 : 2 };
        const bool sent = eng_->modelSetN("@M00B", 0x5A, zero, 2) >= 0 && eng_->settingWrite(0x01070716, now.on);
        eng_->afAdjTable(a5kinproc::Engine::AFA_RESET);
        return sent && afAdjustIs(now.on, 0, "clear") && eng_->afAdjTable(a5kinproc::Engine::AFA_COUNT) == 0;
    }
    bool faceOpen() { return resyncBeforeWrite(76) && a5kinproc::faceOpen(eng_); }
    void faceClose() { a5kinproc::faceClose(eng_); }
    FaceState faceState() { return a5kinproc::faceState(eng_); }
    bool faceList(FaceList *out) { return a5kinproc::faceList(eng_, out); }
    bool facePicture(int id, unsigned char *yuv) { return a5kinproc::facePicture(id, yuv); }
    bool faceEdit(int what, int place, int before) { return a5kinproc::faceEdit(eng_, what, place, before); }
    bool faceCapture(bool on) { return a5kinproc::faceCapture(eng_, on); }
    void faceAnswer(bool save) { a5kinproc::faceAnswer(eng_, save); }

    int takeOpRequest() { return a5kinproc::takeOpRequest(); }
    bool clockStartAsked() { return a5kinproc::clockAsked(); }
    void clockStartEnd() { if (eng_ && a5kinproc::clockAsked()) a5kinproc::setFirstClock(eng_, 0); }
    bool notice(Notice *out) { return a5kinproc::coverNotice(out); }
    bool stockScreenOpen() { return a5kinproc::handToStock_active(); }
    static void invalidateMenuRows() { __sync_fetch_and_add(&s_prepGen, 1); }
    int menuPrepGen() { return __sync_fetch_and_add(&s_prepGen, 0) + a5kinproc::playbackRestores(); }

    // Stock availability (docs/RE/menu/0012 s2): the item's Element answers isDisable / isGrayedOut
    // (row) and isValueDisable / isValueGrayedOut (option) -- the calls the stock menu makes to hide
    // or grey them. Read-only. Rows without a group (view hand-offs) are always available.
    int itemAvail(int item, int opt) {
        if (item < 0 || item >= MENU_ITEMS || !eng_ || !eng_->ok()) return AV_UNKNOWN;
        const MenuItem &mi = kMenuItems[item];
        if (mi.group < 0 || mi.route == MR_MODEL) return AV_OK;   // MR_MODEL: group is a model cmd, no Element
        bool ok1 = false, ok2 = false;
        if (opt < 0) {
            int dis = eng_->cvpdmCall(a5kinproc::Engine::CVPDM_DIS, mi.group, 0, &ok1);
            int gr  = eng_->cvpdmCall(a5kinproc::Engine::CVPDM_GREY, mi.group, 0, &ok2);
            if (!ok1 && !ok2) return AV_UNKNOWN;
            return dis ? AV_HIDDEN : gr ? AV_GREYED : AV_OK;
        }
        if (opt >= mi.nOpts || (mi.type != MT_ENUM && !directFnOption(mi, opt))) return AV_UNKNOWN;
        if (mi.route == MR_PB) return AV_OK;   // stock playback list: the stock menu offers every button
        int v = mi.opts[opt].eng;
        if (v == 34 && isKey(item, "iso")) {
            // The ILCE-5000's Type09 picker omits Multi Frame NR, even
            // when the shared stock Element accepts that raw value.
            unsigned char model[4];
            if (storeRead(0x01070316, model) && model[0] == 0x17) return AV_HIDDEN;
        }
        if (v == 0 && isKey(item, "display-rotation")) {
            // CautionConfig's PlaybackDisplay node omits Auto for these model types.
            unsigned char model[4];
            if (storeRead(0x01070316, model) && (model[0] == 0x10 || model[0] == 0x17)) {
                return AV_HIDDEN;
            }
        }
        if (isKey(item, "image-size")) {
            int asp = -1;
            if (!eng_->cvpdmGroupRead(1, &asp) || imageSizeBase(asp) < 0) return AV_UNKNOWN;
            v += imageSizeBase(asp);
        }
        int dis = eng_->cvpdmCall(a5kinproc::Engine::CVPDM_VDIS, mi.group, v, &ok1);
        int gr  = eng_->cvpdmCall(a5kinproc::Engine::CVPDM_VGREY, mi.group, v, &ok2);
        if (!ok1 && !ok2) return AV_UNKNOWN;
        return dis ? AV_HIDDEN : gr ? AV_GREYED : AV_OK;
    }

    // Whitelist-gated, read-back-checked group write for the self-tests (same path as the menu).
    int checkedGroup(int group, int raw) { return groupSetChecked(group, raw); }

    // The engine keeps only the last step between two exposure passes and drops a repeat of a request that
    // still runs, so steps go out as one request with a count, not as several of +-1 (shooting/0006).
    int stepGapMs() const { return 120; }

    // Use the stock enqueue path for relative still-exposure adjustments.
    bool exposureStep(int axis, int steps) {
        if (!eng_ || !eng_->ok() || steps == 0) return false;
        const int n = steps > 16 ? 16 : steps < -16 ? -16 : steps;
        int r = 0;
        switch (axis) {
            case AXIS_SHUTTER:  r = eng_->modelSet1("@M00B", 0x2C, 0x1A8, n); break;
            case AXIS_APERTURE: r = eng_->modelSet1("@M00B", 0x2D, 0x1A7, n); break;
            case AXIS_PROGRAM: {
                // Native still-P helper builds both PrmNumbers (signed step and timeout).
                typedef void (*program_shift_fn)(int timeout, int step);
                const unsigned long entry = eng_->vu() + 0x18A53D;
                if (!eng_->inVu(entry)) return false;
                ((program_shift_fn)entry)(0, n);
                break;
            }
            default: return false;
        }
        logf("cam: exposureStep axis=%d steps=%d ret=%d", axis, n, r);
        return r >= 0;
    }

    int readAspect() { int v = -1; eng_->cvpdmRead(&v); return v; }
    // Generic CmnViewProcessDataMgr group SET + read-back (TRACKB §23). Writes the
    // internal value, waits for the pump, returns the value actually read back (or -1
    // on a guarded failure). Reverts nothing -- the caller's apply IS the change. The writes
    // use the stock Element::setValue or the Volume view's model command.
    //
    // Whitelist-gated (storeWhitelisted): a group outside kStoreGroups is refused (-1). The read-back is
    // polled (the engine applies asynchronously; a single 200 ms read raced it and
    // reported "rejected" for a value the engine took 2.6 s later, boot/0022 test B; menu/0011 saw face
    // detection and picture effect land after > 2 s, so the poll now runs up to 5 s). On a matching
    // read-back the stored copy is checked (storeCheckArm/Poll) -- logged only.
    // readVal: the value the group's getValue reports after the write, for an Element whose write and
    // read domains differ; -1 = same as internalVal.
    int groupSetChecked(int group, int internalVal, int readVal = -1, bool *invoked = 0) {
        if (readVal < 0) readVal = internalVal;
        if (!eng_ || !eng_->ok()) return -1;
        if (!storeWhitelisted(group)) {
            logf("cam: group %d not in the measured store whitelist -> refused (no write)", group);
            return -1;
        }
        if (!resyncBeforeWrite(group)) return -1;
        bool usbBlocked = false;
        int r = group == 138 ? a5kinproc::writeUsbConnectionSetting(eng_, internalVal, usbBlocked)
                             : eng_->cvpdmGroupWrite(group, internalVal, invoked);
        if (usbBlocked) {
            logf("cam: USB Connection value %d refused by the card guard policy", internalVal);
            return -1;
        }
        // The Focus Mode Element returns zero even after posting an asynchronous
        // model update. Wait for its live value before the menu caches the readback.
        const int readAttempts = (r || group == EV_FOCUSMODE) ? 50 : 3;
        int rb = -1;
        for (int i = 0; i < readAttempts; i++) {
            usleep(100 * 1000);
            uicore::beat();                                   // the worker waits here: keep the heartbeat (input/0004)
            if (eng_->cvpdmGroupRead(group, &rb) && rb == readVal) break;
        }
        if (rb == readVal) storeCheckArm(group, readVal);
        return rb;
    }

    // Sweep Panorama (docs/RE/shooting/0005): menu groups 4 / 3 hold Direction / Size; the panorama record
    // model answers its status (6 = sweeping) and the sweep position out of its maximum.
    void readPanorama(CameraState *out) {
        const char *const rec = "model/STILL_REC_PANORAMA";
        const int kSweeping = 6;
        int dir = -1, wide = 0, status = 0, pos = 0, last = 0;
        if (eng_->cvpdmGroupRead(4, &dir) && dir >= PANO_RIGHT && dir <= PANO_DOWN) out->panoDir = dir;
        if (eng_->cvpdmGroupRead(3, &wide)) out->panoWide = wide == 1;
        if (!eng_->readModelParam(rec, 14, 0x13D, &status) || status != kSweeping) return;
        out->sweepPermille = 0;
        if (eng_->readModelParam(rec, 17, 0x144, &last) && eng_->readModelParam(rec, 17, 0x145, &pos) && last > 0 && pos >= 0)
            out->sweepPermille = pos >= last ? 1000 : (int)(pos * 1000LL / last);
    }

    // ACT_LabelStillRemain (viewUnified2 0x2AA044) precedence, display/0016 s8 and s19. Returns
    // MEDIA_MARK_NONE when the counter may show (or, like the stock label, when a status is unread).
    // countOk: 1 = the count or time is valid, 0 = it is not (shows "----"), -1 = unread.
    // The movie label (0x2A827C) hides itself with a present card whose time query fails.
    int readMediaMark(int countOk, bool movie) {
        unsigned char preference[4] = {};
        int primary = 0, fallback = 0;
        if (storeRead(0x01070A45, preference) && preference[0] <= 1) {
            primary = 1 + preference[0];
            fallback = 3 - primary;
        }
        bool present = false;
        if (!eng_->readModelBoolIn("@M00A", 64, 0x12000001, primary, 0x40, &present) || !present) {
            if (!eng_->readModelBoolIn("@M00A", 64, 0x12000001, fallback, 0x40, &present)) return MEDIA_MARK_NONE;
            return present ? MEDIA_MARK_UNAVAILABLE : MEDIA_MARK_NO_CARD;      // variants 2 and 3
        }
        if (movie && countOk < 0) return MEDIA_MARK_NONE;
        int medium = 0;                                    // @M096 3 / 0x105, 0 when unread (0x2A9CD4)
        eng_->readModelParamIn("@M096", 3, 0x12000001, primary, 0x105, &medium);
        const int locked = eng_->cautionFlag(22, 238 + medium);                 // set for a locked card
        if (locked < 0) return MEDIA_MARK_NONE;            // no caution list: the stock label stays blank
        if (locked) return MEDIA_MARK_UNAVAILABLE;
        switch (mediaState(primary)) {
            case 0: return MEDIA_MARK_ERROR;               // variant 0, an unusable card
            case 1: return MEDIA_MARK_UNAVAILABLE;
        }
        return countOk < 0 || countOk == 1 ? MEDIA_MARK_NONE : MEDIA_MARK_UNAVAILABLE;   // unread: keep blank
    }

    // 0x2A9A44: groups 83, 84 and 80 of the media model give 0, 1 or 2 (2 = count the shots).
    int mediaState(int medium) {
        static const unsigned int g83[] = {0x58, 0x56}, g84[] = {0x59, 0x56}, g80[] = {0x54};
        int v[2] = {0, 0};
        if (eng_->readModelBoolsIn("@M00A", 83, 0x12000001, medium, g83, v, 2)) {
            if (v[0]) return v[1] ? 0 : 1;
            if (!v[1]) return 1;
        }
        v[0] = v[1] = 0;
        if (eng_->readModelBoolsIn("@M00A", 84, 0x12000001, medium, g84, v, 2)) {
            if (v[0]) return v[1] ? 0 : 1;
            if (!v[1]) return 1;
        }
        v[0] = 0;
        return eng_->readModelBoolsIn("@M00A", 80, 0x12000001, medium, g80, v, 1) && v[0] ? 0 : 2;
    }

    // Read a short 0x107 Backup property (BackupManager::Bkup_Read, libObj, read-only).
    bool storeRead(unsigned propId, unsigned char out[4]) {
        if (!eng_ || !eng_->ok() || (propId >> 16) != 0x107) return false;
        typedef int (*bk_rd)(int, void *);
        bk_rd rd = (bk_rd)((eng_->libObj() + OFF_Bkup_Read) | 1);
        unsigned char buf[64];                               // kStoreExpect props are 1..4 bytes
        memset(buf, 0, sizeof buf);
        if (rd((int)propId, buf) != 0) return false;
        memcpy(out, buf, 4);
        return true;
    }
    bool storeRowMatches(const StoreExpect &e, unsigned char got[4]) {
        if (!storeRead(e.propId, got)) return false;
        return memcmp(got, e.b, e.len) == 0;
    }
    // Compare the store with what the stock Element wrote for (group, raw): 1 = consistent,
    // 0 = differs (yet), -1 = no measured footprint for this value. Read-only.
    int storeCompare(int group, int raw, const StoreExpect **bad, unsigned char got[4]) {
        int n = 0; *bad = 0;
        for (unsigned i = 0; i < kStoreExpectN; i++) {
            const StoreExpect &e = kStoreExpect[i];
            if (e.group != group || e.raw != raw) continue;
            n++;
            if (!*bad && !storeRowMatches(e, got)) *bad = &e;
        }
        return n == 0 ? -1 : *bad ? 0 : 1;
    }
    static unsigned long monoMs() {
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
        return (unsigned long)ts.tv_sec * 1000UL + (unsigned long)(ts.tv_nsec / 1000000);
    }
    // Arm the consistency check of the last successful apply; storeCheckPoll() (every state read)
    // settles it. Asynchronous because a stock write can take > 4 s to reach the RAM image.
    void storeCheckArm(int group, int raw) {
        const StoreExpect *bad; unsigned char got[4];
        int c = storeCompare(group, raw, &bad, got);
        if (c < 0) { logf("cam: store: group %d raw %d -> no measured stored property for this value (not checked)", group, raw); chkGroup_ = -1; return; }
        if (c > 0) { logf("cam: store: group %d raw %d -> stored properties consistent", group, raw); chkGroup_ = -1; return; }
        chkGroup_ = group; chkRaw_ = raw; chkT0_ = monoMs();
    }
    void storeCheckPoll() {
        if (chkGroup_ < 0) return;
        const StoreExpect *bad; unsigned char got[4];
        int c = storeCompare(chkGroup_, chkRaw_, &bad, got);
        unsigned long dt = monoMs() - chkT0_;
        if (c > 0) {
            logf("cam: store: group %d raw %d -> stored properties consistent (+%lu ms)", chkGroup_, chkRaw_, dt);
            chkGroup_ = -1;
        } else if (c == 0 && dt > 12000) {
            logf("cam: store: group %d raw %d MISMATCH 0x%08x = %02x%02x%02x%02x (stock stores %02x%02x%02x%02x, %d B) after %lu ms -- left as is",
                 chkGroup_, chkRaw_, bad->propId, got[0], got[1], got[2], got[3], bad->b[0], bad->b[1], bad->b[2], bad->b[3], bad->len, dt);
            chkGroup_ = -1;
        } else if (c < 0) chkGroup_ = -1;
    }


private:
    static void setV(CameraState *s, int id, int v) {
        if (id > SET_NONE && id < SET_COUNT) { s->has[id] = true; s->v[id] = v; }
    }
    a5kinproc::Engine *eng_;
    const bool replacement_;
    bool connected_;
    unsigned reads_;
    AfInfo af_;                                  // readAfFrames: last state, frames and read times
    uicore::AfFrame afOut_[uicore::AF_FRAMES_MAX];
    int afN_;
    unsigned long afReadAt_, afFullAt_, smileReadAt_;
    uicore::SmileMeter smile_;
    unsigned long focusBarEnd_;                  // readFocusBar: hide time (0 = hidden), last state and position
    int focusBarSt_, focusBarPos_;
    int chkGroup_, chkRaw_;          // pending store consistency check (-1 = none)
    unsigned long chkT0_;
    struct KeyFunction { KeyFunction() : stored(0), index(-1) {} unsigned char stored; int index; } keyFunctions_[5];
    long emptySince_;                // the shooting model has had no values since then, 0 = it has
    int aspectLast_;                 // last 3:2 / 16:9 answer, -1 = none yet
    int sessLogged_;                 // last card-session state logged (-1 = none yet)
    int movieFm_, movieRec_;                      // last values, for the log
    unsigned shutEdgesSeen_;                      // shutter edge count at the last pollEvents
    unsigned zoomSeen_;                           // zoom lever event count at the last pollEvents
    a5kinproc::SdcomClient sdcom_;   // lazy, offset-resolved; inert until an SDCom-only apply
};
volatile int InprocCamera::s_prepRunning = 0;
volatile int InprocCamera::s_prepStop = 0;
volatile int InprocCamera::s_prepGen = 0;

} // namespace

namespace a5kinproc {

void invalidateMenuRows() {
    InprocCamera::invalidateMenuRows();
}

static int checkedGroupWrite(CameraControl *cam, int group, int raw) {
    return cam ? static_cast<InprocCamera *>(cam)->checkedGroup(group, raw) : -1;
}

// ---- apply-path self-test (A5K_UI_APPLYTEST=1; emulator only, throwaway NAND copy) ------------
// Drives CameraControl::applySetting() for a representative set of table rows and logs the result
// plus the engine read-back where one exists. NOT RAM-only: every apply runs the stock Element,
// which STORES the setting in Backup exactly as a stock menu change does (settings/0004), and
// several rows are not reverted. Every write goes through the whitelist-gated, read-back-checked
// path (applySetting / checkedGroupWrite); no raw group write remains here.
namespace {
struct TestArgs { CameraControl *cam; Engine *eng; int probe; };
const char *rn(int r) {
    switch (r) {
        case APPLY_OK: return "OK"; case APPLY_REJECTED: return "REJECTED"; case APPLY_NO_ROUTE: return "NO_ROUTE";
        case APPLY_UNMAPPED: return "UNMAPPED"; case APPLY_LOCAL: return "LOCAL"; case APPLY_RECORDED: return "RECORDED";
        case APPLY_PENDING: return "PENDING_READBACK";
    }
    return "?";
}
void nap(int ms) { usleep(ms * 1000); }
void *testThread(void *vp) {
    TestArgs *a = (TestArgs *)vp; CameraControl *cam = a->cam; Engine *eng = a->eng;
    int d = -1, asp = -1;
    for (int i = 0; i < 3000; i++) {                       // engine answers getModelInfo only when fully up
        if (eng->readModelParam("model/CAMERA", SEL_MODE, 0x12C, &d) && eng->cvpdmRead(&asp)) break;
        nap(100);
    }
    nap(2000);
    eng->readModelParam("model/CAMERA", SEL_MODE, 0x12C, &d); eng->cvpdmRead(&asp);
    logf("applytest: BEFORE mode D=%d aspect=%d", d, asp);
    // Menu rows by key (docs/RE/menu/0012): option index -> the stock group value, read back.
    struct Row { const char *key; int opt; } rows[] = {
        { "image-aspect", 1 }, { "image-aspect", 0 }, { "quality", 1 }, { "quality", 2 },
        { "exposure-comp", 16 }, { "exposure-comp", 15 }, { "iso", 1 }, { "metering", 1 }, { "metering", 0 },
    };
    for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        int item = menuItemIndex(rows[i].key);
        int r = cam->applySetting(item, rows[i].opt);
        logf("applytest: apply %s opt %d -> %s (read %d)", rows[i].key, rows[i].opt, rn(r), cam->readSettingOption(item));
        nap(1500);
    }
    if (a->probe > 0) {                                   // aspect probe: only the a5000 menu's raws (3:2=0, 16:9=1)
        int pv = a->probe == 1 ? 1 : 0;                   // any other value would store an aspect the menu does not offer
        if (pv != a->probe) logf("applytest: ASPECT PROBE %d is not an a5000 menu aspect -> using %d", a->probe, pv);
        int rb = checkedGroupWrite(cam, 1, pv);
        logf("applytest: ASPECT PROBE %d read-back %d (screendump window 40s)", pv, rb);
        nap(40000);
        if (asp == 0 || asp == 1) { rb = checkedGroupWrite(cam, 1, asp); logf("applytest: ASPECT PROBE reverted -> %d", rb); }
    }
    // exposure MODE via requestModelExecute(model/CAMERA, 0x10, {0x12A}) + 0x12C read-back, then revert to SCN(6).
    // The revert is only a revert when the test started in SCN (0x12C D 11); otherwise skip the mode part.
    bool startScn = (d == 11);
    int r = startScn ? cam->setSetting(SET_EXPOSURE_MODE, 16) : 0;       // program-auto
    if (!startScn) logf("applytest: mode part skipped (start mode D=%d is not SCN; SCN revert would change the mode)", d);
    int d2 = -1; eng->readModelParam("model/CAMERA", SEL_MODE, 0x12C, &d2);
    logf("applytest: setSetting(EXPOSURE_MODE=P) -> %d, 0x12C D %d -> %d", r, d, d2);
    nap(1500);
    // ---- W1 group-route ROUND-TRIP probe (mechanism proof, semantic-independent) ----------
    // For each generalized route-B eventId (settings_readwrite_full.md §3), read current, write a
    // candidate raw, read it back (== route proven), then REVERT to the original. This proves the
    // CmnViewProcessDataMgr group path reaches the engine for the new settings INDEPENDENT of the
    // A-side->raw semantic (which is device-sealed for the 'S' rows). RAM-only, reversible.
    struct GRow { int ev; int cand; const char *what; } grows[] = {
        {   8, 1, "flash-mode grp8" },
        {   9, 0, "flash-comp grp9" },
        {  24, 1, "dro/hdr grp24" },
        {  26, 1, "picture-effect grp26" },
        { 187, 0, "focus-area grp187" },
        { 208, 1, "steadyshot grp208" },
    };
    for (unsigned i = 0; i < sizeof grows / sizeof grows[0]; i++) {
        int before = -1; bool rok = eng->cvpdmGroupRead(grows[i].ev, &before);
        int cand = (rok && before == grows[i].cand) ? (grows[i].cand ^ 1) : grows[i].cand;  // ensure a change
        int after = checkedGroupWrite(cam, grows[i].ev, cand);
        const char *verdict = (after == cand) ? "ROUTE_OK" : (rok ? "refused/inhibited" : "no-read");
        logf("applytest: W1 round-trip %s ev%d before=%d(rd%d) write=%d read-back=%d -> %s",
             grows[i].what, grows[i].ev, before, rok ? 1 : 0, cand, after, verdict);
        if (rok) { checkedGroupWrite(cam, grows[i].ev, before); nap(150); }   // revert (checked path)
        nap(400);
    }
    if (startScn) {
        int rr = eng->modelSet1("model/CAMERA", 0x10, 0x12A, 6);   // restore scene mode (RE_MODE_DIAL enum 6)
        nap(3000); int d3 = -1; eng->readModelParam("model/CAMERA", SEL_MODE, 0x12C, &d3);
        logf("applytest: revert to SCN ret=%d, 0x12C D now %d", rr, d3);
    }
    logf("applytest: DONE");
    return 0;
}
} // namespace

void runApplyTest(CameraControl *cam, Engine *eng, int probe) {
    static TestArgs args; args.cam = cam; args.eng = eng; args.probe = probe;
    pthread_t t; if (pthread_create(&t, 0, testThread, &args) == 0) pthread_detach(t);
}

// ---- focus-mode SET self-test (marker /android/a5k/focustest) -------------------------
// Proves the issue-(1) SET->engine route on the real device WITHOUT physical input: read the
// live focus (eventId 13), toggle AF<->MF via CameraControl::setSetting (-> group-13 write +
// read-back), log the read-back, hold, then REVERT to the original. RAM-only, reversible.
namespace {
struct FocusArgs { CameraControl *cam; Engine *eng; };
void *focusThread(void *vp) {
    FocusArgs *a = (FocusArgs *)vp; CameraControl *cam = a->cam; Engine *eng = a->eng;
    int raw = -1;
    for (int i = 0; i < 3000; i++) {                 // wait until the engine answers eventId 13
        if (eng->cvpdmGroupRead(13, &raw)) break;
        usleep(100 * 1000);
    }
    int fm = 0, af = 1; focusRawToUi(raw, &fm, &af);
    logf("focustest: BEFORE focus raw=%d (fm%d af%d)", raw, fm, af);
    bool wasMF = (fm == 6);
    // toggle: MF -> AF-S (SET_FOCUS_MODE=0), else -> MF (SET_FOCUS_MODE=6)
    int target = wasMF ? 0 : 6;
    bool ok = cam->setSetting(SET_FOCUS_MODE, target);
    int rb = -1; eng->cvpdmGroupRead(13, &rb);
    logf("focustest: setSetting(FOCUS_MODE=%d) -> %s ; group13 read-back raw=%d (expect %s)",
         target, ok ? "applied" : "not-applied", rb, wasMF ? "0" : "6");
    usleep(3000 * 1000);                             // hold 3s so an AF/MF change is observable
    // revert to the original focus mode
    int origFm = wasMF ? 6 : fm;
    bool ok2 = cam->setSetting(SET_FOCUS_MODE, origFm);
    int rb2 = -1; eng->cvpdmGroupRead(13, &rb2);
    logf("focustest: REVERT setSetting(FOCUS_MODE=%d) -> %s ; group13 read-back raw=%d",
         origFm, ok2 ? "applied" : "not-applied", rb2);

    // Exposure-SHIFT self-test (dial native path, issue-2/dial-exposure): only meaningful
    // in M/S/A (shutter/aperture adjustable). Read shutter, +1 step, read-back, revert -1.
    int sn0 = -1, sd0 = -1;
    eng->readModelParam("model/CAMERA", 53, 0x1B8, &sn0);
    eng->readModelParam("model/CAMERA", 53, 0x1B9, &sd0);
    logf("focustest: shutter BEFORE %d/%d", sn0, sd0);
    bool sok = cam->exposureStep(AXIS_SHUTTER, 1);
    usleep(2000 * 1000);
    int sn1 = -1, sd1 = -1;
    eng->readModelParam("model/CAMERA", 53, 0x1B8, &sn1);
    eng->readModelParam("model/CAMERA", 53, 0x1B9, &sd1);
    logf("focustest: shutter +1 sent=%d -> %d/%d (changed=%d)", sok, sn1, sd1, (sn1 != sn0 || sd1 != sd0) ? 1 : 0);
    cam->exposureStep(AXIS_SHUTTER, -1);             // revert
    usleep(1500 * 1000);
    int sn2 = -1, sd2 = -1;
    eng->readModelParam("model/CAMERA", 53, 0x1B8, &sn2);
    eng->readModelParam("model/CAMERA", 53, 0x1B9, &sd2);
    logf("focustest: shutter revert -> %d/%d", sn2, sd2);
    logf("focustest: DONE");
    return 0;
}
} // namespace
void runFocusTest(CameraControl *cam, Engine *eng) {
    static FocusArgs args; args.cam = cam; args.eng = eng;
    pthread_t t; if (pthread_create(&t, 0, focusThread, &args) == 0) pthread_detach(t);
}

// The image-aspect self-test (§18) is driven directly through the Engine from
// inproc.cpp, so the adapter only needs the factory here.
uicore::CameraControl *createInprocCamera(Engine *eng, bool replacement) { return new InprocCamera(eng, replacement); }
#ifdef A5K_DEBUG
SdcomClient *debugSdcom(uicore::CameraControl *cam) { return cam ? static_cast<InprocCamera *>(cam)->debugSdcom() : 0; }
#endif
}
