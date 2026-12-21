// Link with the host libuicore.a. Optional arguments load camera assets and save a preview.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/screen.h"

#include <cassert>
#include <cstring>

using namespace uicore;

namespace {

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
};

const int kShutterY = 285, kApertureY = 317;
const u8 kTrack[] = {192, 192, 192, 192};
const u8 kThumb[] = {255, 154, 46, 255};

int marker(const Canvas &c, int y) {
    for (int x = 0; x < PANEL_W; ++x) {
        if (std::memcmp(c.pixels() + (y * PANEL_W + x) * 4, kThumb, sizeof kThumb) == 0)
            return x + 3;
    }
    return -1;
}

int trackEdge(const Canvas &c, int y, bool right) {
    for (int i = 0; i < PANEL_W; ++i) {
        int x = right ? PANEL_W - 1 - i : i;
        if (std::memcmp(c.pixels() + (y * PANEL_W + x) * 4, kTrack, sizeof kTrack) == 0)
            return x;
    }
    return -1;
}

void sameLane(const Canvas &a, const Canvas &b, int centre) {
    const int first = (centre - 14) * PANEL_W * 4;
    assert(std::memcmp(a.pixels() + first, b.pixels() + first, 27 * PANEL_W * 4) == 0);
}

void checkValue(const Canvas &actual, const Gfx &gfx, int centre, const char *value) {
    const int right = 454 + gfx.textWidth(GF_OSD_21, "1/4000") + gfx.textWidth(GF_OSD_26, "1/4000");
    const int x = right - gfx.textWidth(GF_OSD_26, value);
    Canvas expected;
    expected.clear(rgba(0, 0, 0, 0));
    gfx.text(expected, GF_OSD_26, x, centre + 9, value, rgb(255, 255, 255));
    int pixels = 0;
    for (int y = centre - 16; y < centre + 14; ++y) {
        for (int i = x - 2; i < right + 2; ++i) {
            const int offset = (y * PANEL_W + i) * 4;
            if (!expected.pixels()[offset + 3]) continue;
            assert(std::memcmp(actual.pixels() + offset, expected.pixels() + offset, 4) == 0);
            ++pixels;
        }
    }
    assert(pixels > 0);
}

bool hasBulbLabel(const Canvas &actual, const Gfx &gfx) {
    Canvas label;
    label.clear(rgba(0, 0, 0, 0));
    const int width = gfx.textWidth(GF_OSD_40, "BULB");
    gfx.text(label, GF_OSD_40, 2, 462, "BULB", rgb(255, 212, 0));
    for (int x = 2; x < PANEL_W - width - 4; ++x) {
        bool match = true;
        for (int y = 415; match && y < PANEL_H; ++y) {
            for (int i = 0; i < width + 4; ++i) {
                const u8 *pixel = label.pixels() + (y * PANEL_W + i) * 4;
                if (pixel[3] && std::memcmp(pixel, actual.pixels() + (y * PANEL_W + i + x) * 4, 4)) {
                    match = false;
                    break;
                }
            }
        }
        if (match) return true;
    }
    return false;
}

} // namespace

int main(int argc, char **argv) {
    TestCamera camera;
    camera.state.monitorDisplayMask = 1u << DISP_GRAPHIC;
    camera.state.has[SET_EXPOSURE_MODE] = camera.state.has[SET_FOCUS_MODE] = camera.state.has[SET_ISO] = true;
    camera.state.v[SET_EXPOSURE_MODE] = 16;
    camera.state.v[SET_FOCUS_MODE] = 6;
    camera.state.v[SET_ISO] = 250;
    camera.state.aspectRaw = 1;
    camera.state.shotsRemaining = 123;
    camera.state.batteryPct = 98;
    Platform platform = Platform();
    platform.camera = &camera;
    Options options = Options();
    if (argc > 1) options.assetsDir = argv[1];
    App app;
    assert(app.init(options, platform));

    Screen *screen = createShootingScreen();
    Canvas both, single;

    camera.state.shutterNum = 30;
    camera.state.shutterDen = 1;
    camera.state.apertureX100 = 100;
    camera.state.apertureMinX100 = 100;
    camera.state.apertureMaxX100 = 2200;
    assert(app.model().refresh());
    screen->draw(both, app);
    if (argc > 2) assert(both.writePPM(argv[2]));
    const int left = marker(both, kShutterY);
    assert(left >= 0 && marker(both, kApertureY) == left);
    assert(trackEdge(both, kShutterY, true) == trackEdge(both, kApertureY, true));
    checkValue(both, app.gfx(), kShutterY, "30\"");
    checkValue(both, app.gfx(), kApertureY, "F1.0");

    camera.state.apertureX100 = 0;
    assert(app.model().refresh());
    screen->draw(single, app);
    sameLane(both, single, kShutterY);
    assert(marker(single, kApertureY) == -1);

    camera.state.shutterNum = camera.state.shutterDen = 0;
    camera.state.apertureX100 = 100;
    assert(app.model().refresh());
    screen->draw(single, app);
    sameLane(both, single, kApertureY);
    assert(marker(single, kShutterY) == -1);

    camera.state.shutterNum = 1;
    camera.state.shutterDen = 4000;
    camera.state.apertureX100 = 2200;
    assert(app.model().refresh());
    screen->draw(both, app);
    const int right = marker(both, kShutterY);
    assert(right > left && marker(both, kApertureY) == right);
    assert(trackEdge(both, kShutterY, false) == left);
    assert(trackEdge(both, kApertureY, false) == left);
    checkValue(both, app.gfx(), kShutterY, "1/4000");
    checkValue(both, app.gfx(), kApertureY, "F22");

    camera.state.shutterDen = 60;
    camera.state.apertureX100 = 560;
    assert(app.model().refresh());
    screen->draw(both, app);
    assert(trackEdge(both, kShutterY, false) == left && trackEdge(both, kShutterY, true) == right - 1);
    assert(trackEdge(both, kApertureY, false) == left && trackEdge(both, kApertureY, true) == right - 1);
    assert(marker(both, kShutterY) > left && marker(both, kShutterY) < right);
    assert(marker(both, kApertureY) > left && marker(both, kApertureY) < right);

    camera.state.shutterDen = 2;
    camera.state.apertureX100 = 350;
    camera.state.apertureMinX100 = 350;
    camera.state.apertureMaxX100 = 3600;
    assert(app.model().refresh());
    screen->draw(both, app);
    assert(marker(both, kShutterY) > left);
    assert(marker(both, kApertureY) == left);
    checkValue(both, app.gfx(), kApertureY, "F3.5");

    camera.state.apertureMaxX100 = 0;
    assert(app.model().refresh());
    screen->draw(single, app);
    sameLane(both, single, kShutterY);
    assert(marker(single, kApertureY) == -1);
    assert(trackEdge(single, kApertureY, false) == -1);

    camera.state.apertureMaxX100 = 3600;
    camera.state.apertureX100 = 100;
    assert(app.model().refresh());
    screen->draw(single, app);
    assert(marker(single, kApertureY) == -1);

    camera.state.v[SET_EXPOSURE_MODE] = 19; // M
    camera.state.shutterNum = camera.state.shutterDen = 0;
    assert(app.model().refresh());
    screen->draw(single, app);
    assert(!hasBulbLabel(single, app.gfx()));
    camera.state.shutterBulb = true;
    assert(app.model().refresh());
    screen->draw(both, app);
    assert(hasBulbLabel(both, app.gfx()));
    assert(trackEdge(both, kShutterY, false) == -1);
    camera.state.shutterBulb = false;
    camera.state.shutterNum = 30;
    camera.state.shutterDen = 1;
    assert(app.model().refresh());
    screen->draw(single, app);
    assert(!hasBulbLabel(single, app.gfx()));
    assert(marker(single, kShutterY) == left);
    delete screen;
}
