// Link with uicore/build/host/libuicore.a. The last event of a burst can
// arrive inside the 25 ms render interval and have no release or repeat.
#include "uicore/app.h"
#include "uicore/screen.h"
#include <cstdio>
using namespace uicore;

struct TestInput : Input, Clock {
    long now = 1000;
    int taps = 0;
    long nowMs() { return now; }
    bool init() { return true; }
    void shutdown() {}
    int poll(InputEvent *out, int, int waitMs) {
        const long due = taps ? 1605 : 1600;
        if (taps < 2 && now + waitMs >= due) {
            now = due;
            ++taps;
            out->kind = EV_TOUCH;
            return 1;
        }
        now += waitMs;
        if (now < 2200) return 0;
        out->kind = EV_QUIT;
        return 1;
    }
};

struct TestScreen : Screen {
    long painted[3] = {};
    int position = 0;
    void onAction(Action a, int value, App &) {
        if (a == ACT_TOUCH && value && position < 2) ++position;
    }
    void draw(Canvas &, App &app) {
        if (!painted[position]) painted[position] = app.nowMs();
    }
    Context context() const { return CTX_PLAYBACK; }
    const char *title() const { return "test"; }
};

int main() {
    TestInput input;
    Platform p = Platform();
    p.input = &input;
    p.clock = &input;
    App app;
    Options opt = Options();
    opt.frameMs = 66;
    if (!app.init(opt, p)) return 1;
    TestScreen *s = new TestScreen();
    app.pushScreen(s);
    app.run();
    const bool ok = s->painted[1] == 1600 && s->painted[2] == 1625;
    printf("%s final event of a burst painted at its deadline (%ld, %ld)\n",
           ok ? "PASS" : "FAIL", s->painted[1], s->painted[2]);
    return !ok;
}
