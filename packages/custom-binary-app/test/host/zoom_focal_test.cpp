// Focal-length readout next to the W-T zoom bar (display/0016 s21). Link with the host libuicore.a.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/screen.h"

#include <cassert>
#include <cstring>

using namespace uicore;

namespace {

class TestClock : public Clock {
public:
    long ms;
    TestClock() : ms(1000) {}
    long nowMs() { return ms; }
};

class TestCamera : public CameraControl {
public:
    CameraState state;
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *out) { *out = state; return true; }
    int readSettingOption(int) { return 0; }
    void readSmile(SmileMeter *out) { *out = state.smile; }
};

int dp(int v) { return (v * 17 + 5) / 10; }   // as in shooting_osd.cpp

// Whether the text is drawn in white at (x, baseline): every glyph pixel matches, or (hidden) none does.
bool shown(const Canvas &actual, const Gfx &gfx, int x, int baseline, const char *text) {
    Canvas expected;
    expected.clear(rgba(0, 0, 0, 0));
    gfx.text(expected, GF_OSD_26, x, baseline, text, rgb(255, 255, 255));
    int glyph = 0, match = 0;
    for (int i = 0; i < PANEL_W * PANEL_H * 4; i += 4) {
        if (expected.pixels()[i + 3] != 255) continue;
        ++glyph;
        match += !std::memcmp(actual.pixels() + i, expected.pixels() + i, 4);
    }
    assert(glyph > 0);
    assert(match == 0 || match == glyph);
    return match == glyph;
}

// The bar's text position (drawBar: W, dp(180) track, T, dp(12), text; centred on the panel).
int barTextX(const Gfx &gfx, const char *text) {
    const int total = gfx.textWidth(GF_OSD_26, "W") + dp(180) + gfx.textWidth(GF_OSD_26, "T") +
                      gfx.textWidth(GF_OSD_26, text) + dp(12);
    return (PANEL_W - total) / 2 + total - gfx.textWidth(GF_OSD_26, text);
}

} // namespace

int main() {
    TestCamera camera;
    TestClock clock;
    Platform platform = Platform();
    platform.camera = &camera;
    platform.clock = &clock;
    Options options = Options();
    App app;
    assert(app.init(options, platform));
    const Gfx &gfx = app.gfx();
    const int y = 408;                                  // Graphic Display baseline of the zoom row

    camera.state.monitorDisplayMask = 1u << DISP_GRAPHIC;
    camera.state.zoomPermille = 0;
    camera.state.focalMm = 16;
    assert(app.model().refresh());
    Screen *screen = createShootingScreen();
    Canvas canvas;
    screen->draw(canvas, app);                          // first value: no bar yet
    assert(!shown(canvas, gfx, barTextX(gfx, "16mm"), y, "16mm"));

    // Optical travel: the bar shows the focal length while it moves.
    camera.state.zoomPermille = 290;
    camera.state.focalMm = 29;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    assert(shown(canvas, gfx, barTextX(gfx, "29mm"), y, "29mm"));

    // Clear Image range: focal length, then the kind mark, as the stock "50mm C x1.2".
    const char *both = "50mm  C x1.2";
    camera.state.zoomPermille = 600;
    camera.state.focalMm = 50;
    camera.state.zoomKind = 2;
    camera.state.zoomMag10 = 12;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    assert(shown(canvas, gfx, barTextX(gfx, both), y, both));

    // Two seconds later the bar and the focal length go; the kind mark stays, centred.
    clock.ms += 2000;
    screen->draw(canvas, app);
    assert(!shown(canvas, gfx, barTextX(gfx, both), y, both));
    const char *mark = "C x1.2";
    assert(shown(canvas, gfx, (PANEL_W - gfx.textWidth(GF_OSD_26, mark)) / 2, y, mark));

    // No power zoom lens (focal length 0): the bar carries only the kind mark.
    camera.state.zoomPermille = 700;
    camera.state.focalMm = 0;
    camera.state.zoomMag10 = 15;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    assert(shown(canvas, gfx, barTextX(gfx, "C x1.5"), y, "C x1.5"));

    delete screen;
    return 0;
}
