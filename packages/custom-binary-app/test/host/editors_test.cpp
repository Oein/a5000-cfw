// Clock, area and DISP button screens: what each key stores.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/platform.h"
#include "uicore/screen.h"
#include <cstdio>
#include <cstring>

using namespace uicore;

struct TestClock : Clock { long t; TestClock() : t(1000) {} long nowMs() { return t += 200; } };
struct TestCamera : CameraControl {
    ClockValue clock;
    int writes; unsigned mask; bool accept;
    TestCamera() : writes(0), mask(0), accept(true), asked(false), ended(false) {}
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *s) { *s = CameraState(); s->monitorDisplayMask = 3; return true; }
    bool readClock(ClockValue *v) { *v = clock; return true; }
    bool writeClock(const ClockValue &v) { ++writes; if (accept) clock = v; return accept; }
    bool asked, ended;
    bool clockStartAsked() { return asked; }
    void clockStartEnd() { ended = true; asked = false; }
    bool setDisplayMask(unsigned m) { mask = m; return true; }
};

static int failures;
static void check(const char *what, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) ++failures; }
static void tap(App &app, Action a, int n = 1) { while (n--) { app.injectAction(a, 1); app.injectAction(a, 0); } }
static bool is(const ClockValue &v, int y, int mo, int d, int h, int mi) {
    return v.year == y && v.month == mo && v.day == d && v.hour == h && v.minute == mi;
}
static ClockValue at(int y, int mo, int d, int h, int mi) {
    ClockValue v = { y, mo, d, h, mi, 30, 540, false, 60, 0, 2013 };
    return v;
}

int main() {
    TestClock clk; TestCamera cam;
    Platform plat = Platform(); plat.camera = &cam; plat.clock = &clk;
    App app;
    if (!app.init(Options(), plat)) return 1;
    app.model().refresh();

    cam.clock = at(2026, 12, 31, 23, 30);
    app.pushScreen(createEditorScreen(app, 143));
    tap(app, ACT_CONFIRM);
    check("daylight saving on moves the clock over the year", cam.clock.dst && is(cam.clock, 2027, 1, 1, 0, 30));
    tap(app, ACT_CONFIRM);
    check("and off moves it back", !cam.clock.dst && is(cam.clock, 2026, 12, 31, 23, 30));
    tap(app, ACT_NAV_DOWN, 2); tap(app, ACT_CONFIRM);
    check("the date format steps without moving the clock", cam.clock.format == 1 && is(cam.clock, 2026, 12, 31, 23, 30));
    tap(app, ACT_NAV_UP); tap(app, ACT_CONFIRM);
    tap(app, ACT_NAV_RIGHT); tap(app, ACT_NAV_DOWN, 10);
    const int before = cam.writes;
    tap(app, ACT_CONFIRM);
    check("a shorter month limits the day", cam.writes == before + 1 && is(cam.clock, 2026, 2, 28, 23, 30));
    tap(app, ACT_CONFIRM); tap(app, ACT_NAV_UP); tap(app, ACT_MENU);
    check("MENU in the fields stores nothing", cam.writes == before + 1 && !strcmp(app.topTitle(), "EDITOR"));
    tap(app, ACT_MENU);

    cam.clock = at(2028, 2, 29, 5, 0);
    app.pushScreen(createEditorScreen(app, 144));
    tap(app, ACT_NAV_UP, 13); tap(app, ACT_CONFIRM);
    check("a new area moves the local time", cam.clock.offset == 0 && is(cam.clock, 2028, 2, 28, 20, 0));
    check("and closes the screen", strcmp(app.topTitle(), "EDITOR") != 0);
    app.pushScreen(createEditorScreen(app, 144));
    cam.accept = false;
    tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM);
    check("a refused area stays on the screen", !strcmp(app.topTitle(), "EDITOR") && cam.clock.offset == 0);
    tap(app, ACT_MENU);

    app.pushScreen(createEditorScreen(app, 52));
    tap(app, ACT_CONFIRM); tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM); tap(app, ACT_NAV_DOWN, 3); tap(app, ACT_CONFIRM);
    check("an empty DISP list is not stored", cam.mask == 0 && !strcmp(app.topTitle(), "EDITOR"));
    tap(app, ACT_NAV_UP); tap(app, ACT_CONFIRM); tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM);
    check("the chosen displays are stored", cam.mask == 8 && strcmp(app.topTitle(), "EDITOR") != 0);
    // The tip text belongs to the camera: set A5K_STOCK_ROOT to a private rootfs to walk the list too.
    Screen *tips = createEditorScreen(app, 156);
    app.pushScreen(tips);
    tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM, 2); tap(app, ACT_NAV_DOWN, 3);
    Canvas tip;
    tips->draw(tip, app);
    tap(app, ACT_MENU, 3);
    check("the tip list opens and closes", strcmp(app.topTitle(), "EDITOR") != 0);

    while (std::strcmp(app.topTitle(), "SHOOTING")) app.popScreen();
    cam.asked = true;
    clockStartService(app);
    tap(app, ACT_MENU);
    check("first setup: the area screen comes first and can be left", !std::strcmp(app.topTitle(), "SHOOTING") && !cam.ended);
    clockStartService(app);
    clockStartService(app);
    check("then the date screen, once", !std::strcmp(app.topTitle(), "EDITOR") && !cam.ended);
    tap(app, ACT_MENU);
    clockStartService(app);
    check("then the setup ends with the notice", cam.ended && !std::strcmp(app.topTitle(), "APP_NOTICE"));
    tap(app, ACT_CONFIRM);
    clockStartService(app);
    check("any key closes it and nothing follows", !std::strcmp(app.topTitle(), "SHOOTING"));
    return failures ? 1 : 0;
}
