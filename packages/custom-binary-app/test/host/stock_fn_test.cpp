// cd uicore && make TARGET=host && g++ -std=c++11 -O1 -fno-rtti -fno-exceptions -Iinclude -I../platform/a5000-inproc \
//   ../test/host/stock_fn_test.cpp build/host/libuicore.a -o /tmp/stock_fn && /tmp/stock_fn
// The stock Fn grid fallback (docs/RE/input/0003 s2.2.3): the last quick-bar cell opens view/FNMENU through
// systemAction(SYS_OPEN_VIEW) on OK and closes the bar; the wheel does not change any setting on that cell;
// and when the platform reports that a stock screen closed (menuPrepGen changes), the model reads the
// camera in the same tick, so ISO and WB changed in the stock grid show at once.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/screen.h"
#include "uicore/keymap_shoot.h"
#include <cstdio>
#include <cstring>
using namespace uicore;

static int failures = 0;
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", name); failures += !ok; }

static void put(CameraState &s, int id, int v) { s.v[id] = v; s.has[id] = true; }

struct TestClock : Clock { long t; TestClock() : t(1000) {} long nowMs() { return t; } };

struct TestCamera : CameraControl {
    CameraState state;
    int reads, sets, actions, lastKind, gen;
    char lastArg[64];
    TestCamera() : reads(0), sets(0), actions(0), lastKind(-1), gen(0) { lastArg[0] = 0; }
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
    Options opt = Options();
    App app;
    if (!app.init(opt, plat)) { printf("FAIL init\n"); return 1; }
    CameraModel &m = app.model();
    m.refresh();

    Screen *s = createShootingScreen();
    Canvas canvas;
    s->draw(canvas, app);

    // NEW default (user request): the UP key opens the stock Sony Fn grid directly, not our quick bar.
    check("UP is bound to the stock Fn grid by default", shootKeymap().func(SK_UP) == SF_STOCK_FN);
    s->onAction(ACT_NAV_UP, 1, app);
    check("UP opens the stock Fn grid once", cam.actions == 1 && cam.lastKind == SYS_OPEN_VIEW);
    check("UP goes through view/FNMENU", strcmp(cam.lastArg, "view/FNMENU") == 0);
    cam.actions = 0; cam.lastKind = -1; cam.lastArg[0] = 0;

    // The quick bar still exists and its last cell opens the stock Fn grid as a fallback; it is just no
    // longer on a default key. Bind it to UP here to exercise that path, then walk to the last cell.
    shootKeymap().set(SK_UP, SF_QUICK_BAR);
    s->onAction(ACT_NAV_UP, 1, app);                 // open the quick bar
    // Walk RIGHT until the wheel changes no setting: only the stock Fn cell does that.
    int cell = 0;
    for (; cell < 12; cell++) {
        int setsBefore = cam.sets;
        s->onAction(ACT_DIAL_MAIN_CW, 1, app);
        if (cam.sets == setsBefore) break;
        s->onAction(ACT_DIAL_MAIN_CCW, 1, app);
        s->onAction(ACT_NAV_RIGHT, 1, app);
    }
    s->draw(canvas, app);
    check("the stock Fn cell is the 7th cell (6 setting cells before it)", cell == 6);
    check("the wheel on the stock Fn cell opens nothing", cam.actions == 0);

    s->onAction(ACT_CONFIRM, 1, app);
    check("OK opens the stock Fn grid once", cam.actions == 1 && cam.lastKind == SYS_OPEN_VIEW);
    check("through view/FNMENU", strcmp(cam.lastArg, "view/FNMENU") == 0);
    // The bar is closed: a second OK goes to the CENTER function (default mode picker), not the grid again.
    s->onAction(ACT_NAV_RIGHT, 1, app);
    check("the bar closed (RIGHT no longer moves a quick-bar cell into the grid)", cam.actions == 1);
    shootKeymap().set(SK_UP, SF_STOCK_FN);           // restore the shipped default

    // While the stock grid is up the model reads on its idle period only; the user changes ISO and WB there.
    for (int i = 0; i < 3; i++) { clk.t += 66; m.tick(); }
    int readsBefore = cam.reads;
    put(cam.state, SET_ISO, 500);
    put(cam.state, SET_WB, 4);
    clk.t += 66; m.tick();
    check("no extra read while nothing reports a return", cam.reads == readsBefore);
    // The grid closes: the platform bumps menuPrepGen; the next tick reads at once.
    cam.gen++;
    clk.t += 66; m.tick();
    int iso = 0, wb = 0;
    m.state().get(SET_ISO, &iso); m.state().get(SET_WB, &wb);
    check("return from the stock screen reads in the same tick", cam.reads == readsBefore + 1);
    check("the HUD model has the stock grid's ISO and WB", iso == 500 && wb == 4);
    clk.t += 66; m.tick();
    check("one read per return (no read storm)", cam.reads == readsBefore + 1);

    delete s;
    return failures != 0;
}
