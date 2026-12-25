// Start notice of the shooting screen (docs/RE/boot/0035). Link with the host libuicore.a.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/screen.h"

#include <cassert>
#include <cstring>

using namespace uicore;

namespace {

struct TestClock : Clock {
    long ms;
    TestClock() : ms(5000) {}
    long nowMs() { return ms; }
};

struct TestCamera : CameraControl {
    CameraState state;
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *out) { *out = state; return true; }
};

struct TestDisplay : Display {
    int shown;
    TestDisplay() : shown(-1) {}
    bool init() { return true; }
    void present(const Canvas &, const Rect &) {}
    void shutdown() {}
    const char *name() const { return "test"; }
    int panelShown() const { return shown; }
};

struct Fixture {
    TestClock clock;
    TestCamera camera;
    TestDisplay display;
    App app;
    Screen *screen;
    Canvas canvas;
    Fixture(int session, bool pending) {
        Platform p = Platform();
        p.camera = &camera; p.clock = &clock; p.display = &display;
        assert(app.init(Options(), p));
        camera.state.cardSession = session;
        camera.state.settingsSyncPending = pending;
        assert(app.model().refresh());
        screen = createShootingScreen();
    }
    // 0 = no notice, 1 = up (green mark), 2 = not up (red mark)
    int notice() {
        screen->draw(canvas, app);
        for (int x = 0; x < PANEL_W / 2; x++) {
            const u8 *p = canvas.pixels() + (366 * PANEL_W + x) * 4;
            if (p[0] == 0x3e && p[1] == 0xcf && p[2] == 0x6e) return 1;
            if (p[0] == 255 && p[1] == 48 && p[2] == 48) return 2;
        }
        return 0;
    }
};

} // namespace

int main() {
    {   // a platform that cannot tell shows nothing; the time starts with the first frame on the panel
        Fixture f(CARD_UP, false);
        assert(f.notice() == 0);
        f.display.shown = 0;
        f.clock.ms += 60000;
        assert(f.notice() == 0);
        f.display.shown = 1;
        assert(f.notice() == 1);
        f.clock.ms += 1900;
        assert(f.notice() == 1);
        f.clock.ms += 200;
        assert(f.notice() == 0);
        f.display.shown = 0; assert(f.notice() == 0);
        f.display.shown = 1; assert(f.notice() == 0);      // once per start
    }
    {   // settings still loading: a first notice, then "ready" when they are in
        Fixture f(CARD_UP, true);
        f.display.shown = 1;
        assert(f.notice() == 1);
        f.clock.ms += 30000; assert(f.notice() == 0);
        f.camera.state.settingsSyncPending = false;
        assert(f.app.model().refresh());
        assert(f.notice() == 1);
        f.clock.ms += 2100; assert(f.notice() == 0);
        f.camera.state.settingsSyncPending = true;
        assert(f.app.model().refresh());
        assert(f.notice() == 0);
    }
    const int down[] = { CARD_NONE, CARD_AWAY, CARD_DETACHED, CARD_LATCHED };
    for (int i = 0; i < 4; i++) {
        Fixture f(down[i], false);
        f.display.shown = 1;
        assert(f.notice() == 2);
        f.clock.ms += 4900; assert(f.notice() == 2);
        f.clock.ms += 200;  assert(f.notice() == 0);
        assert(f.screen->acceptsNativeShootingKeys());     // the notice is not a dialog
    }
    return 0;
}
