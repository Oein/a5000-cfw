// The operation screen always ends its function, and running work cannot be closed.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/platform.h"
#include "uicore/screen.h"
#include <cstdio>
#include <cstring>

using namespace uicore;

struct TestClock : Clock { long t; TestClock() : t(1000) {} long nowMs() { return t += 200; } };
struct TestCamera : CameraControl {
    int op, state, begun, ended, steps, yes;
    TestCamera() : op(0), state(OpStatus::ASK), begun(0), ended(0), steps(0), yes(0) {}
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *s) { *s = CameraState(); return true; }
    bool opBegin(int o) { if (op) return false; op = o; ++begun; return true; }
    void opStatus(OpStatus *out) { *out = OpStatus(); out->state = state; }
    void opAnswer(bool y) { if (y) { ++yes; state = OpStatus::RUN; } }
    void opStep(int d) { steps += d; }
    void opEnd() { if (op) ++ended; op = 0; }
};

static int failures;
static void check(const char *what, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) ++failures; }
static void tap(App &app, Action a) { app.injectAction(a, 1); app.injectAction(a, 0); }

int main() {
    TestClock clk; TestCamera cam;
    Platform plat = Platform(); plat.camera = &cam; plat.clock = &clk;
    App app;
    if (!app.init(Options(), plat)) return 1;

    app.pushScreen(createOperationScreen(app, 150));
    check("one function at a time", createOperationScreen(app, 148) == 0);
    app.injectAction(ACT_RETURN_TO_SHOOTING, 1);
    check("a half press ends the function", cam.ended == 1 && !cam.op);

    app.pushScreen(createOperationScreen(app, 150));
    tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM);
    app.injectAction(ACT_RETURN_TO_SHOOTING, 1);
    tap(app, ACT_MENU);
    check("running work stays on the screen", cam.yes == 1 && cam.ended == 1 && !strcmp(app.topTitle(), "OPERATION"));

    cam.op = 0; cam.state = OpStatus::PICK;
    Screen *pick = createOperationScreen(app, 148);
    app.pushScreen(pick);
    tap(app, ACT_NAV_DOWN); tap(app, ACT_NAV_DOWN); tap(app, ACT_NAV_UP);
    check("up and down move the choice", cam.steps == 1);
    tap(app, ACT_MENU);
    check("MENU leaves without a choice", cam.yes == 1 && !cam.op);
    return failures ? 1 : 0;
}
