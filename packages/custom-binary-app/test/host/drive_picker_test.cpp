// Link with the host libuicore.a. Pass uicore/build/assets to also exercise the baked
// fonts and icons. An optional output directory receives previews. An optional third
// argument is an atlas directory that contains icons but lacks GF_UI_20.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/menu_gen.h"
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
    int drive = menuItemIndex("drive");
    bool timerGrey = false;
    int currentRaw = 6;

    int option(int raw) const {
        const MenuItem &item = kMenuItems[drive];
        for (int n = 0; n < item.nOpts; ++n)
            if (item.opts[n].eng == raw) return n;
        return -1;
    }

    bool connect() override { return true; }
    void disconnect() override {}
    bool connected() const override { return true; }
    bool dryrun() const override { return false; }
    int readInfo(int *, int *, int) override { return 0; }
    int readSettingOption(int item) override { return item == drive ? option(currentRaw) : -1; }
    int itemAvail(int item, int choice) override {
        return item == drive && timerGrey && (choice == option(5) || choice == option(6))
            ? AV_GREYED : AV_OK;
    }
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

void run(const char *assets, const char *previews, bool partial = false) {
    TestCamera camera;
    Platform platform = {};
    platform.camera = &camera;
    App app;
    Options options = {};
    options.assetsDir = assets;
    assert(app.init(options, platform) && app.model().refresh());
    const bool baked = assets && !partial;
    assert(app.gfx().hasFonts() == baked);
    assert(app.gfx().hasIcons() == (assets != nullptr));

    std::unique_ptr<Screen> screen(createShootingScreen());
    Canvas shooting, enabled, disabled;
    // The rail clears ordinary shooting marks. Capture the steady live-view
    // background with the existing no-info DISP mode for pixel comparisons.
    screen->onAction(ACT_CUSTOM_1, 1, app);
    screen->draw(shooting, app);
    assert(screen->acceptsNativeShootingKeys());
    screen->onAction(ACT_NAV_LEFT, 1, app);
    screen->onAction(ACT_NAV_RIGHT, 1, app);
    screen->draw(enabled, app);
    assert(!screen->acceptsNativeShootingKeys());
    const Rect timer = railBounds(enabled, shooting);
    const int secondary = focusStart(enabled, timer);
    assert(secondary > timer.x + 50);
    const char *heading = baked ? "셀프타이머" : "Self-timer";
    const Rect family = {timer.x + 10, timer.y + 90, secondary - timer.x - 12, 235};
    assert(completeTitle(enabled, app.gfx(), heading, family));
    const int dotX = timer.x + timer.w - 18;
    const int dotY = timer.y + 125;
    const u8 amber[] = {255, 188, 74};
    assert(!std::memcmp(pixel(enabled, dotX, dotY), amber, 3));

    screen->onAction(ACT_MENU, 1, app);
    assert(screen->acceptsNativeShootingKeys());
    camera.timerGrey = true;
    screen->onAction(ACT_NAV_LEFT, 1, app);
    screen->onAction(ACT_NAV_RIGHT, 1, app);
    screen->onAction(ACT_CONFIRM, 1, app);
    screen->draw(disabled, app);
    const Rect blocked = railBounds(disabled, shooting);
    assert(timer.x == blocked.x && timer.y == blocked.y && timer.w == blocked.w && timer.h == blocked.h);
    assert(focusStart(disabled, blocked) == -1);
    assert(completeTitle(disabled, app.gfx(), heading, family));
    const u8 dim[] = {132, 140, 150};
    assert(!std::memcmp(pixel(disabled, dotX, dotY), dim, 3));

    if (previews) {
        assert(enabled.writePAM((std::string(previews) + "/timer-active.pam").c_str()));
        assert(disabled.writePAM((std::string(previews) + "/timer-unavailable.pam").c_str()));
    }
    if (partial) {
        assert(app.gfx().textWidth(GF_UI_20, "Burst Timer") == 99);
        const struct { int raw; const char *label; } families[] = {
            {4, "Speed Pri."}, {7, "Burst Timer"}, {23, "Single Brkt."},
        };
        screen->onAction(ACT_MENU, 1, app);
        camera.timerGrey = false;
        for (const auto &value : families) {
            camera.currentRaw = value.raw;
            assert(app.model().refresh());
            screen->onAction(ACT_NAV_LEFT, 1, app);
            screen->draw(enabled, app);
            assert(completeTitle(enabled, app.gfx(), value.label, family));
            screen->onAction(ACT_MENU, 1, app);
        }
    }
    std::puts(partial ? "PASS docked Drive picker with fallback labels and baked icons"
              : baked ? "PASS docked Drive picker with baked fonts and icons"
                      : "PASS docked Drive picker with fallback font");
}

} // namespace

int main(int argc, char **argv) {
    run(nullptr, nullptr);
    if (argc > 1) run(argv[1], argc > 2 ? argv[2] : nullptr);
    if (argc > 3) run(argv[3], nullptr, true);
}
