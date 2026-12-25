// Link with the host libuicore.a. Pass uicore/build/assets to also exercise the baked
// fonts and icons, followed by an optional output directory for the two previews.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/screen.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace uicore;

namespace {

struct TestCamera : CameraControl {
    bool connect() override { return true; }
    void disconnect() override {}
    bool connected() const override { return true; }
    bool dryrun() const override { return false; }
    int readInfo(int *, int *, int) override { return 0; }
    int itemAvail(int, int) override { return AV_OK; }
    bool readState(CameraState *out) override {
        out->shutterNum = 30;
        out->shutterDen = 1;
        return true;
    }
};

const u8 *pixel(const Canvas &canvas, int x, int y) {
    return canvas.pixels() + 4 * (y * canvas.width() + x);
}

bool same(const Canvas &a, const Canvas &b, int x, int y) {
    return std::memcmp(pixel(a, x, y), pixel(b, x, y), 4) == 0;
}

Rect railBounds(const Canvas &frame, const Canvas &shooting) {
    // Derive the boundary from the topmost horizontal stroke of the docked panel.
    int left = PANEL_W, top = 0;
    for (; top < PANEL_H && left == PANEL_W; ++top)
        for (int x = 0; x < PANEL_W; ++x)
            if (!same(frame, shooting, x, top)) { left = x; break; }
    --top;
    assert(top >= 0 && top < 50 && left < 50);
    int right = left;
    while (right < PANEL_W && !same(frame, shooting, right, top)) ++right;
    assert(right > left + 150 && right < PANEL_W * 3 / 4);
    int bottom = top;
    while (bottom < PANEL_H && !same(frame, shooting, left, bottom)) ++bottom;
    assert(bottom > PANEL_H * 3 / 4 && bottom <= PANEL_H);

    for (int y = 0; y < PANEL_H; ++y) {
        for (int x = 0; x < PANEL_W; ++x) {
            if (y >= top && y < bottom && x >= left && x < right) continue;
            if (!same(frame, shooting, x, y)) {
                std::fprintf(stderr, "Drive chooser paints outside its left rail at (%d, %d)\n", x, y);
                assert(false);
            }
        }
    }
    return Rect{left, top, right - left, bottom - top};
}

struct Point { int x, y; };

bool completeTitle(const Canvas &frame, const Gfx &gfx, const char *label, Rect region) {
    for (int font : {GF_UI_19, GF_UI_20}) {
        Canvas reference;
        reference.clear(rgb(0, 0, 0));
        gfx.text(reference, font, 0, 28, label, rgb(255, 255, 255), false);
        std::vector<Point> stroke;
        int lastX = 0, lastY = 0;
        for (int y = 0; y < 33; ++y)
            for (int x = 0; x < PANEL_W; ++x)
                if (pixel(reference, x, y)[1] > 180) {
                    stroke.push_back(Point{x, y});
                    if (x > lastX) lastX = x;
                    if (y > lastY) lastY = y;
                }
        if (stroke.empty()) continue;
        for (int y = region.y; y + lastY < region.y + region.h; ++y) {
            for (int x = region.x; x + lastX < region.x + region.w; ++x) {
                size_t i = 0;
                for (; i < stroke.size(); ++i) {
                    const u8 *p = pixel(frame, x + stroke[i].x, y + stroke[i].y);
                    if (p[1] < 83) break;
                }
                if (i == stroke.size()) return true;
            }
        }
    }
    return false;
}

int focusStart(const Canvas &frame, Rect panel) {
    // Find the first long amber focus stroke. The headings and saved-value dot
    // may contain amber pixels, but do not span thirty consecutive columns.
    for (int y = panel.y + 80; y < panel.y + panel.h - 58; ++y) {
        int run = 0;
        for (int x = panel.x; x < panel.x + panel.w; ++x) {
            const u8 *p = pixel(frame, x, y);
            run = p[0] > 210 && p[1] > 150 && p[2] < 110 ? run + 1 : 0;
            if (run == 30) return x - run + 1;
        }
    }
    return -1;
}

void run(const char *assets, const char *previews) {
    TestCamera camera;
    Platform platform = {};
    platform.camera = &camera;
    App app;
    Options options = {};
    options.assetsDir = assets;
    assert(app.init(options, platform) && app.model().refresh());
    assert(app.gfx().hasFonts() == (assets != nullptr));
    assert(app.gfx().hasIcons() == (assets != nullptr));

    std::unique_ptr<Screen> screen(createShootingScreen());
    Canvas shooting, enabled, disabled;
    // The rail clears ordinary shooting marks. Capture the steady live-view
    // background with the existing no-info DISP mode for pixel comparisons.
    screen->onAction(ACT_CUSTOM_1, 1, app);
    screen->draw(shooting, app);
    screen->onAction(ACT_NAV_LEFT, 1, app);
    screen->onAction(ACT_NAV_RIGHT, 1, app);
    screen->onAction(ACT_NAV_DOWN, 1, app);  // Self-timer column, 2 s.
    screen->draw(enabled, app);
    const Rect timer = railBounds(enabled, shooting);
    const int secondary = focusStart(enabled, timer);
    assert(secondary > timer.x + 50);

    screen->onAction(ACT_NAV_LEFT, 1, app);
    screen->onAction(ACT_NAV_UP, 1, app);  // Wrap from single shooting to bracket.
    screen->onAction(ACT_NAV_RIGHT, 1, app);  // Unavailable while bracket is selected.
    screen->draw(disabled, app);
    const Rect bracket = railBounds(disabled, shooting);
    assert(timer.x == bracket.x && timer.y == bracket.y && timer.w == bracket.w && timer.h == bracket.h);
    const int primary = focusStart(disabled, bracket);
    assert(primary >= bracket.x && primary < secondary);
    const char *heading = assets ? "셀프타이머 (사용 불가)" : "Self-timer (Unavailable)";
    const Rect secondHeading = {secondary, bracket.y + 50, bracket.x + bracket.w - secondary, 40};
    assert(completeTitle(disabled, app.gfx(), heading, secondHeading));

    if (previews) {
        assert(enabled.writePAM((std::string(previews) + "/timer-active.pam").c_str()));
        assert(disabled.writePAM((std::string(previews) + "/timer-unavailable.pam").c_str()));
    }
    std::puts(assets ? "PASS docked Drive picker with baked fonts and icons"
                     : "PASS docked Drive picker with fallback font");
}

} // namespace

int main(int argc, char **argv) {
    run(nullptr, nullptr);
    if (argc > 1) run(argv[1], argc > 2 ? argv[2] : nullptr);
}
