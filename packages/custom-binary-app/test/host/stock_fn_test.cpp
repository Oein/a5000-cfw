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
#include <cstring>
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
    char lastArg[64];
    TestCamera() : reads(0), sets(0), actions(0), lastKind(-1), gen(0), item(-1), option(-1) { lastArg[0] = 0; }
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int  readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *out) { *out = state; reads++; return true; }
    bool setSetting(int, int) { sets++; return true; }
    int  systemAction(int kind, const char *arg) {
        actions++; lastKind = kind;
        snprintf(lastArg, sizeof lastArg, "%s", arg ? arg : "");
        return SA_DONE;
    }
    int  menuPrepGen() { return gen; }
    int  readSettingOption(int) { return 1; }
    int  itemAvail(int, int) { return AV_OK; }
    int  applySetting(int row, int value) { item = row; option = value; return APPLY_OK; }
};

int main() {
    TestCamera cam;
    TestClock clk;
    cam.state.valid = true;
    put(cam.state, SET_ISO, 320);
    put(cam.state, SET_WB, 0);
    Platform plat = Platform();
    plat.camera = &cam;
    plat.clock = &clk;
    plat.coverLiveView = coverLiveView;
    Options opt = Options();
    App app;
    if (!app.init(opt, plat)) { printf("FAIL init\n"); return 1; }
    CameraModel &m = app.model();
    m.refresh();

    Screen *s = createShootingScreen();
    Canvas canvas;
    s->draw(canvas, app);

    check("UP is bound to Fn by default", shootKeymap().func(SK_UP) == SF_STOCK_FN);
    check("old saved Fn binding is accepted", shootFuncFromToken("stock-fn") == SF_STOCK_FN);
    s->onAction(ACT_NAV_UP, 1, app);
    check("Fn owns input without opening a stock view", !s->acceptsNativeShootingKeys() && cam.actions == 0);
    s->onAction(ACT_NAV_DOWN, 1, app);
    s->onAction(ACT_NAV_DOWN, 1, app);
    s->onAction(ACT_NAV_RIGHT, 1, app);  // ISO
    s->onAction(ACT_CONFIRM, 1, app);
    s->onAction(ACT_DIAL_MAIN_CW, 1, app);
    s->onAction(ACT_CONFIRM, 1, app);
    check("Fn applies the selected ISO through the shared menu route", cam.item == menuItemIndex("iso") && cam.option == 2);
    s->onAction(ACT_MENU, 1, app);
    check("MENU returns directly to shooting", s->acceptsNativeShootingKeys() && cam.actions == 0);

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
    int iso = 0, wb = 0;
    m.state().get(SET_ISO, &iso); m.state().get(SET_WB, &wb);
    check("return from the stock screen reads in the same tick", cam.reads == readsBefore + 1);
    check("the HUD model has the stock grid's ISO and WB", iso == 500 && wb == 4);
    clk.t += 66; m.tick();
    check("one read per return (no read storm)", cam.reads == readsBefore + 1);

    app.injectAction(ACT_MENU, 1);
    check("opening a menu publishes panel ownership on dispatch", !shootingVisible);
    app.injectAction(ACT_RETURN_TO_SHOOTING, 1);
    check("returning to shooting publishes ownership on dispatch", shootingVisible);

    delete s;
    return failures != 0;
}
