// cd uicore && make TARGET=host && g++ -std=c++11 -O1 -fno-rtti -fno-exceptions -Iinclude -I../platform/a5000-inproc \
//   ../test/host/stock_fn_test.cpp build/host/libuicore.a -o /tmp/stock_fn && /tmp/stock_fn
// The Fn binding opens the custom panel. Its settings route through the camera model,
// and returning from other native screens still refreshes the live HUD.
#include "uicore/app.h"
#include "uicore/apply.h"
#include "uicore/canvas.h"
#include "uicore/screen.h"
#include "uicore/keymap_shoot.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cassert>
#include <initializer_list>
using namespace uicore;

static int failures = 0;
static bool shootingVisible = true;
static void coverLiveView(bool shooting) { shootingVisible = shooting; }
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", name); failures += !ok; }

static void put(CameraState &s, int id, int v) { s.v[id] = v; s.has[id] = true; }

struct TestClock : Clock { long t; TestClock() : t(1000) {} long nowMs() { return t; } };

struct TestCamera : CameraControl {
    CameraState state;
    int reads, sets, actions, lastKind, gen, item, option;
    int setId, setValue, shiftAxis, optionIndex[MENU_ITEMS];
    int greyItem, greyOption, hiddenOption;
    bool reject;
    char lastArg[64];
    TestCamera()
        : reads(0), sets(0), actions(0), lastKind(-1), gen(0), item(-1), option(-1),
          setId(-1), setValue(-1), shiftAxis(-1), greyItem(-1), greyOption(-1), hiddenOption(-1), reject(false) {
        lastArg[0] = 0;
        for (int &current : optionIndex) current = 1;
    }
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int  readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *out) { *out = state; reads++; return true; }
    bool setSetting(int id, int value) { sets++; setId = id; setValue = value; put(state, id, value); return true; }
    int stepGapMs() const { return 100; }
    bool exposureStep(int axis, int) { shiftAxis = axis; return true; }
    int  systemAction(int kind, const char *arg) {
        actions++; lastKind = kind;
        snprintf(lastArg, sizeof lastArg, "%s", arg ? arg : "");
        return SA_DONE;
    }
    int  menuPrepGen() { return gen; }
    int readSettingOption(int row) { return optionIndex[row]; }
    int itemAvail(int row, int value) {
        if (row != greyItem) return AV_OK;
        if (value >= 0 && value == hiddenOption) return AV_HIDDEN;
        return value == greyOption ? AV_GREYED : AV_OK;
    }
    int applySetting(int row, int value) {
        item = row;
        option = value;
        if (reject) return APPLY_REJECTED;
        optionIndex[row] = value;
        if (row == menuItemIndex("iso"))
            put(state, SET_ISO, atoi(kMenuItems[row].opts[value].label));
        if (row == menuItemIndex("exposure-comp"))
            put(state, SET_EV, 15 - kMenuItems[row].opts[value].eng);
        return APPLY_OK;
    }
};

struct KeymapStore : ShootKeymapStore {
    const char *conf;
    int writes;
    explicit KeymapStore(const char *saved) : conf(saved), writes(0) {}
    bool read(char *buf, int size) { snprintf(buf, size, "%s", conf); return true; }
    bool write(const char *) { ++writes; return true; }
};

static void shot(Screen *s, App &app, Canvas &canvas, const char *folder, const char *name) {
    if (!folder) return;
    char path[4096];
    snprintf(path, sizeof path, "%s/%s.ppm", folder, name);
    s->draw(canvas, app);
    assert(canvas.writePPM(path));
}

int main(int argc, char **argv) {
    TestCamera cam;
    TestClock clk;
    cam.state.valid = true;
    put(cam.state, SET_EXPOSURE_MODE, 16);
    put(cam.state, SET_DRIVE, 3);
    put(cam.state, SET_ISO, 320);
    put(cam.state, SET_WB, 0);
    Platform plat = Platform();
    plat.camera = &cam;
    plat.clock = &clk;
    plat.coverLiveView = coverLiveView;
    Options opt = Options();
    opt.assetsDir = argc > 1 && argv[1][0] ? argv[1] : 0;
    const char *shots = argc > 2 ? argv[2] : 0;
    App app;
    if (!app.init(opt, plat)) { printf("FAIL init\n"); return 1; }
    CameraModel &m = app.model();
    m.refresh();

    Screen *s = createShootingScreen();
    Canvas canvas;
    s->draw(canvas, app);

    const int iso = menuItemIndex("iso");
    const int ev = menuItemIndex("exposure-comp");
    const int style = menuItemIndex("creative-style");
    const int wbRow = menuItemIndex("white-balance");
    cam.optionIndex[iso] = 7;
    cam.optionIndex[ev] = 15;
    cam.optionIndex[style] = 0;
    cam.optionIndex[wbRow] = 11;
    cam.state.whiteBalanceKelvin = 4000;
    cam.state.styleRaw = 0;
    cam.state.styleContrast = 2;
    cam.state.styleSaturation = -1;
    cam.state.styleSharpness = 3;
    m.refresh();

    check("UP is bound to Fn by default", shootKeymap().func(SK_UP) == SF_STOCK_FN);
    check("old saved Fn binding is accepted", shootFuncFromToken("stock-fn") == SF_STOCK_FN);
    s->onAction(ACT_NAV_UP, 1, app);
    shot(s, app, canvas, shots, "fn-grid");
    check("Fn owns input without opening a stock view", !s->acceptsNativeShootingKeys() && cam.actions == 0);
    s->onAction(ACT_NAV_DOWN, 1, app);
    s->onAction(ACT_NAV_RIGHT, 1, app);  // ISO in the second row
    s->onAction(ACT_DIAL_MAIN_CW, 1, app);
    check("the wheel applies the next ISO and leaves Fn open", !s->acceptsNativeShootingKeys() && cam.item == iso && cam.option == 8);
    s->onAction(ACT_CONFIRM, 1, app);
    shot(s, app, canvas, shots, "fn-iso");
    s->onAction(ACT_DIAL_MAIN_CW, 1, app);
    s->onAction(ACT_CONFIRM, 1, app);
    check("Fn confirms ISO through the shared menu route", cam.item == iso && cam.option == 9);
    s->onAction(ACT_MENU, 1, app);
    check("MENU returns directly to shooting", s->acceptsNativeShootingKeys() && cam.actions == 0);
    shot(s, app, canvas, shots, "fn-closed");
    Canvas shooting;
    s->draw(shooting, app);
    s->onAction(ACT_NAV_UP, 1, app);
    s->onAction(ACT_MENU, 1, app);
    s->draw(canvas, app);
    check("opening and cancelling Fn restores exactly the shooting HUD",
          !memcmp(shooting.pixels(), canvas.pixels(), PANEL_W * PANEL_H * 4));

    s->onAction(ACT_NAV_RIGHT, 1, app);
    shot(s, app, canvas, shots, "right-iso");
    s->onAction(ACT_DIAL_MAIN_CCW, 1, app);
    cam.reject = true;
    s->onAction(ACT_CONFIRM, 1, app);
    check("RIGHT ISO stays open after an engine rejection", cam.item == iso && cam.option == 8 && !s->acceptsNativeShootingKeys());
    cam.reject = false;
    s->onAction(ACT_CONFIRM, 1, app);
    check("RIGHT ISO applies and returns directly to shooting", cam.optionIndex[iso] == 8 && s->acceptsNativeShootingKeys());
    s->onAction(ACT_NAV_RIGHT, 1, app);
    s->onAction(ACT_SHUTTER_HALF, 1, app);
    s->onAction(ACT_SHUTTER_HALF, 0, app);
    check("half-shutter closes the standalone picker", s->acceptsNativeShootingKeys());

    for (int mode : {16, 18, 17}) {
        put(cam.state, SET_EXPOSURE_MODE, mode);
        m.refresh();
        clk.t += 500;
        s->onAction(ACT_DIAL_MAIN_CW, 1, app);
        check("P/A/S retain their main wheel axis", cam.shiftAxis == (mode == 16 ? AXIS_PROGRAM : mode == 18 ? AXIS_APERTURE : AXIS_SHUTTER));
        s->onAction(ACT_NAV_DOWN, 1, app);
        if (mode == 16) shot(s, app, canvas, shots, "down-ev");
        s->onAction(ACT_DIAL_MAIN_CW, 1, app);
        s->onAction(ACT_CONFIRM, 1, app);
        check("P/A/S DOWN changes EV in the custom picker", cam.item == ev && s->acceptsNativeShootingKeys());
    }
    put(cam.state, SET_EXPOSURE_MODE, 19);
    m.refresh();
    s->onAction(ACT_NAV_DOWN, 1, app);
    clk.t += 500;
    s->onAction(ACT_DIAL_MAIN_CW, 1, app);
    check("M DOWN retains aperture on the wheel", s->acceptsNativeShootingKeys() && cam.shiftAxis == AXIS_APERTURE);
    s->onAction(ACT_NAV_DOWN, 1, app);
    clk.t += 500;
    s->onAction(ACT_DIAL_MAIN_CW, 1, app);
    check("M DOWN switches the wheel back to shutter", cam.shiftAxis == AXIS_SHUTTER);
    s->onAction(ACT_NAV_RIGHT, 1, app);
    check("M RIGHT still opens ISO", !s->acceptsNativeShootingKeys());
    s->onAction(ACT_MENU, 1, app);

    cam.state.modeMark = MODE_MARK_PANORAMA;
    cam.state.panoDir = PANO_RIGHT;
    cam.state.sweepPermille = -1;
    m.refresh();
    s->onAction(ACT_NAV_DOWN, 1, app);
    s->onAction(ACT_DIAL_MAIN_CW, 1, app);
    s->onAction(ACT_CONFIRM, 1, app);
    check("panorama DOWN adjusts EV", cam.item == ev && s->acceptsNativeShootingKeys());
    s->onAction(ACT_DIAL_MAIN_CW, 1, app);
    check("panorama wheel still rotates the sweep direction", cam.item == menuItemIndex("pano-dir"));
    cam.state.modeMark = MODE_MARK_NONE;
    put(cam.state, SET_EXPOSURE_MODE, 0);
    m.refresh();
    cam.greyItem = iso;
    cam.greyOption = -1;
    cam.item = -1;
    s->onAction(ACT_NAV_RIGHT, 1, app);
    shot(s, app, canvas, shots, "iso-unavailable");
    s->onAction(ACT_DIAL_MAIN_CW, 1, app);
    s->onAction(ACT_CONFIRM, 1, app);
    check("unavailable ISO cannot write or hand input to stock", cam.item == -1 && cam.actions == 0 && !s->acceptsNativeShootingKeys());
    s->onAction(ACT_MENU, 1, app);
    s->onAction(ACT_NAV_UP, 1, app);
    shot(s, app, canvas, shots, "fn-disabled");
    s->onAction(ACT_DIAL_MAIN_CW, 1, app);
    check("an unavailable Fn cell blocks wheel writes", cam.item == -1);
    s->onAction(ACT_MENU, 1, app);

    put(cam.state, SET_EXPOSURE_MODE, 16);
    m.refresh();
    cam.greyItem = iso;
    cam.greyOption = 8;
    cam.hiddenOption = 9;
    s->onAction(ACT_NAV_UP, 1, app);
    s->onAction(ACT_DIAL_MAIN_CW, 1, app);
    check("inline wheel skips hidden and greyed ISO choices", cam.item == iso && cam.option == 10);
    for (int i = 0; i < 4; ++i) s->onAction(ACT_NAV_RIGHT, 1, app);
    s->onAction(ACT_DIAL_MAIN_CW, 1, app);
    check("the Style cell does not open or change the picker on the wheel",
          cam.actions == 0 && cam.item == iso && !s->acceptsNativeShootingKeys());
    cam.greyItem = style;
    cam.greyOption = -1;
    s->onAction(ACT_CONFIRM, 1, app);
    check("unavailable Style cannot open the editor", cam.actions == 0);
    cam.greyItem = -1;
    s->onAction(ACT_CONFIRM, 1, app);
    shot(s, app, canvas, shots, "fn-style");
    check("one explicit OK opens the native Style editor and remembers the Fn cell",
          cam.actions == 1 && cam.lastKind == SYS_STOCK_ITEM && !strcmp(cam.lastArg, "25") &&
          !s->acceptsNativeShootingKeys());
    s->onAction(ACT_CONFIRM, 1, app);
    check("the same Style cell is ready after native MENU returns to Fn",
          cam.actions == 2 && !strcmp(cam.lastArg, "25"));
    s->onAction(ACT_RETURN_TO_SHOOTING, 1, app);
    check("native Style confirmation restores the custom shooting HUD",
          s->acceptsNativeShootingKeys() && cam.item == iso);

    KeymapStore saved("# a5k shooting custom-key map v1\nup stock-fn\ndown expo-target\nright iso-ev\nc1 ae-lock\n");
    shootKeymapBindStore(&saved);
    shootKeymapLoad();
    check("existing v1 assignments are loaded without writing the saved file",
          saved.writes == 0 && shootKeymap().func(SK_DOWN) == SF_EXPO_TARGET &&
          shootKeymap().func(SK_RIGHT) == SF_ISO_EV && shootKeymap().func(SK_C1) == SF_AE_LOCK);
    s->onAction(ACT_NAV_DOWN, 1, app);
    check("saved DOWN still selects its wheel target", s->acceptsNativeShootingKeys());
    s->onAction(ACT_NAV_RIGHT, 1, app);
    check("saved RIGHT still toggles wheel targets", s->acceptsNativeShootingKeys());
    s->onAction(ACT_CUSTOM_1, 1, app);
    check("saved C still invokes the assigned action", cam.setId == SET_AE_LOCK);
    shootKeymapBindStore(0);
    shootKeymapLoad();
    ShootKeymap copied;
    defaultsInto(&copied);
    char config[1024];
    formatConf(shootKeymap(), config, sizeof config);
    parseConf(&copied, config);
    check("new direct pickers round-trip through the existing format",
          copied.func(SK_RIGHT) == SF_ISO_PICKER && copied.func(SK_DOWN) == SF_EXPOSURE_CONTROL);
    cam.actions = 0;

    s->onAction(ACT_CONFIRM, 1, app);
    s->onAction(ACT_NAV_RIGHT, 1, app);
    s->onAction(ACT_CONFIRM, 1, app);
    check("CENTER applies a shooting mode and returns to live view",
          cam.setId == SET_EXPOSURE_MODE && cam.setValue == 18 && s->acceptsNativeShootingKeys());
    const int driveRow = menuItemIndex("drive");
    cam.optionIndex[driveRow] = 2;  // Speed Priority is the current group 7 choice.
    const int setsBeforeDrive = cam.sets;
    s->onAction(ACT_NAV_LEFT, 1, app);
    shot(s, app, canvas, shots, "left-drive");
    s->onAction(ACT_NAV_UP, 1, app);
    s->onAction(ACT_CONFIRM, 1, app);
    check("LEFT applies ordinary Drive through group 7 and returns to live view",
          cam.item == driveRow && cam.option == 1 && m.readOption(driveRow) == 1 &&
          cam.sets == setsBeforeDrive && s->acceptsNativeShootingKeys() && cam.actions == 0);

    Screen *factoryGrid = createShootingScreen();
    const char *const slots[] = {
        "drive", "flash-mode", "flash-comp", "focus-mode", "focus-area",
        "exposure-comp", "iso", "metering", "white-balance", "dro-hdr"
    };
    cam.greyItem = -1;
    factoryGrid->onAction(ACT_NAV_UP, 1, app);
    for (const char *key : slots) {
        const int row = menuItemIndex(key);
        const int before = cam.optionIndex[row];
        factoryGrid->onAction(ACT_NAV_RIGHT, 1, app);
        if (row == menuItemIndex("drive")) {
            factoryGrid->onAction(ACT_CONFIRM, 1, app);
            shot(factoryGrid, app, canvas, shots, "fn-drive");
            factoryGrid->onAction(ACT_MENU, 1, app);
        }
        if (row == menuItemIndex("focus-area")) {
            factoryGrid->onAction(ACT_CONFIRM, 1, app);
            shot(factoryGrid, app, canvas, shots, "fn-focus");
            factoryGrid->onAction(ACT_MENU, 1, app);
        }
        factoryGrid->onAction(ACT_DIAL_MAIN_CW, 1, app);
        check(key, cam.item == row && cam.optionIndex[row] != before && cam.actions == 0);
    }
    factoryGrid->onAction(ACT_NAV_RIGHT, 1, app);
    factoryGrid->onAction(ACT_MENU, 1, app);
    check("all factory cells remain reachable in order and exit without native input",
          cam.actions == 0 && factoryGrid->acceptsNativeShootingKeys());
    delete factoryGrid;

    shootKeymap().set(SK_UP, SF_QUICK_BAR);
    s->onAction(ACT_NAV_UP, 1, app);
    for (int i = 0; i < 6; ++i) s->onAction(ACT_NAV_RIGHT, 1, app);
    s->onAction(ACT_CONFIRM, 1, app);
    check("the quick-bar Fn cell opens the same custom panel", !s->acceptsNativeShootingKeys() && cam.actions == 0);
    s->onAction(ACT_FN, 1, app);
    check("Fn closes the panel", s->acceptsNativeShootingKeys());
    shootKeymap().set(SK_UP, SF_STOCK_FN);
    s->onAction(ACT_NAV_UP, 1, app);
    s->onAction(ACT_RETURN_TO_SHOOTING, 1, app);
    check("half-press return closes the Fn overlay", s->acceptsNativeShootingKeys());

    // A native details screen can still change settings while the model reads on its idle period.
    for (int i = 0; i < 3; i++) { clk.t += 66; m.tick(); }
    int readsBefore = cam.reads;
    put(cam.state, SET_ISO, 500);
    put(cam.state, SET_WB, 4);
    clk.t += 66; m.tick();
    check("no extra read while nothing reports a return", cam.reads == readsBefore);
    // The native screen closes: the platform bumps menuPrepGen; the next tick reads at once.
    cam.gen++;
    clk.t += 66; m.tick();
    int liveISO = 0, wb = 0;
    m.state().get(SET_ISO, &liveISO); m.state().get(SET_WB, &wb);
    check("return from the stock screen reads in the same tick", cam.reads == readsBefore + 1);
    check("the HUD model has the stock grid's ISO and WB", liveISO == 500 && wb == 4);
    clk.t += 66; m.tick();
    check("one read per return (no read storm)", cam.reads == readsBefore + 1);

    app.injectAction(ACT_MENU, 1);
    check("opening a menu publishes panel ownership on dispatch", !shootingVisible);
    app.injectAction(ACT_RETURN_TO_SHOOTING, 1);
    check("returning to shooting publishes ownership on dispatch", shootingVisible);

    delete s;
    return failures != 0;
}
