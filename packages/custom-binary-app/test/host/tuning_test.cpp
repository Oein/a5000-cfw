// Option + values screen: preview while adjusting, commit on OK, and restoration on MENU.
#include "uicore/app.h"
#include "uicore/apply.h"
#include "uicore/canvas.h"
#include "uicore/menu_gen.h"
#include "uicore/platform.h"
#include "uicore/screen.h"
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

using namespace uicore;

struct TestClock : Clock { long t; TestClock() : t(1000) {} long nowMs() { return t += 200; } };
struct Call { int option, v[3]; bool verify; };
struct TestCamera : CameraControl {
    int item, current, axes, result, stock;
    std::map<int, std::vector<int> > stored;
    std::vector<Call> calls;
    TestCamera() : item(-1), current(0), axes(3), result(APPLY_OK), stock(0) {}
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *s) { *s = CameraState(); return true; }
    int readSettingOption(int) { return current; }
    int itemAvail(int, int) { return AV_OK; }
    int systemAction(int, const char *) { ++stock; return SA_DONE; }
    int readTune(int, int option, int *v) {
        for (int i = 0; i < axes; ++i) v[i] = stored.count(option) ? stored[option][i] : 0;
        return axes;
    }
    int applyTune(int, int option, const int *v, bool verify) {
        Call c = { option, { v[0], v[1], v[2] }, verify };
        calls.push_back(c);
        if (result == APPLY_OK) { current = option; stored[option] = std::vector<int>(v, v + 3); }
        return result;
    }
};

static int failures;
static void check(const char *what, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) ++failures; }
static void tap(Screen *s, App &app, Action a) { s->onAction(a, 1, app); s->onAction(a, 0, app); Canvas c; s->draw(c, app); }

int main() {
    TestClock clk; TestCamera cam;
    Platform plat = Platform(); plat.camera = &cam; plat.clock = &clk;
    Options opt = Options();
    App app;
    if (!app.init(opt, plat)) return 1;
    app.model().refresh();

    const int style = menuItemIndex("creative-style");
    cam.stored[0] = { 1, 2, 3 };
    cam.stored[1] = { -1, 0, 1 };
    Screen *s = createTuningScreen(app, style);
    tap(s, app, ACT_NAV_DOWN);
    check("moving between styles writes nothing", cam.calls.empty());
    tap(s, app, ACT_NAV_RIGHT);
    check("entering the values previews the style with its stored axes",
          cam.calls.size() == 1 && cam.calls[0].option == 1 && cam.calls[0].v[0] == -1 && cam.calls[0].v[2] == 1 && !cam.calls[0].verify);
    tap(s, app, ACT_NAV_RIGHT);
    tap(s, app, ACT_NAV_DOWN);
    tap(s, app, ACT_DIAL_MAIN_CCW);
    check("Right and the wheel step the selected axis", cam.stored[1] == std::vector<int>({ 0, -1, 1 }));
    tap(s, app, ACT_MENU);
    check("MENU restores the tried style and the entry style",
          cam.current == 0 && cam.stored[0] == std::vector<int>({ 1, 2, 3 }) && cam.stored[1] == std::vector<int>({ -1, 0, 1 }));
    delete s;

    s = createTuningScreen(app, style);
    tap(s, app, ACT_NAV_RIGHT);
    for (int i = 0; i < 9; ++i) tap(s, app, ACT_NAV_RIGHT);
    check("a value stops at its limit", cam.stored[0][0] == 3);
    tap(s, app, ACT_CONFIRM);
    check("OK keeps the values and waits for the read-back", cam.calls.back().verify && cam.stored[0][0] == 3);
    const size_t committed = cam.calls.size();
    tap(s, app, ACT_MENU);
    check("nothing is restored after OK", cam.calls.size() == committed);
    delete s;

    cam.current = 5;                                    // Black & White
    s = createTuningScreen(app, style);
    tap(s, app, ACT_NAV_RIGHT);
    tap(s, app, ACT_NAV_DOWN);
    tap(s, app, ACT_NAV_RIGHT);
    check("saturation is skipped for a monochrome style", cam.stored[5][1] == 0 && cam.stored[5][2] == 1);
    delete s;

    cam.calls.clear(); cam.axes = 0; cam.current = 0;
    const int effect = menuItemIndex("picture-effect");
    s = createTuningScreen(app, effect);
    tap(s, app, ACT_NAV_DOWN);
    tap(s, app, ACT_NAV_RIGHT);
    tap(s, app, ACT_NAV_DOWN);
    tap(s, app, ACT_CONFIRM);
    check("an effect family opens its variants", !cam.calls.empty() && kMenuItems[effect].opts[cam.current].eng == 3);
    delete s;
    check("no stock screen was opened", cam.stock == 0);
    check("other rows have no such screen", !createTuningScreen(app, menuItemIndex("iso")));
    return failures != 0;
}
