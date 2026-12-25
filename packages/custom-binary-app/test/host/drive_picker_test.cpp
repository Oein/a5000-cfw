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

using namespace uicore;

namespace {

struct TestCamera : CameraControl {
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *out) {
        out->shutterNum = 30;
        out->shutterDen = 1;
        return true;
    }
};

const Color kBorder = {0x44, 0x47, 0x4c, 255};

const u8 *pixel(const Canvas &canvas, int x, int y) {
    return canvas.pixels() + 4 * (y * canvas.width() + x);
}

bool colorAt(const Canvas &canvas, int x, int y, Color color) {
    const u8 *p = pixel(canvas, x, y);
    return p[0] == color.r && p[1] == color.g && p[2] == color.b && p[3] == color.a;
}

Rect cardBounds(const Canvas &frame) {
    const int center = frame.width() / 2;
    int top = 0;
    while (top < frame.height() && !colorAt(frame, center, top, kBorder)) ++top;
    int bottom = frame.height() - 1;
    while (bottom > top && !colorAt(frame, center, bottom, kBorder)) --bottom;
    assert(top < bottom);
    int left = center;
    int right = center;
    while (left > 0 && colorAt(frame, left - 1, top, kBorder)) --left;
    while (right + 1 < frame.width() && colorAt(frame, right + 1, top, kBorder)) ++right;
    assert(left > 0 && right < frame.width() - 1 && left + right >= frame.width() - 2);
    assert(left + right < frame.width());
    return Rect{left, top, right - left + 1, bottom - top + 1};
}

void checkFrame(const Canvas &frame, const Canvas &shooting, const Gfx &gfx, Rect card, bool bracket) {
    const int right = card.x + card.w - 1;
    const int bottom = card.y + card.h - 1;
    for (int y = 0; y < frame.height(); ++y) {
        for (int x = 0; x < frame.width(); ++x) {
            if (y < card.y || y > bottom || x < card.x || x > right) {
                if (memcmp(pixel(frame, x, y), pixel(shooting, x, y), 4) != 0) {
                    fprintf(stderr, "%s drive picker paints outside its card at (%d, %d)\n",
                            bracket ? "Bracket" : "Timer", x, y);
                    assert(false);
                }
            } else if (x == card.x || x == right || y == card.y || y == bottom) {
                assert(colorAt(frame, x, y, kBorder));
            }
        }
    }

    // The vertical rule starts below the title, before the first option row.
    const int headY = card.y + 60;
    int divider = card.x + 1;
    while (divider < right && !colorAt(frame, divider, headY, kBorder)) ++divider;
    assert(divider < right);
    const char *heading = bracket ? "셀프타이머 (사용 불가)" : "셀프타이머";
    const int headingX = divider + 15;
    assert(headingX + gfx.textWidth(GF_UI_20, heading) < right);

    bool accentLeft = false, accentRight = false;
    for (int y = headY + 30; y < bottom; ++y) {
        for (int x = card.x + 1; x < right; ++x) {
            if (colorAt(frame, x, y, sonyOrange())) {
                if (x < divider) accentLeft = true;
                if (x > divider) accentRight = true;
            }
        }
    }
    assert(accentLeft == bracket && accentRight == !bracket);
}

void run(const char *assets, const char *previews) {
    TestCamera camera;
    Platform platform = Platform();
    platform.camera = &camera;
    App app;
    Options options = Options();
    options.assetsDir = assets;
    assert(app.init(options, platform));
    assert(app.model().refresh());
    assert(app.gfx().hasFonts() == (assets != nullptr));
    assert(app.gfx().hasIcons() == (assets != nullptr));

    std::unique_ptr<Screen> screen(createShootingScreen());
    Canvas shooting, frame;
    screen->draw(shooting, app);
    screen->onAction(ACT_NAV_LEFT, 1, app);
    screen->onAction(ACT_NAV_RIGHT, 1, app);
    screen->onAction(ACT_NAV_DOWN, 1, app);  // Self-timer column, 2 s.
    screen->draw(frame, app);
    const Rect timer = cardBounds(frame);
    checkFrame(frame, shooting, app.gfx(), timer, false);
    if (previews) assert(frame.writePAM((std::string(previews) + "/timer-active.pam").c_str()));

    screen->onAction(ACT_NAV_LEFT, 1, app);
    screen->onAction(ACT_NAV_UP, 1, app);  // Wrap from single shooting to bracket.
    screen->onAction(ACT_NAV_RIGHT, 1, app);  // Unavailable while bracket is selected.
    screen->draw(frame, app);
    const Rect bracket = cardBounds(frame);
    assert(timer.x == bracket.x && timer.y == bracket.y && timer.w == bracket.w && timer.h == bracket.h);
    checkFrame(frame, shooting, app.gfx(), bracket, true);
    if (previews) assert(frame.writePAM((std::string(previews) + "/timer-unavailable.pam").c_str()));
    puts(assets ? "PASS drive picker with baked fonts and icons" : "PASS drive picker with fallback font");
}

} // namespace

int main(int argc, char **argv) {
    run(nullptr, nullptr);
    if (argc > 1) run(argv[1], argc > 2 ? argv[2] : nullptr);
}
