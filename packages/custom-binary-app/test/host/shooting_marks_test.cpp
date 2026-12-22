// Link with the host libuicore.a. Uses the built-in font so no camera assets are needed.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/screen.h"

#include <cassert>
#include <cstring>
#include <initializer_list>

using namespace uicore;

namespace {

class TestClock : public Clock {
public:
    long ms;
    TestClock() : ms(1250) {}
    long nowMs() { return ms; }
};

class TestCamera : public CameraControl {
public:
    CameraState state;
    bool optionsReadable = true;

    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *out) { *out = state; return true; }
    int readSettingOption(int) { return optionsReadable ? 0 : -1; }
    void readSmile(SmileMeter *out) { *out = state.smile; }
};

void checkLabel(const Canvas &actual, const Gfx &gfx, int font, int x, int baseline,
                const char *label, Color color, bool visible) {
    Canvas expected;
    expected.clear(rgba(0, 0, 0, 0));
    gfx.text(expected, font, x, baseline, label, color);
    int glyphPixels = 0;
    for (int offset = 0; offset < PANEL_W * PANEL_H * 4; offset += 4) {
        if (expected.pixels()[offset + 3] == 0) continue;
        ++glyphPixels;
        if (visible) assert(!std::memcmp(actual.pixels() + offset, expected.pixels() + offset, 4));
        else assert(actual.pixels()[offset + 3] == 0);
    }
    assert(glyphPixels > 0);
}

void checkGridColumns(const Canvas &canvas, std::initializer_list<int> centers) {
    const u8 guide[] = {17, 17, 17, 136};
    for (int x = 0; x < PANEL_W; ++x) {
        auto onGuide = [&](int y) {
            return std::memcmp(canvas.pixels() + (y * PANEL_W + x) * 4, guide, sizeof(guide)) == 0;
        };
        bool expected = false;
        for (int center : centers) expected |= x == center - 1 || x == center;
        // Two rows away from horizontal lines distinguish fixed columns from diagonals.
        assert((onGuide(168) && onGuide(180)) == expected);
    }
}

void checkBlackGridDiagonal(const Canvas &canvas, int center) {
    int covered = 0;
    int totalAlpha = 0;
    for (int x = center - 3; x <= center + 3; ++x) {
        const u8 *pixel = canvas.pixels() + (100 * PANEL_W + x) * 4;
        assert(pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 0);
        assert(pixel[3] <= 5 * 17 && pixel[3] % 17 == 0);
        covered += pixel[3] > 0;
        totalAlpha += pixel[3] / 17;
    }
    assert(covered >= 3 && covered <= 5);
    assert(totalAlpha >= 13 && totalAlpha <= 15);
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

    camera.state.monitorDisplayMask = (1u << DISP_GRAPHIC) | (1u << DISP_ALL_INFO);
    camera.state.autoFramed = camera.state.focusMagnifier = camera.state.imageDatabaseError = true;
    camera.state.scene = SCENE_LANDSCAPE;
    camera.state.whiteBalanceKelvin = 4000;
    camera.state.whiteBalanceAB = 2;
    camera.state.whiteBalanceGM = -3;
    assert(app.model().refresh());

    Screen *screen = createShootingScreen();
    Canvas canvas;
    screen->draw(canvas, app);
    const Gfx &gfx = app.gfx();
    const char *noCard = "NO CARD";
    const int cardX = PANEL_W - 17 - gfx.textWidth(GF_OSD_24, noCard);
    const Color cardColor = rgb(255, 162, 0);
    checkLabel(canvas, gfx, GF_OSD_24, cardX, 48, noCard, cardColor, false);
    camera.state.mediaAbsent = true;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    checkLabel(canvas, gfx, GF_OSD_24, cardX, 48, noCard, cardColor, true);
    const int focusX = 20 + gfx.textWidth(GF_OSD_16, "AUTO FRAME") + 12;
    const int dbX = PANEL_W - 17 - gfx.textWidth(GF_OSD_16, "IMAGE DB");
    checkLabel(canvas, gfx, GF_OSD_16, 20, 144, "AUTO FRAME", rgb(255, 255, 255), true);
    checkLabel(canvas, gfx, GF_OSD_16, focusX, 144, "FOCUS MAG", rgb(255, 255, 255), true);
    checkLabel(canvas, gfx, GF_OSD_16, dbX, 144, "IMAGE DB", rgb(255, 196, 0), true);
    const int lampX = focusX + gfx.textWidth(GF_OSD_16, "FOCUS MAG") + 12;
    checkLabel(canvas, gfx, GF_OSD_16, lampX, 144, "AF ILLUM", rgb(255, 255, 255), false);
    camera.state.afIlluminator = true;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    checkLabel(canvas, gfx, GF_OSD_16, lampX, 144, "AF ILLUM", rgb(255, 255, 255), true);

    clock.ms += 625;
    screen->draw(canvas, app);
    checkLabel(canvas, gfx, GF_OSD_16, dbX, 144, "IMAGE DB", rgb(255, 196, 0), false);
    checkLabel(canvas, gfx, GF_OSD_16, lampX, 144, "AF ILLUM", rgb(255, 255, 255), true);
    camera.state.afIlluminator = false;
    assert(app.model().refresh());
    checkLabel(canvas, gfx, GF_OSD_24, cardX, 48, noCard, cardColor, false);

    // The other two stock replacements of the count blink in the same slot.
    camera.state.mediaAbsent = false;
    for (int mark : {int(MEDIA_MARK_UNAVAILABLE), int(MEDIA_MARK_ERROR)}) {
        const char *label = mark == MEDIA_MARK_UNAVAILABLE ? "----" : "CARD ERROR";
        const int x = PANEL_W - 17 - gfx.textWidth(GF_OSD_24, label);
        camera.state.mediaMark = mark;
        camera.state.shotsRemaining = -1;
        assert(app.model().refresh());
        clock.ms -= 625;
        screen->draw(canvas, app);
        checkLabel(canvas, gfx, GF_OSD_24, x, 48, label, rgb(221, 136, 0), true);
        clock.ms += 625;
        screen->draw(canvas, app);
        checkLabel(canvas, gfx, GF_OSD_24, x, 48, label, rgb(221, 136, 0), false);
    }
    // Movie mode shows the same marks in place of its remaining time (display/0016 s20).
    camera.state.modeMark = MODE_MARK_MOVIE;
    camera.state.movieState = MOVIE_STANDBY;
    camera.state.movieRemainSec = -1;
    for (int mark : {int(MEDIA_MARK_NO_CARD), int(MEDIA_MARK_UNAVAILABLE), int(MEDIA_MARK_ERROR)}) {
        const char *label = mark == MEDIA_MARK_NO_CARD ? noCard : mark == MEDIA_MARK_UNAVAILABLE ? "----" : "CARD ERROR";
        const Color color = mark == MEDIA_MARK_NO_CARD ? cardColor : rgb(221, 136, 0);
        const int x = PANEL_W - 17 - gfx.textWidth(GF_OSD_24, label);
        camera.state.mediaMark = mark;
        camera.state.mediaAbsent = mark == MEDIA_MARK_NO_CARD;
        assert(app.model().refresh());
        clock.ms -= 625;
        screen->draw(canvas, app);
        checkLabel(canvas, gfx, GF_OSD_24, x, 48, label, color, true);
        clock.ms += 625;
        screen->draw(canvas, app);
        checkLabel(canvas, gfx, GF_OSD_24, x, 48, label, color, false);
    }
    // A movie recorded from a still mode keeps its time; the still marks do not replace it.
    camera.state.modeMark = MODE_MARK_NONE;
    camera.state.movieState = MOVIE_REC;
    camera.state.movieRemainSec = 600;
    camera.state.mediaMark = MEDIA_MARK_NONE;
    camera.state.mediaAbsent = false;
    assert(app.model().refresh());
    clock.ms -= 625;
    screen->draw(canvas, app);
    Canvas timeOnly;
    std::memcpy(timeOnly.pixels(), canvas.pixels(), PANEL_W * PANEL_H * 4);
    camera.state.mediaMark = MEDIA_MARK_UNAVAILABLE;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    assert(!std::memcmp(timeOnly.pixels(), canvas.pixels(), PANEL_W * PANEL_H * 4));
    clock.ms += 625;
    camera.state.movieState = MOVIE_IDLE;
    camera.state.movieRemainSec = -1;

    camera.state.mediaMark = MEDIA_MARK_NO_CARD;
    camera.state.mediaAbsent = true;
    assert(app.model().refresh());

    screen->onAction(ACT_DELETE, 1, app);
    screen->draw(canvas, app);
    const char *wb = "4000K AB+2 GM-3";
    const int wbX = PANEL_W - 26 - gfx.textWidth(GF_UI_19, wb);
    const int wbBaseline = 228;
    auto checkDetail = [&](const char *value, int x, int baseline) {
        Canvas expected;
        expected.clear(rgba(0, 0, 0, 0));
        gfx.text(expected, GF_UI_19, x, baseline, value, rgb(255, 255, 255), false);
        int pixels = 0;
        for (int i = 0; i < PANEL_W * PANEL_H * 4; i += 4) {
            if (expected.pixels()[i + 3] != 255) continue;
            assert(!std::memcmp(canvas.pixels() + i, expected.pixels() + i, 4));
            ++pixels;
        }
        assert(pixels > 0);
    };
    checkDetail(wb, wbX, wbBaseline);
    auto alphaAt = [&](int x, int y) { return canvas.pixels()[(y * PANEL_W + x) * 4 + 3]; };
    assert(alphaAt(18, 157) >= 235);
    assert(alphaAt(320, 157) == 0);
    assert(alphaAt(PANEL_W - 17, 157) >= 235);

    const int styleAxisBaseline = 155 + 49 + 4 * 24;
    Canvas withoutAxes;
    std::memcpy(withoutAxes.pixels(), canvas.pixels(), PANEL_W * PANEL_H * 4);
    camera.state.styleRaw = 1;  // Standard
    camera.state.styleContrast = 2;
    camera.state.styleSaturation = -1;
    camera.state.styleSharpness = 3;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    const char *axes = gfx.hasFonts() ? "대비+2 채도-1 선명+3" : "Ctr+2 Sat-1 Shp+3";
    const int axesX = PANEL_W - 26 - gfx.textWidth(GF_UI_19, axes);
    assert(axesX >= PANEL_W - 218);
    checkDetail(axes, axesX, styleAxisBaseline);
    assert(alphaAt(320, styleAxisBaseline) == 0);

    camera.state.styleSaturation = 0;
    camera.state.styleSharpness = -3;
    const char *neutralAxes = gfx.hasFonts() ? "대비+2 채도+0 선명-3" : "Ctr+2 Sat+0 Shp-3";
    const char *withoutSaturation = gfx.hasFonts() ? "대비+2 선명-3" : "Ctr+2 Shp-3";
    const int styles[] = { 6, 14, 13, -1, 1 };
    for (int style : styles) {
        camera.state.styleRaw = style;
        assert(app.model().refresh());
        screen->draw(canvas, app);
        const char *expected = style == 1 ? neutralAxes : withoutSaturation;
        checkDetail(expected, PANEL_W - 26 - gfx.textWidth(GF_UI_19, expected), styleAxisBaseline);
    }
    camera.state.styleSaturation = -1;
    camera.state.styleContrast = 4;
    camera.state.styleSharpness = CameraState::STYLE_AXIS_UNAVAILABLE;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    const char *saturationOnly = gfx.hasFonts() ? "채도-1" : "Sat-1";
    checkDetail(saturationOnly, PANEL_W - 26 - gfx.textWidth(GF_UI_19, saturationOnly), styleAxisBaseline);
    camera.state.styleSaturation = -4;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    assert(!std::memcmp(canvas.pixels(), withoutAxes.pixels(), PANEL_W * PANEL_H * 4));
    camera.state.styleContrast = camera.state.styleSaturation =
        camera.state.styleSharpness = CameraState::STYLE_AXIS_UNAVAILABLE;

    camera.state.smile.sensitivity = 1;
    app.model().refreshAfFrames();
    screen->draw(canvas, app);
    assert(alphaAt(18, 157) == 0);
    assert(alphaAt(66, 157) >= 235);
    camera.state.smile.sensitivity = -1;
    app.model().refreshAfFrames();

    camera.state.whiteBalanceAB = camera.state.whiteBalanceGM = 0;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    const int wbCentered = PANEL_W - 26 - gfx.textWidth(GF_UI_19, "4000K");
    checkDetail("4000K", wbCentered, wbBaseline);
    camera.state.has[SET_EXPOSURE_MODE] = true;
    camera.state.v[SET_EXPOSURE_MODE] = 16;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    checkLabel(canvas, gfx, GF_OSD_21, 51, 399, "P*", rgb(255,255,255), false);
    camera.state.dialGuide = true;
    const int modes[] = {16,18,17,19};
    const char *labels[] = {"P*", "Av", "Tv", "Tv"};
    for (unsigned i = 0; i < 4; ++i) {
        camera.state.v[SET_EXPOSURE_MODE] = modes[i];
        assert(app.model().refresh());
        screen->draw(canvas, app);
        checkLabel(canvas, gfx, GF_OSD_21, 51, 399, labels[i], rgb(255,255,255), true);
    }
    screen->onAction(ACT_NAV_DOWN, 1, app);
    screen->draw(canvas, app);
    checkLabel(canvas, gfx, GF_OSD_21, 51, 399, "Av", rgb(255,255,255), true);
    delete screen;

    camera.state.monitorDisplayMask = (1u << DISP_COUNT) - 1;
    assert(app.model().refresh());
    screen = createShootingScreen();
    for (int i = 0; i < DISP_COUNT; ++i) {
        screen->draw(canvas, app);
        assert((alphaAt(18, 157) >= 235) == (i == DISP_ALL_INFO));
        screen->onAction(ACT_DELETE, 1, app);
    }
    screen->draw(canvas, app);
    assert(alphaAt(18, 157) == 0);
    camera.optionsReadable = false;
    screen->onAction(ACT_DELETE, 1, app);
    screen->draw(canvas, app);
    assert(alphaAt(18, 157) == 0);
    assert(alphaAt(PANEL_W - 17, 157) == 235);  // measured WB keeps the right panel visible
    assert(alphaAt(PANEL_W - 17, 220) == 0);   // the single row does not leave an empty block
    camera.state.whiteBalanceKelvin = 0;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    assert(alphaAt(PANEL_W - 17, 157) == 0);
    camera.optionsReadable = true;
    delete screen;

    camera.state = CameraState();
    camera.state.shotsRemaining = 0;
    assert(app.model().refresh());
    screen = createShootingScreen();
    const Color white = rgb(255, 255, 255);
    const int right = PANEL_W - 17;
    const int shotX = right - gfx.textWidth(GF_OSD_24, "0");

    clock.ms = 1250;
    screen->draw(canvas, app);
    checkLabel(canvas, gfx, GF_OSD_24, shotX, 48, "0", rgb(221, 102, 0), true);
    clock.ms = 1875;
    screen->draw(canvas, app);
    checkLabel(canvas, gfx, GF_OSD_24, shotX, 48, "0", rgb(221, 102, 0), false);

    camera.state.shotsRemaining = 1;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    checkLabel(canvas, gfx, GF_OSD_24, right - gfx.textWidth(GF_OSD_24, "1"), 48, "1", white, true);

    camera.state.movieState = MOVIE_STANDBY;
    camera.state.movieRemainSec = 60;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    checkLabel(canvas, gfx, GF_OSD_24, right - gfx.textWidth(GF_OSD_24, "1 min"), 48, "1 min", white, true);

    const char *lastMinute = "0 min";
    const Color amber = rgb(221, 102, 0);
    const int movieX = right - gfx.textWidth(GF_OSD_24, lastMinute);
    const char *elapsed = "REC 0:12";
    const Color recRed = rgb(255, 48, 48);
    const int elapsedX = movieX - 20 - gfx.textWidth(GF_OSD_24, elapsed);
    const long blinkBoundary[] = {624, 625, 1249, 1250};
    const MovieState states[] = {MOVIE_STANDBY, MOVIE_STARTING, MOVIE_REC};
    for (MovieState state : states) {
        camera.state.movieState = state;
        camera.state.movieSec = 12;
        camera.state.movieRemainSec = state == MOVIE_REC ? 0 : 59;
        assert(app.model().refresh());
        for (long t : blinkBoundary) {
            clock.ms = t;
            screen->draw(canvas, app);
            const bool recording = state == MOVIE_REC;
            checkLabel(canvas, gfx, GF_OSD_24, movieX, 48, lastMinute,
                       recording ? amber : white, !recording || t / 625 % 2 == 0);
            if (recording)
                checkLabel(canvas, gfx, GF_OSD_24, elapsedX, 48, elapsed, recRed, true);
        }
    }
    clock.ms = 1875;
    const struct { int seconds; const char *label; } capacities[] = {
        {61, "1 min"}, {2255, "37 min"}, {3599, "59 min"},
        {3600, "1 h 00 min"}, {3661, "1 h 01 min"},
    };
    for (const auto &capacity : capacities) {
        camera.state.movieRemainSec = capacity.seconds;
        assert(app.model().refresh());
        screen->draw(canvas, app);
        const int x = right - gfx.textWidth(GF_OSD_24, capacity.label);
        checkLabel(canvas, gfx, GF_OSD_24, x, 48, capacity.label, white, true);
        checkLabel(canvas, gfx, GF_OSD_24, x - 20 - gfx.textWidth(GF_OSD_24, elapsed), 48, elapsed, recRed, true);
    }

    camera.state = CameraState();
    camera.state.monitorGrid = GRID_DIAGONAL_SQUARE;
    camera.state.aspectRaw = 1;  // 16:9, full panel width
    assert(app.model().refresh());
    screen->draw(canvas, app);
    checkGridColumns(canvas, {160, 320, 480});
    checkBlackGridDiagonal(canvas, 133);
    checkBlackGridDiagonal(canvas, 506);
    camera.state.aspectRaw = 0;  // 3:2, centered 540-pixel picture
    assert(app.model().refresh());
    screen->draw(canvas, app);
    checkGridColumns(canvas, {185, 320, 455});
    checkBlackGridDiagonal(canvas, 162);
    checkBlackGridDiagonal(canvas, 477);
    camera.state.monitorGrid = GRID_SQUARE;
    camera.state.aspectRaw = 1;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    checkGridColumns(canvas, {106, 213, 320, 426, 533});
    delete screen;

    camera.state = CameraState();
    camera.state.monitorDisplayMask = (1u << DISP_COUNT) - 1;
    screen = createShootingScreen();
    camera.state.hotWarning = camera.state.imageDatabaseError = true;
    const u8 temperatureColor[] = {255, 196, 0, 255};
    for (int mode = 0; mode < DISP_COUNT; ++mode) {
        assert(app.model().refresh());
        for (long t : blinkBoundary) {
            clock.ms = t;
            screen->draw(canvas, app);
            const bool visible = t / 625 % 2 == 0;
            const u8 *temperature = canvas.pixels() + (27 * PANEL_W + 252) * 4;
            if (visible) assert(!std::memcmp(temperature, temperatureColor, sizeof temperatureColor));
            else assert(temperature[3] == 0);
            checkLabel(canvas, gfx, GF_OSD_16, dbX, 144, "IMAGE DB", rgb(255, 196, 0), visible);
        }
        screen->onAction(ACT_DELETE, 1, app);
    }
    camera.state.hotWarning = camera.state.imageDatabaseError = false;

    // SteadyShot error: steady (no blink) in every DISP mode.
    camera.state.steadyShotError = true;
    const u8 steadyColor[] = {255, 196, 0, 255};
    for (int mode = 0; mode < DISP_COUNT; ++mode) {
        assert(app.model().refresh());
        for (long t : blinkBoundary) {
            clock.ms = t;
            screen->draw(canvas, app);
            assert(!std::memcmp(canvas.pixels() + (27 * PANEL_W + 322) * 4, steadyColor, sizeof steadyColor));
        }
        screen->onAction(ACT_DELETE, 1, app);
    }
    camera.state.steadyShotError = false;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    assert(canvas.pixels()[(27 * PANEL_W + 322) * 4 + 3] == 0);
    auto checkCardAlert = [&](const char *label, int baseline, Color color, bool visible) {
        Canvas expected;
        expected.clear(rgba(0, 0, 0, 0));
        const int width = gfx.textWidth(GF_OSD_21, label);
        const int x = PANEL_W - 25 - width;
        expected.rectOutline(x - 6, baseline - 21, width + 12, 28, color);
        gfx.text(expected, GF_OSD_21, x, baseline, label, color);
        for (int offset = 0; offset < PANEL_W * PANEL_H * 4; offset += 4) {
            if (expected.pixels()[offset + 3] == 0) continue;
            if (visible) assert(!std::memcmp(canvas.pixels() + offset, expected.pixels() + offset, 4));
            else assert(canvas.pixels()[offset + 3] == 0);
        }
    };
    const Color guardAmber = rgb(255, 196, 0);
    for (int mode = 0; mode < DISP_COUNT; ++mode) {
        camera.state.cardSession = CARD_UP;
        camera.state.mechanicalOffRefused = false;
        assert(app.model().refresh());
        screen->draw(canvas, app);
        checkCardAlert("CARD AWAY", 91, guardAmber, false);
        checkCardAlert("POWER OFF BLOCKED", 123, recRed, false);

        camera.state.cardSession = CARD_AWAY;
        assert(app.model().refresh());
        screen->draw(canvas, app);
        checkCardAlert("CARD AWAY", 91, guardAmber, true);
        checkCardAlert("POWER OFF BLOCKED", 123, recRed, false);

        camera.state.cardSession = CARD_DETACHED;
        camera.state.mechanicalOffRefused = true;
        assert(app.model().refresh());
        screen->draw(canvas, app);
        checkCardAlert("CARD DETACHED", 91, recRed, true);
        checkCardAlert("POWER OFF BLOCKED", 123, recRed, true);
        screen->onAction(ACT_DELETE, 1, app);
    }
    camera.state.sweepPermille = 500;
    assert(app.model().refresh());
    screen->draw(canvas, app);
    checkCardAlert("CARD DETACHED", 91, recRed, true);
    checkCardAlert("POWER OFF BLOCKED", 123, recRed, true);
    delete screen;
}
