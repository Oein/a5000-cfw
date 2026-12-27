/* Build from uicore with make TARGET=host, then compile and run:
 *   c++ -std=c++11 -fno-rtti -fno-exceptions -Iinclude \
 *       ../test/host/left_picker_test.cpp build/host/libuicore.a -o /tmp/left_picker_test
 *   /tmp/left_picker_test [assets-directory] [preview-directory]
 */
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/keymap_shoot.h"
#include "uicore/left_rail.h"
#include "uicore/screen.h"
#include "../../uicore/src/ui/screens/wifi.h"
#include "../../uicore/src/ui/screens/menu_picker_labels.h"
#include "uicore/menu_gen.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

using namespace uicore;

namespace {

const Rect kLiveView = {480, 142, 160, 240};
enum {
    RAW_CONFIRM = 1000, RAW_BACK, RAW_RIGHT, RAW_FN, RAW_UP, RAW_UP_ALTERNATE,
    RAW_DOWN, RAW_LEFT, RAW_MENU, RAW_C1,
};
const Binding kRawPickerKeys[] = {
    {RAW_CONFIRM, CTX_GLOBAL, ACT_CONFIRM},
    {RAW_BACK, CTX_GLOBAL, ACT_BACK},
    {RAW_RIGHT, CTX_GLOBAL, ACT_NAV_RIGHT},
    {RAW_FN, CTX_GLOBAL, ACT_FN},
    {RAW_UP, CTX_GLOBAL, ACT_NAV_UP},
    {RAW_UP_ALTERNATE, CTX_GLOBAL, ACT_NAV_UP},
    {RAW_DOWN, CTX_GLOBAL, ACT_NAV_DOWN},
    {RAW_LEFT, CTX_GLOBAL, ACT_NAV_LEFT},
    {RAW_C1, CTX_GLOBAL, ACT_CUSTOM_1},
    {RAW_MENU, CTX_GLOBAL, ACT_MENU},
};

struct Frame {
    std::vector<u8> rgb;

    const u8 *pixel(int x, int y) const { return &rgb[3 * (y * PANEL_W + x)]; }

    bool save(const std::string &path) const {
        FILE *file = std::fopen(path.c_str(), "wb");
        if (!file) return false;
        std::fprintf(file, "P6\n%d %d\n255\n", PANEL_W, PANEL_H);
        const bool written = std::fwrite(rgb.data(), 1, rgb.size(), file) == rgb.size();
        return std::fclose(file) == 0 && written;
    }
};

void require(bool condition, const std::string &message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL %s\n", message.c_str());
        std::exit(1);
    }
}

class CaptureDisplay : public Display {
public:
    Frame last;

    bool init() override { return true; }
    void shutdown() override {}
    const char *name() const override { return "host frame capture"; }

    void present(const Canvas &canvas, const Rect &dirty) override {
        require(dirty.x == 0 && dirty.y == 0 && dirty.w == PANEL_W &&
                dirty.h == PANEL_H, "panel presents all screen coordinates");
        last.rgb.resize(PANEL_W * PANEL_H * 3);
        for (int y = 0; y < PANEL_H; ++y) {
            for (int x = 0; x < PANEL_W; ++x) {
                const int pixel = y * PANEL_W + x;
                const u8 *overlay = canvas.pixels() + pixel * 4;
                u8 *scene = last.rgb.data() + pixel * 3;
                // Compose the real premultiplied RGBA OSD over a visible synthetic live view.
                const u8 backdrop[] = {u8(24 + 12 * (x / 80 % 2)),
                                       u8(105 + 20 * (y / 60 % 2)),
                                       u8(150 + 18 * ((x / 80 + y / 60) % 2))};
                for (int channel = 0; channel < 3; ++channel) {
                    const int value = overlay[channel] + backdrop[channel] * (255 - overlay[3]) / 255;
                    scene[channel] = u8(std::min(value, 255));
                }
            }
        }
    }
};

class ZoomRouteProbe : public Input {
public:
    bool routesZoomThroughCfw = false;

    bool init() override { return true; }
    void shutdown() override {}
    int poll(InputEvent *, int, int) override { return 0; }
    void setZoomKeys(bool ours, bool, bool) override { routesZoomThroughCfw = ours; }
};

class TestClock : public Clock {
public:
    long time = 1000;
    long nowMs() override { return time; }
};

struct Camera : CameraControl {
    CameraState state;
    int lastItem = -1;
    int lastOption = -1;
    int calls = 0;
    int handoffs = 0;
    int rejectedItem = -1;
    int availability[MENU_ITEMS] = {};
    int options[MENU_ITEMS] = {};
    int optionAvailability[MENU_ITEMS][64] = {};
    int generation = 0;
    int watchedItem = -1;
    int watchedCurrentReads = 0, watchedGroupReads = 0;
    int watchedOptionReads[64] = {};
    int lastAction = -1;
    bool stockOpen = false;
    int systemResult = SA_NOT_AVAILABLE;
    TestClock *applyClock = nullptr;
    int delayedItem = -1, delayedResult = APPLY_OK;
    long revealDelay = -1, issuedAt = -1;
    int revealOption = -1;
    int displayFallbackItem = -1;
    int confirmationReads = 0;
    std::vector<long> readsAfterIssue;
    std::string lastGroup;

    Camera() {
        state.valid = true;
        state.shutterNum = 30;
        state.shutterDen = 1;
        setState(SET_EXPOSURE_MODE, 16);
        setState(SET_DRIVE, 0);
        setState(SET_SELF_TIMER, 0);
        setState(SET_FOCUS_MODE, 6);
    }

    void setState(int key, int value) {
        state.has[key] = true;
        state.v[key] = value;
    }

    bool connect() override { return true; }
    void disconnect() override {}
    bool connected() const override { return true; }
    bool dryrun() const override { return false; }
    int readInfo(int *, int *, int) override { return 0; }
    bool readState(CameraState *out) override { *out = state; return true; }
    int readSettingOption(int item) override {
        const int option = readOption(item);
        return item == displayFallbackItem && option < 0 ? 0 : option;
    }
    int readSettingOptionForConfirmation(int item) override {
        ++confirmationReads;
        return readOption(item);
    }
    int readOption(int item) {
        if (item == watchedItem) ++watchedCurrentReads;
        if (item == delayedItem && issuedAt >= 0) {
            const long elapsed = applyClock->time - issuedAt;
            readsAfterIssue.push_back(elapsed);
            if (revealDelay >= 0 && elapsed >= revealDelay)
                options[item] = revealOption >= 0 ? revealOption : lastOption;
        }
        return options[item];
    }
    int menuPrepGen() override { return generation; }

    int itemAvail(int item, int option) override {
        if (option < 0) {
            if (item == watchedItem) ++watchedGroupReads;
            return availability[item];
        }
        require(option < 64, "mock option range");
        if (item == watchedItem) ++watchedOptionReads[option];
        return optionAvailability[item][option];
    }

    int applySetting(int item, int option) override {
        ++calls;
        lastItem = item;
        lastOption = option;
        if (item == delayedItem) {
            issuedAt = applyClock->time;
            return delayedResult;
        }
        if (item == rejectedItem) return APPLY_REJECTED;
        options[item] = option;
        return APPLY_OK;
    }

    bool setSetting(int key, int value) override {
        ++calls;
        setState(key, value);
        return true;
    }

    int systemAction(int kind, const char *argument) override {
        // This fixture exercises the local enum fallback without these native screens.
        if (kind == SYS_STOCK_ITEM && argument &&
            (!std::strcmp(argument, "29") || !std::strcmp(argument, "32"))) return SA_UNSUPPORTED;
        ++handoffs;
        lastAction = kind;
        lastGroup = argument ? argument : "";
        stockOpen = systemResult == SA_DONE;
        return systemResult;
    }

    bool stockScreenOpen() override { return stockOpen; }
};

class Fixture {
public:
    Camera camera;
    TestClock clock;
    CaptureDisplay display;
    App app;
    const char *path;
    const bool baked;

    Fixture(const char *assets, const char *preview, Wifi *wifi = nullptr, Input *input = nullptr,
            ShootKeymapStore *keymapStore = nullptr)
        : path(preview), baked(assets != nullptr) {
        Platform platform = {};
        platform.camera = &camera;
        platform.clock = &clock;
        platform.display = &display;
        platform.wifi = wifi;
        platform.keymapStore = keymapStore;
        platform.input = input;
        platform.bindings = kRawPickerKeys;
        platform.bindingCount = sizeof kRawPickerKeys / sizeof kRawPickerKeys[0];
        Options options = {};
        options.frameMs = 66;
        options.assetsDir = assets;
        require(app.init(options, platform) && app.model().refresh(), "initialize host App");
        require(app.gfx().hasFonts() == baked && app.gfx().hasIcons() == baked, "load requested rendering assets");
    }

    void tap(Action action, int n = 1) {
        for (int i = 0; i < n; ++i) {
            app.injectAction(action, 1);
            app.injectAction(action, 0);
        }
    }

    Frame capture(const std::string &name) const {
        if (path && !name.empty()) {
            const std::string file = std::string(path) + "/" + (baked ? "baked-" : "fallback-") + name + ".ppm";
            require(display.last.save(file), "capture " + file);
        }
        return display.last;
    }

    Frame frame(const std::string &name = {}) {
        // Capture the complete active screen through the App render/present path.
        require(app.remotePanel(ACT_NONE, "/dev/null", true), "present host frame");
        return capture(name);
    }

    void fn(int slot) {
        tap(ACT_FN);
        if (slot >= 6) tap(ACT_NAV_DOWN);
        tap(ACT_NAV_RIGHT, slot % 6);
    }

    void menu(int item) {
        tap(ACT_MENU);
        for (int category = 0; category < MENU_CATS; ++category) {
            for (int index = 0; index < kMenuCats[category].nGroups; ++index) {
                const MenuGroup &group = kMenuGroups[kMenuCats[category].firstGroup + index];
                if (item < group.first || item >= group.first + group.count) continue;
                tap(ACT_NAV_DOWN, category);
                tap(ACT_NAV_RIGHT);
                tap(ACT_NAV_DOWN, index);
                tap(ACT_NAV_RIGHT);
                tap(ACT_NAV_DOWN, item - group.first);
                return;
            }
        }
        require(false, "menu item exists in the cascade");
    }
};

int changed(const Frame &a, const Frame &b, Rect region) {
    int count = 0;
    for (int y = region.y; y < region.y + region.h; ++y)
        for (int x = region.x; x < region.x + region.w; ++x)
            count += std::memcmp(a.pixel(x, y), b.pixel(x, y), 3) != 0;
    return count;
}

bool amber(const u8 *p) {
    return p[0] > 150 && p[0] > p[1] + 55 && p[1] > p[2] + 24;
}

Rect highlight(const Frame &after, const Frame &before, Rect region) {
    int minX = PANEL_W, minY = PANEL_H, maxX = -1, maxY = -1;
    for (int y = region.y; y < region.y + region.h; ++y) {
        int run = 0;
        for (int x = region.x; x < region.x + region.w; ++x) {
            const u8 *p = after.pixel(x, y);
            const bool match = amber(p) && std::memcmp(p, before.pixel(x, y), 3) != 0;
            run = match ? run + 1 : 0;
            // Focus is a solid accent stroke. Exclude orange letters and icons.
            if (run >= 25) {
                minX = std::min(minX, x - run + 1);
                minY = std::min(minY, y);
                maxX = std::max(maxX, x);
                maxY = std::max(maxY, y);
            }
        }
    }
    if (maxX < 0) return Rect{0, 0, 0, 0};
    return Rect{minX, minY, maxX - minX + 1, maxY - minY + 1};
}

Rect leftPicker(const Frame &base, const Frame &picker, const std::string &name,
                bool live, bool doubleColumn = false) {
    const Rect body = {0, 55, PANEL_W, 367};
    const int focusLimit = doubleColumn ? 452 : 288;
    const Rect active = highlight(picker, base, body);
    require(active.w >= 25 && active.x < focusLimit && active.x + active.w <= focusLimit,
            name + " has its visible selection in a left rail");
    const Rect leftEdge = {0, body.y, 80, body.h};
    require(changed(base, picker, leftEdge) > 3000, name + " covers the left edge rather than floating at center");
    if (live)
        require(changed(base, picker, kLiveView) == 0, name + " leaves live view unchanged at center-right");
    return active;
}

bool hasLabelInk(const Frame &frame, Rect row) {
    int bright = 0;
    for (int y = row.y + 4; y < row.y + row.h - 4; ++y) {
        for (int x = row.x + 6; x < row.x + row.w - 20; ++x) {
            const u8 *p = frame.pixel(x, y);
            bright += p[0] > 170 && p[1] > 170 && p[2] > 170;
        }
    }
    return bright > 10;
}

void expectCancel(Fixture &f, const Frame &before, const std::string &label, int changes = 0) {
    const Frame after = f.frame();
    require(before.rgb == after.rgb, label + " restores the underlying frame");
    require(f.camera.calls == changes && f.camera.handoffs == 0, label + " leaves camera controls alone");
}

struct FnRoute {
    const char *key;
    int slot;
};

const FnRoute kOneRailFn[] = {
    {"flash-mode", 2}, {"flash-comp", 3}, {"focus-mode", 4}, {"focus-area", 5},
    {"exposure-comp", 6}, {"iso", 7}, {"metering", 8}, {"white-balance", 9},
    {"dro-hdr", 10},
};

void fnGrid(const char *assets, const char *path) {
    Fixture f(assets, path);
    const Frame live = f.frame();
    f.tap(ACT_NAV_UP);
    Rect cells[12];
    for (int slot = 0; slot < 12; ++slot) {
        const Frame grid = f.frame(slot == 0 ? "fn-grid" : "");
        const Rect area = {0, 315, PANEL_W, 125};
        cells[slot] = highlight(grid, live, area);
        require(cells[slot].w > 45 && cells[slot].w < 120, "Fn shows a dedicated focus rectangle for each cell");
        if (slot % 6 != 0)
            require(cells[slot].x > cells[slot - 1].x && cells[slot].y == cells[slot - 1].y,
                    "Fn row contains six columns");
        if (slot >= 6)
            require(cells[slot].x == cells[slot - 6].x && cells[slot].y > cells[slot - 6].y,
                    "Fn second row keeps the same six columns");
        f.tap(ACT_NAV_RIGHT);
    }
    require(f.camera.handoffs == 0, "opening and navigating Fn makes no native calls");
    f.tap(ACT_MENU);
    expectCancel(f, live, "Fn grid Menu");
}

void fnPickers(const char *assets, const char *path) {
    for (const FnRoute &route : kOneRailFn) {
        Fixture f(assets, path);
        const Frame live = f.frame();
        f.fn(route.slot);
        const Frame grid = f.frame(std::string("fn-grid-") + route.key);
        require(live.rgb != grid.rgb && f.camera.handoffs == 0, "Fn grid opens with no camera handoff");
        f.tap(ACT_CONFIRM);
        const Frame first = f.frame(std::string("fn-") + route.key + "-first");
        const Rect firstFocus = leftPicker(live, first, route.key, true);
        f.tap(ACT_DIAL_MAIN_CW);
        const Frame next = f.frame(std::string("fn-") + route.key + "-next");
        const Rect nextFocus = leftPicker(live, next, route.key, true);
        require(nextFocus.x == firstFocus.x && first.rgb != next.rgb, std::string(route.key) + " moves vertically");
        require(f.camera.calls == 0 && f.camera.handoffs == 0, std::string(route.key) + " selection is staged");
        f.tap(ACT_BACK);
        expectCancel(f, grid, std::string(route.key) + " Back");
        f.tap(ACT_MENU);
        expectCancel(f, live, std::string(route.key) + " closes Fn");
    }
}

void directPickers(const char *assets, const char *path) {
    for (Action entry : {ACT_NAV_DOWN, ACT_NAV_RIGHT}) {
        Fixture f(assets, path);
        const char *key = entry == ACT_NAV_DOWN ? "exposure-comp" : "iso";
        const int item = menuItemIndex(key);
        const int last = kMenuItems[item].nOpts - 1;
        const Frame live = f.frame();
        f.tap(entry);
        const Frame first = f.frame(std::string("direct-") + key + "-first");
        leftPicker(live, first, key, true);
        f.tap(ACT_DIAL_MAIN_CW, last / 2);
        const Frame middle = f.frame(std::string("direct-") + key + "-middle");
        leftPicker(live, middle, key, true);
        f.tap(ACT_DIAL_MAIN_CW, last - last / 2);
        const Frame end = f.frame(std::string("direct-") + key + "-last");
        leftPicker(live, end, key, true);
        require(first.rgb != middle.rgb && first.rgb != end.rgb && middle.rgb != end.rgb,
                std::string(key) + " draws the first, middle, and last windows");
        f.tap(ACT_CONFIRM);
        require(f.frame().rgb == live.rgb && f.camera.calls == 1 &&
                f.camera.lastItem == item && f.camera.lastOption == last,
                std::string(key) + " confirms the last option and closes");
        f.tap(entry);
        f.tap(ACT_SHUTTER_HALF);
        expectCancel(f, live, std::string(key) + " half-shutter", 1);
    }
}



int optionForRaw(const char *key, int raw) {
    const MenuItem &item = kMenuItems[menuItemIndex(key)];
    for (int i = 0; i < item.nOpts; ++i)
        if (item.opts[i].eng == raw) return i;
    require(false, std::string(key) + " contains expected raw option");
    return -1;
}

void shootingDisabled(const char *assets, const char *path) {
    Fixture f(assets, path);
    const int iso = menuItemIndex("iso");
    const Frame live = f.frame();
    f.camera.availability[iso] = AV_GREYED;
    f.tap(ACT_NAV_RIGHT);
    const Frame refusal = f.frame("direct-iso-unavailable");
    require(changed(live, refusal, Rect{0, 0, 288, PANEL_H}) > 3000 &&
            changed(live, refusal, kLiveView) == 0, "unavailable ISO remains left-docked");
    f.tap(ACT_DIAL_MAIN_CW);
    f.tap(ACT_CONFIRM);
    require(f.frame().rgb == refusal.rgb && f.camera.calls == 0 && f.camera.handoffs == 0,
            "unavailable item blocks navigation and apply");
    f.tap(ACT_BACK);
    expectCancel(f, live, "unavailable ISO Back");

    const int focus = menuItemIndex("focus-area");
    f.camera.optionAvailability[focus][1] = AV_GREYED;
    f.camera.optionAvailability[focus][2] = AV_HIDDEN;
    f.fn(5);
    const Frame grid = f.frame();
    f.tap(ACT_CONFIRM);
    f.tap(ACT_NAV_DOWN);
    const Frame grey = f.frame("fn-focus-area-greyed");
    f.tap(ACT_CONFIRM);
    require(f.camera.calls == 0 && f.camera.handoffs == 0, "greyed focused area is inert");
    require(changed(live, grey, kLiveView) == 0, "greyed focus rail leaves the live view visible");
    f.tap(ACT_NAV_UP);
    f.tap(ACT_CONFIRM);
    require(f.camera.calls == 1 && f.camera.lastItem == focus && f.camera.lastOption == 0 &&
            f.frame().rgb == grid.rgb, "supported focus area confirms locally and returns to Fn");
    f.tap(ACT_CONFIRM);
    for (int step = 0; step < 2; ++step) f.tap(ACT_NAV_DOWN);
    f.camera.systemResult = SA_DONE;
    f.tap(ACT_CONFIRM);
    require(f.camera.lastAction == SYS_STOCK_ITEM && f.camera.lastGroup == "187" &&
            f.camera.handoffs == 1 && f.camera.calls == 1,
            "flexible spot exposes native placement without applying a scalar");
}

void styleHandoff(const char *assets, const char *path) {
    Fixture f(assets, path);
    const Frame live = f.frame();
    f.fn(11);
    const Frame grid = f.frame("fn-style");
    require(f.camera.handoffs == 0, "Fn highlights Style without opening stock");
    f.camera.systemResult = SA_DONE;
    f.tap(ACT_CONFIRM);
    require(f.camera.stockOpen && f.camera.handoffs == 1 && f.camera.lastAction == SYS_STOCK_ITEM &&
            f.camera.lastGroup == "25", "Style confirms directly into the working native editor");
    f.camera.stockOpen = false;
    ++f.camera.generation;
    require(f.frame().rgb == grid.rgb, "native Style cancel restores the selected Fn cell");
    f.tap(ACT_CONFIRM);
    require(f.camera.stockOpen && f.camera.handoffs == 2, "Style is still selected after native cancel");
    f.camera.stockOpen = false;
    f.tap(ACT_RETURN_TO_SHOOTING);
    require(f.frame().rgb == live.rgb, "native Style confirmation returns to shooting");
}

void nativeChoiceAvailability(const char *assets, const char *path) {
    const int focus = menuItemIndex("focus-area");
    const int spot = optionForRaw("focus-area", 3);
    struct SpotCase {
        int availability[3];
        bool hidden, native;
        const char *name;
    };
    const SpotCase cases[] = {
        {{AV_HIDDEN, AV_HIDDEN, AV_HIDDEN}, true, false, "hidden"},
        {{AV_GREYED, AV_HIDDEN, AV_GREYED}, false, false, "greyed"},
        {{AV_HIDDEN, AV_UNKNOWN, AV_GREYED}, false, true, "native"},
    };
    for (const SpotCase &test : cases) {
        Fixture f(assets, path);
        for (int i = 0; i < 3; ++i)
            f.camera.optionAvailability[focus][spot + i] = test.availability[i];
        f.camera.systemResult = SA_DONE;
        const Frame live = f.frame();
        f.fn(5);
        f.tap(ACT_CONFIRM);
        f.tap(ACT_NAV_UP);
        const Frame picker = f.frame(std::string("fn-focus-flexible-") + test.name);
        require(changed(live, picker, kLiveView) == 0, "Flexible Spot availability preserves the preview");
        f.tap(ACT_CONFIRM);
        if (test.hidden) {
            // The collapsed Flexible Spot row disappears. Up wraps to Center.
            require(f.camera.handoffs == 0 && f.camera.calls == 1 &&
                    f.camera.lastOption == optionForRaw("focus-area", 1),
                    "fully hidden Flexible Spot does not appear or take focus");
        } else if (test.native) {
            require(f.camera.handoffs == 1 && f.camera.stockOpen &&
                    f.camera.lastGroup == "187" && f.camera.calls == 0,
                    "unknown Flexible Spot availability can enter native placement without a scalar write");
        } else {
            require(f.camera.handoffs == 0 && f.camera.calls == 0,
                    "known-grey Flexible Spot refuses both local apply and native handoff");
        }
    }

    const int wb = menuItemIndex("white-balance");
    for (int raw : {11, 13}) {
        Fixture f(assets, path);
        const int option = optionForRaw("white-balance", raw);
        f.camera.options[wb] = option;
        f.camera.optionAvailability[wb][option] = AV_GREYED;
        f.camera.systemResult = SA_DONE;
        f.fn(9);
        f.tap(ACT_CONFIRM);
        f.tap(ACT_CONFIRM);
        require(f.camera.handoffs == 0 && f.camera.calls == 0,
                "known-grey White Balance detail does not hand off to stock");
        f.tap(ACT_NAV_DOWN, kMenuItems[wb].nOpts - option);
        f.tap(ACT_CONFIRM);
        require(f.camera.handoffs == 1 && f.camera.lastGroup == "23" && f.camera.calls == 0,
                "the explicit White Balance details row remains available");
    }

}

void pickerSnapshot(const char *assets) {
    Fixture f(assets, nullptr);
    const int iso = menuItemIndex("iso");
    f.camera.watchedItem = iso;
    const auto sameReadCount = [&](int count) {
        require(f.camera.watchedCurrentReads == count && f.camera.watchedGroupReads == count,
                "picker reads current value and group once per snapshot");
        for (int option = 0; option < kMenuItems[iso].nOpts; ++option)
            require(f.camera.watchedOptionReads[option] == count,
                    "picker reuses every option availability within a snapshot");
    };

    f.tap(ACT_NAV_RIGHT);
    f.frame();
    sameReadCount(1);
    f.frame();
    f.tap(ACT_NAV_DOWN);
    const Frame available = f.frame();
    sameReadCount(1);
    ++f.camera.generation;
    f.frame();
    sameReadCount(2);
    require(f.app.model().refresh(), "camera snapshot changes its revision");
    f.frame();
    sameReadCount(3);

    f.camera.optionAvailability[iso][1] = AV_GREYED;
    f.tap(ACT_CONFIRM);
    require(f.camera.calls == 0 && f.camera.watchedGroupReads == 4 &&
            f.camera.watchedCurrentReads == 3 && f.camera.watchedOptionReads[1] == 4,
            "Confirm rechecks the exact selected option and group before applying");
    require(f.frame().rgb != available.rgb, "picker repaints an option greyed after its last frame");
}

void requireText(const Fixture &f, const Frame &frame, int x, int baseline, int width,
                 const char *label, Color background, Color ink, int font = GF_UI_19) {
    const Gfx &gfx = f.app.gfx();
    const int textWidth = gfx.textWidth(font, label);
    require(textWidth <= width, std::string(label) + " fits its region");
    Canvas reference;
    reference.clear(background);
    gfx.text(reference, font, x, baseline, label, ink, false);
    const u8 plain[] = {background.r, background.g, background.b};
    int glyphPixels = 0;
    bool matches = true;
    for (int y = baseline - gfx.fontAscent(font) - 2; y <= baseline + 4; ++y) {
        for (int col = x; col < x + textWidth; ++col) {
            const u8 *pixel = reference.pixels() + (y * PANEL_W + col) * 4;
            if (!std::memcmp(pixel, plain, 3)) continue;
            ++glyphPixels;
            matches &= !std::memcmp(pixel, frame.pixel(col, y), 3);
        }
    }
    require(glyphPixels > 0 && matches, std::string(label) + " renders in full");
}

void requireDriveFooter(const Fixture &f, const Frame &frame, int width) {
    requireText(f, frame, 22, 444, width,
                f.baked ? "◀▶ 열   ▲▼ 선택   OK 확인   MENU 뒤로"
                        : "L/R Column  Up/Down  OK Select  MENU Back",
                rgb(19, 25, 31), rgb(245, 247, 249));
}

void directDrive(const char *assets, const char *path) {
    const int drive = menuItemIndex("drive");
    const int shortTimer = optionForRaw("drive", 6);
    const int longTimer = optionForRaw("drive", 5);
    Fixture f(assets, path);
    const Frame live = f.frame();
    f.tap(ACT_NAV_LEFT);
    const Frame first = f.frame("direct-drive-first");
    leftPicker(live, first, "direct Drive family", true, true);
    f.tap(ACT_MENU);
    expectCancel(f, live, "direct Drive Menu");
    f.tap(ACT_NAV_LEFT);
    f.tap(ACT_SHUTTER_HALF);
    expectCancel(f, live, "direct Drive half-shutter");
    f.tap(ACT_NAV_LEFT);
    f.tap(ACT_RETURN_TO_SHOOTING);
    expectCancel(f, live, "direct Drive return-to-shooting");

    f.camera.options[drive] = shortTimer;
    f.camera.optionAvailability[drive][shortTimer] = AV_GREYED;
    f.tap(ACT_NAV_LEFT);
    const Frame grey = f.frame("direct-drive-current-timer-grey");
    leftPicker(live, grey, "direct Drive starts on the live timer family", true, true);
    f.tap(ACT_NAV_RIGHT);
    f.tap(ACT_CONFIRM);
    require(f.camera.calls == 0 && f.camera.handoffs == 0, "grey current timer cannot be confirmed");
    f.tap(ACT_NAV_DOWN);
    f.tap(ACT_CONFIRM);
    require(f.camera.calls == 1 && f.camera.lastItem == drive && f.camera.lastOption == longTimer &&
            f.app.model().readOption(drive) == longTimer && f.camera.handoffs == 0,
            "direct Drive applies the enabled timer with one confirmation");
    expectCancel(f, live, "direct timer confirm returns to shooting", 1);

    f.camera.availability[drive] = AV_UNKNOWN;
    f.tap(ACT_NAV_LEFT);
    f.tap(ACT_CONFIRM);
    require(f.camera.calls == 1 && f.camera.handoffs == 0, "unknown Drive availability cannot apply");
    f.tap(ACT_BACK);
    expectCancel(f, live, "unavailable direct Drive Back", 1);

    f.camera.availability[drive] = AV_OK;
    f.camera.rejectedItem = drive;
    f.tap(ACT_NAV_LEFT);
    f.tap(ACT_NAV_UP, 3);
    f.tap(ACT_CONFIRM);
    require(f.camera.calls == 2 && f.camera.lastOption == optionForRaw("drive", 0) &&
            f.app.model().readOption(drive) == longTimer && f.camera.handoffs == 0,
            "refused Drive write leaves live value unchanged");
    leftPicker(live, f.frame(), "direct Drive keeps a refused choice open", true, true);
    f.tap(ACT_MENU);
    expectCancel(f, live, "refused direct Drive Menu", 2);
}

struct DriveFamily {
    int n;
    int raw[5];
    const char *name;
};

const DriveFamily kDriveFamilies[] = {
    {1, {0}, "single"}, {1, {1}, "continuous"}, {1, {4}, "speed-priority"},
    {2, {6, 5}, "self-timer"}, {2, {7, 8}, "self-timer-burst"},
    {5, {13, 17, 19, 20, 21}, "continuous-bracket"},
    {5, {23, 27, 29, 30, 31}, "single-bracket"},
    {2, {32, 33}, "wb-bracket"}, {2, {34, 35}, "dro-bracket"},
};

void requireDriveTile(const Fixture &f, const Frame &frame, unsigned family, int variant) {
    static const char *const names[][2] = {
        {"Single", "단일"}, {"Cont.", "연속"}, {"Speed", "속도우선"},
        {"2 s", "2초"}, {"10 s", "10초"}, {"10s x3", "10초 3장"}, {"10s x5", "10초 5장"},
    };
    static const char *const icons[] = {
        "single", "cont", "speedprioritycont", "selftimer_2", "selftimer_10", 0, 0,
        "brkc_03ev",
    };
    char expected[32];
    const int index = family < 3 ? family : family <= 4 ? 3 + (family - 3) * 2 + variant : 7;
    const char *icon = index < 7 || (family == 5 && variant == 0) ? icons[index] : 0;
    if (index < 7) {
        std::snprintf(expected, sizeof expected, "%s", names[index][f.baked]);
    } else if (family == 5 || family == 6) {
        static const char *const values[] = {"0.3", "0.7", "1.0", "2.0", "3.0"};
        std::snprintf(expected, sizeof expected, "%c%sEV x3", family == 5 ? 'C' : 'S', values[variant]);
    } else {
        std::snprintf(expected, sizeof expected, "%s %s x3", family == 7 ? "WB" : "DRO", variant ? "Hi" : "Lo");
    }
    int iconSpace = 0, w = 0, h = 0;
    if (icon && f.app.gfx().iconSize(f.app.gfx().iconByName(
            (std::string("s_16_dd_parts_osd_icon_setting_drivemode_") + icon).c_str()), &w, &h))
        iconSpace = 4 + w * 22 / h;
    if (f.app.gfx().textWidth(GF_UI_19, expected) > 87 - iconSpace) iconSpace = 0;
    requireText(f, frame, 125 + iconSpace, 366, 87 - iconSpace, expected,
                rgb(61, 51, 36), rgb(255, 255, 255));
}

void driveVariants(const char *assets, const char *path, bool direct) {
    const int drive = menuItemIndex("drive");
    const int single = optionForRaw("drive", 0);
    const char *prefix = direct ? "direct-drive-" : "fn-drive-";
    for (unsigned group = 0; group < sizeof kDriveFamilies / sizeof kDriveFamilies[0]; ++group) {
        const DriveFamily &family = kDriveFamilies[group];
        for (int variant = 0; variant < family.n; ++variant) {
            Fixture f(assets, path);
            const Frame live = f.frame();
            if (direct) f.tap(ACT_NAV_LEFT);
            else {
                f.fn(1);
                f.frame();
                f.tap(ACT_CONFIRM);
            }
            f.tap(ACT_NAV_DOWN, group);
            const Frame familyFrame = f.frame(variant == 0 ? std::string(prefix) + family.name : "");
            if (group == 0) {
                requireDriveFooter(f, familyFrame, 402);
                requireText(f, familyFrame, 22, 53, 402, f.baked ? "드라이브 모드" : "Drive Mode",
                            rgb(19, 25, 31), rgb(245, 247, 249), GF_UI_24);
            }
            const Rect primary = leftPicker(live, familyFrame, family.name, true, true);
            if (family.n > 1) {
                f.tap(ACT_NAV_RIGHT);
                f.tap(ACT_NAV_DOWN, variant);
                const std::string name = std::string(prefix) + family.name + "-" + std::to_string(variant);
                const Frame secondaryFrame = f.frame(name);
                const Rect secondary = leftPicker(live, secondaryFrame, name, true, true);
                require(secondary.x >= primary.x + primary.w, name + " moves focus into the second rail");
                if (group == 4 && variant == 1) {
                    requireText(f, secondaryFrame, secondary.x + 8, secondary.y + (secondary.h + 3) / 2 + 5,
                                secondary.w - 16, f.baked ? "10초 5장" : "10 s 5 shots",
                                rgb(72, 53, 29), rgb(245, 247, 249), GF_UI_20);
                }
                if (group == 6 && variant == 4) {
                    requireText(f, secondaryFrame, secondary.x + 8, secondary.y + (secondary.h + 3) / 2 + 5,
                                secondary.w - 16, f.baked ? "3.0 EV 3장" : "3.0 EV x3",
                                rgb(72, 53, 29), rgb(245, 247, 249), GF_UI_20);
                }
            }
            require(f.camera.calls == 0 && f.camera.handoffs == 0, "Drive stages both selections");
            f.tap(ACT_CONFIRM);
            const int selected = optionForRaw("drive", family.raw[variant]);
            require(f.camera.lastItem == drive && f.camera.lastOption == selected &&
                    f.app.model().readOption(drive) == selected &&
                    f.camera.calls == 1 && f.camera.handoffs == 0,
                    std::string("Drive applies and reads back group 7 option: ") + family.name);
            if (direct) {
                expectCancel(f, live, "direct Drive confirms back to shooting", 1);
                f.tap(ACT_NAV_LEFT);
                f.tap(ACT_NAV_UP, group);
                f.tap(ACT_CONFIRM);
                require(f.camera.calls == 2 && f.camera.handoffs == 0 && f.app.model().readOption(drive) == single,
                        "direct Drive reopens on its current selection and restores Single");
                expectCancel(f, live, "restored direct Drive returns to shooting", 2);
            } else {
                const Frame applied = f.frame(std::string("fn-drive-value-") + family.name + "-" + std::to_string(variant));
                requireDriveTile(f, applied, group, variant);
                f.tap(ACT_MENU);
                expectCancel(f, live, "Fn Drive confirms back to Fn", 1);
            }
        }
    }
}

void fnDriveAvailability(const char *assets, const char *path) {
    Fixture f(assets, path);
    const int drive = menuItemIndex("drive");
    f.camera.optionAvailability[drive][optionForRaw("drive", 6)] = AV_HIDDEN;
    for (int raw : kDriveFamilies[5].raw)
        f.camera.optionAvailability[drive][optionForRaw("drive", raw)] = AV_HIDDEN;
    f.fn(1);
    f.tap(ACT_CONFIRM);
    f.tap(ACT_NAV_DOWN, 3);
    f.frame("fn-drive-first-visible-timer");
    f.tap(ACT_CONFIRM);
    require(f.camera.calls == 1 && f.camera.lastOption == optionForRaw("drive", 5),
            "timer family starts on the first usable variant after a hidden variant");

    f.tap(ACT_CONFIRM);
    f.tap(ACT_NAV_DOWN, 2);
    f.tap(ACT_CONFIRM);
    require(f.camera.calls == 2 && f.camera.lastOption == optionForRaw("drive", 23),
            "Fn Drive skips a bracket family when every variant is hidden");
}

struct RailLabels {
    const char *primary;
    const char *secondary;
};

LeftRailRow railRow(const void *context, int column, int row) {
    const RailLabels &labels = *static_cast<const RailLabels *>(context);
    return LeftRailRow{column == 0 ? labels.primary : labels.secondary,
                       -1, row != 2, row == 0, row != 1, false};
}

Frame componentFrame(Fixture &f, const LeftRail &rail, const char *name = "") {
    Canvas canvas;
    canvas.clear(rgba(0, 0, 0, 0));
    drawLeftRail(canvas, f.app.gfx(), rail);
    f.display.present(canvas, Rect{0, 0, PANEL_W, PANEL_H});
    return f.capture(name);
}

bool scrollCue(const Frame &frame, int center, int top, bool up) {
    const u8 dim[] = {132, 140, 150};
    for (int row = 0; row < 4; ++row) {
        const int half = up ? row : 3 - row;
        for (int col = -3; col <= 3; ++col) {
            const bool ink = !std::memcmp(frame.pixel(center + col, top + row), dim, 3);
            if (ink != (col >= -half && col <= half)) return false;
        }
    }
    return true;
}

void component(const char *assets, const char *path) {
    Fixture f(assets, path);
    Canvas backdrop;
    backdrop.clear(rgba(0, 0, 0, 0));
    f.display.present(backdrop, Rect{0, 0, PANEL_W, PANEL_H});
    const Frame scene = f.capture("");
    const char *longText = assets
        ? "드라이브 모드 셀프타이머 연속 촬영 브래킷 사용 불가 플렉스블 스팟 초점 영역"
          " 크리에이티브 스타일 셀프타이머 연속 촬영 브래킷 사용 불가 세계 시간 설정"
        : "A very long Self-timer heading with focus area, continuous shooting and brackets unavailable";
    RailLabels labels = {longText, longText};
    LeftRail rail = {longText, longText, nullptr,
                     {{longText, 160, 14, 0, true}, {longText, 160, 5, 0, true}},
                     1, 0, false, 240, railRow, &labels};
    const Frame first = componentFrame(f, rail, "component-long-single-start");
    require(!scrollCue(first, 102, 105, true) && scrollCue(first, 102, 332, false),
            "first page shows only the lower scroll triangle");
    rail.columns[0].selected = 7;
    const Frame middle = componentFrame(f, rail, "component-long-single-middle");
    require(scrollCue(middle, 102, 105, true) && scrollCue(middle, 102, 332, false),
            "middle page shows both scroll triangles");
    rail.columns[0].count = 5;
    rail.columns[0].selected = 0;
    const Frame shortList = componentFrame(f, rail);
    require(!scrollCue(shortList, 102, 105, true) && !scrollCue(shortList, 102, 332, false),
            "short list has no scroll triangle");
    rail.columns[0].count = 14;
    const Rect firstFocus = leftPicker(scene, first, "long single rail", true);
    require(changed(scene, first, Rect{253, 0, PANEL_W - 253, PANEL_H}) == 0,
            "long single-rail title, rows and footer remain in the panel");

    require(handleLeftRail(ACT_NAV_DOWN, rail) == LEFT_RAIL_MOVED && rail.columns[0].selected == 2,
            "rail navigation skips the hidden choice");
    require(handleLeftRail(ACT_CONFIRM, rail) == LEFT_RAIL_UNAVAILABLE,
            "grey choice cannot be confirmed");
    const Frame disabled = componentFrame(f, rail, "component-disabled-option");
    require(first.rgb != disabled.rgb, "grey choice has distinct focus styling");
    require(handleLeftRail(ACT_DIAL_MAIN_CW, rail) == LEFT_RAIL_MOVED && rail.columns[0].selected == 3,
            "main dial steps over the grey choice");
    for (int i = 0; i < 9; ++i)
        require(handleLeftRail(ACT_NAV_DOWN, rail) == LEFT_RAIL_MOVED, "long column can scroll");
    require(rail.columns[0].selected == 12, "selection reaches the rows below the first page");
    const Frame nearEnd = componentFrame(f, rail, "component-long-single-end");
    require(scrollCue(nearEnd, 102, 105, true) && !scrollCue(nearEnd, 102, 332, false),
            "last page shows only the upper scroll triangle");
    require(nearEnd.rgb != first.rgb, "scrolling produces a new composed frame");
    require(handleLeftRail(ACT_NAV_DOWN, rail) == LEFT_RAIL_MOVED && rail.columns[0].selected == 13,
            "rail reaches final row");
    require(handleLeftRail(ACT_NAV_DOWN, rail) == LEFT_RAIL_MOVED && rail.columns[0].selected == 0,
            "rail wraps from final row to first");
    require(handleLeftRail(ACT_BACK, rail) == LEFT_RAIL_CANCEL &&
            handleLeftRail(ACT_NAV_LEFT, rail, LEFT_RAIL_BACK_ON_LEFT) == LEFT_RAIL_CANCEL,
            "back and configured left key report cancellation");

    rail.columnCount = 2;
    rail.maxWidth = 360;
    const Frame left = componentFrame(f, rail, "component-long-dual-left");
    const Rect leftFocus = leftPicker(scene, left, "long dual rail primary focus", true, true);
    require(firstFocus.x == leftFocus.x, "single and dual rails share the same primary left anchor");
    require(handleLeftRail(ACT_NAV_RIGHT, rail) == LEFT_RAIL_MOVED && rail.activeColumn == 1,
            "right arrow moves focus to the second rail");
    const Frame right = componentFrame(f, rail, "component-long-dual-right");
    const Rect rightFocus = leftPicker(scene, right, "long dual rail secondary focus", true, true);
    require(rightFocus.x >= leftFocus.x + leftFocus.w, "secondary focus is beside the first rail");
    require(changed(scene, right, Rect{373, 0, PANEL_W - 373, PANEL_H}) == 0,
            "long dual-rail text stays inside the panel");

    // Only the affected rail should change when we replace its long heading and labels.
    const Rect primaryArea = {0, 70, rightFocus.x - 4, 270};
    const Rect secondaryArea = {rightFocus.x, 70, 372 - rightFocus.x, 270};
    rail.columns[0].selected = 3;
    const Frame otherPrimary = componentFrame(f, rail);
    require(changed(right, otherPrimary, primaryArea) > 100 &&
            changed(right, otherPrimary, secondaryArea) == 0,
            "inactive primary rail still displays the selected group");
    rail.columns[0].selected = 0;
    const char *shortText = assets ? "끔" : "Off";
    labels.secondary = shortText;
    rail.columns[1].heading = shortText;
    const Frame shortRight = componentFrame(f, rail);
    require(changed(right, shortRight, primaryArea) == 0 && changed(right, shortRight, secondaryArea) > 100,
            "secondary heading and row glyphs stay clear of the primary rail");
    labels.primary = shortText;
    rail.columns[0].heading = shortText;
    const Frame shortBoth = componentFrame(f, rail);
    require(changed(shortRight, shortBoth, secondaryArea) == 0 &&
            changed(shortRight, shortBoth, primaryArea) > 100,
            "primary heading and row glyphs stay clear of the secondary rail");

    require(handleLeftRail(ACT_NAV_LEFT, rail) == LEFT_RAIL_MOVED && rail.activeColumn == 0,
            "left arrow returns to the first column");
    rail.columns[1].enabled = false;
    handleLeftRail(ACT_NAV_RIGHT, rail);
    require(rail.activeColumn == 0, "disabled column cannot take focus");
    rail.skipDisabled = true;
    require(handleLeftRail(ACT_NAV_DOWN, rail) == LEFT_RAIL_MOVED && rail.columns[0].selected == 3,
            "skip-disabled mode skips both hidden and unavailable choices");
}

void menuPickers(const char *assets, const char *path) {
    int covered = 0;
    for (int item = 0; item < MENU_ITEMS; ++item) {
        const MenuItem &entry = kMenuItems[item];
        if ((entry.type != MT_ENUM && entry.type != MT_BOOL && entry.type != MT_RANGE &&
             entry.type != MT_PREF) || (entry.flags & MF_DISABLED)) continue;
        Fixture f(assets, path);
        const Frame live = f.frame();
        f.menu(item);
        const Frame menu = f.frame();
        f.tap(ACT_CONFIRM);
        const std::string name = std::string("menu-") + entry.key;
        const bool capture = !std::strcmp(entry.key, "custom-key-center") ||
                             !std::strcmp(entry.key, "protect") ||
                             !std::strcmp(entry.key, "lens-comp-shading");
        const Frame picker = f.frame(capture ? name : "");
        const Rect focus = leftPicker(menu, picker, name, false);
        require(hasLabelInk(picker, focus), name + " shows readable option text");
        f.tap(ACT_NAV_LEFT);
        expectCancel(f, menu, name + " Left");
        f.tap(ACT_MENU);
        expectCancel(f, live, name + " Menu");
        ++covered;
    }
    std::printf("PASS %d menu value pickers with %s fonts\n", covered, assets ? "baked" : "fallback");
}



void menuScroll(const char *assets, const char *path) {
    Fixture f(assets, path);
    const int item = menuItemIndex("custom-key-center");
    const int last = kMenuItems[item].nOpts - 1;
    f.menu(item);
    const Frame parent = f.frame();
    f.tap(ACT_CONFIRM);
    const Frame first = f.frame("menu-custom-key-center-first");
    leftPicker(parent, first, "menu long first page", false);
    for (int i = 0; i < last / 2; ++i) {
        f.tap(ACT_DIAL_MAIN_CW);
        f.frame();
    }
    const Frame middle = f.frame("menu-custom-key-center-middle");
    f.tap(ACT_DIAL_MAIN_CW, last - last / 2);
    const Frame end = f.frame("menu-custom-key-center-last");
    leftPicker(parent, middle, "menu long middle page", false);
    leftPicker(parent, end, "menu long last page", false);
    require(first.rgb != middle.rgb && middle.rgb != end.rgb && first.rgb != end.rgb,
            "menu draws distinct windows at the first, middle, and last options");
    const Rect rightSide = {320, 0, PANEL_W - 320, PANEL_H};
    require(changed(first, middle, rightSide) == 0 && changed(middle, end, rightSide) == 0,
            "menu scroll keeps the backdrop intact");
    f.tap(ACT_DIAL_MAIN_CW);
    require(f.frame().rgb == first.rgb, "menu wraps to the original frame without stale rows");
    f.tap(ACT_MENU);
    expectCancel(f, parent, "long menu picker Menu");
}

void namedMenuPickers(const char *assets, const char *path) {
    for (const char *key : {"focus-area", "drive", "creative-style"}) {
        ZoomRouteProbe input;
        Fixture f(assets, path, nullptr, &input);
        const int item = menuItemIndex(key);
        const Frame live = f.frame();
        f.menu(item);
        const Frame menu = f.frame();
        f.camera.systemResult = SA_DONE;
        f.tap(ACT_CONFIRM);
        if (!std::strcmp(key, "creative-style")) {
            require(f.camera.stockOpen && f.camera.handoffs == 1 &&
                    f.camera.lastGroup == "25" && f.camera.lastAction == SYS_STOCK_ITEM,
                    "menu Style keeps the native choice and adjustment axes");
            f.camera.stockOpen = false;
            ++f.camera.generation;
            require(f.frame().rgb == menu.rgb, "native Style cancel returns to the same menu row");
            continue;
        }
        const bool drive = !std::strcmp(key, "drive");
        require(input.routesZoomThroughCfw, std::string(key) + " keeps menu ownership of zoom keys");
        const Frame picker = f.frame(std::string("menu-") + key);
        leftPicker(live, picker, std::string("menu ") + key, true, drive);
        require(f.camera.handoffs == 0 && f.camera.calls == 0, std::string(key) + " opens a local chooser");
        f.tap(ACT_NAV_DOWN);
        f.tap(ACT_BACK);
        expectCancel(f, menu, std::string("menu ") + key + " Back");
        f.tap(ACT_CONFIRM);
        f.tap(ACT_NAV_DOWN);
        f.tap(ACT_CONFIRM);
        require(!std::strcmp(f.app.topTitle(), "MENU") && f.camera.calls == 1 &&
                f.camera.lastItem == item && f.camera.lastOption == 1,
                std::string(key) + " applies once and returns to the same menu screen");
        const Frame applied = f.frame(std::string("menu-") + key + "-applied");
        if (assets)
            require(applied.rgb != menu.rgb, std::string(key) + " parent displays the applied value");
        require(changed(applied, menu, Rect{0, 70, 298, 290}) == 0,
                std::string(key) + " Confirm clears the overlay without leaving a stale frame");
    }
}


struct RawKey {
    int scan, value;
    EventKind kind;
    bool stockReturns;

    RawKey(int key, int edge, EventKind event = EV_KEY, bool resume = false)
        : scan(key), value(edge), kind(event), stockReturns(resume) {}
};

class RawPickerInput : public Input {
public:
    TestClock *clock = nullptr;
    Camera *camera = nullptr;

    RawPickerInput(const RawKey *keys, int count) : keys_(keys), count_(count) {}
    bool init() override { return true; }
    void shutdown() override {}

    int poll(InputEvent *out, int, int wait) override {
        clock->time += wait + 30;
        if (next_ == count_) out->kind = EV_QUIT;
        else {
            const RawKey &key = keys_[next_++];
            if (key.stockReturns) {
                require(camera && camera->stockOpen, "mock releases a stock-owned screen");
                camera->stockOpen = false;
            }
            out->kind = key.kind;
            out->raw = key.scan;
            out->value = key.value;
        }
        return 1;
    }

private:
    const RawKey *keys_;
    int count_;
    int next_ = 0;
};

void rawMenuCase(const RawKey *keys, int count, int applies, bool child,
                 const char *description) {
    RawPickerInput input(keys, count);
    Fixture f(nullptr, nullptr, nullptr, &input);
    input.clock = &f.clock;
    f.menu(menuItemIndex("focus-area"));
    f.frame();
    f.app.run();
    require(f.camera.calls == applies && f.camera.handoffs == 0, description);
    require(!std::strcmp(f.app.topTitle(), child ? "SHOOTING" : "MENU"), description);
}

void rawMenuPickers() {
    const RawKey repeatedConfirm[] = {
        {RAW_CONFIRM, 1}, {RAW_CONFIRM, 1}, {RAW_CONFIRM, 2}, {RAW_CONFIRM, 0},
        {RAW_CONFIRM, 1}, {RAW_CONFIRM, 1}, {RAW_CONFIRM, 2}, {RAW_CONFIRM, 0},
        {RAW_CONFIRM, 1}, {RAW_CONFIRM, 0},
    };
    rawMenuCase(repeatedConfirm, 4, 0, true, "holding opener cannot confirm new picker");
    rawMenuCase(repeatedConfirm, 8, 1, false, "holding Confirm cannot reopen the parent picker");
    rawMenuCase(repeatedConfirm, 10, 1, true, "fresh Confirm may reopen after hold and release");

    const RawKey cancelThenReopen[] = {
        {RAW_CONFIRM, 1}, {RAW_CONFIRM, 0}, {RAW_BACK, 1}, {RAW_BACK, 0},
        {RAW_CONFIRM, 1}, {RAW_CONFIRM, 0},
    };
    rawMenuCase(cancelThenReopen, 6, 0, true,
                "Confirm released in the child may reopen after Back returns to the parent");

    const RawKey applyThenReopen[] = {
        {RAW_RIGHT, 1}, {RAW_RIGHT, 0}, {RAW_CONFIRM, 1}, {RAW_CONFIRM, 0},
        {RAW_RIGHT, 1}, {RAW_RIGHT, 0},
    };
    rawMenuCase(applyThenReopen, 6, 1, true,
                "Right released in the child may reopen after Confirm returns to the parent");

    const RawKey discrete[] = {{RAW_CONFIRM, 1, EV_KEY_ONESHOT}, {RAW_CONFIRM, 1, EV_KEY_ONESHOT}};
    rawMenuCase(discrete, 2, 1, false, "separate console actions do not require physical release");
}

void heldFnGrid() {
    Fixture expected(nullptr, nullptr);
    expected.fn(3);
    const Frame grid = expected.frame();

    Fixture injected(nullptr, nullptr);
    injected.tap(ACT_FN);
    injected.app.injectAction(ACT_NAV_RIGHT, 1);
    injected.app.injectAction(ACT_NAV_RIGHT, 1);
    injected.app.injectAction(ACT_NAV_RIGHT, 2);
    require(injected.frame().rgb == grid.rgb, "Fn grid uses injected horizontal repeats");

    const RawKey held[] = {
        {RAW_FN, 1}, {RAW_FN, 1}, {RAW_FN, 0},
        {RAW_RIGHT, 1}, {RAW_RIGHT, 1}, {RAW_RIGHT, 2}, {RAW_RIGHT, 0},
    };
    RawPickerInput input(held, sizeof held / sizeof held[0]);
    Fixture physical(nullptr, nullptr, nullptr, &input);
    input.clock = &physical.clock;
    physical.app.run();
    require(physical.display.last.rgb == grid.rgb && physical.camera.handoffs == 0,
            "Fn opens once and continues across all physical horizontal repeats");
}

void fnOpenerEdges() {
    Fixture expected(nullptr, nullptr);
    const Frame shooting = expected.frame();
    expected.fn(0);
    const Frame first = expected.frame();
    expected.tap(ACT_NAV_UP);
    const Frame lowerRow = expected.frame();
    require(first.rgb != lowerRow.rgb, "test distinguishes Fn rows");

    const auto check = [](const RawKey *keys, int count, ShootKey remap,
                          const Frame &frame, const char *description) {
        RawPickerInput input(keys, count);
        Fixture f(nullptr, nullptr, nullptr, &input);
        input.clock = &f.clock;
        if (remap != SK_COUNT) shootKeymap().set(remap, SF_STOCK_FN);
        f.app.run();
        require(f.display.last.rgb == frame.rgb && f.camera.calls == 0 && f.camera.handoffs == 0,
                description);
    };

    const struct { int raw; ShootKey remap; } openers[] = {
        {RAW_UP, SK_COUNT}, {RAW_FN, SK_COUNT}, {RAW_DOWN, SK_DOWN},
        {RAW_LEFT, SK_LEFT}, {RAW_RIGHT, SK_RIGHT}, {RAW_CONFIRM, SK_CENTER},
    };
    for (const auto &opener : openers) {
        const RawKey held[] = {{opener.raw, 1}, {opener.raw, 1}, {opener.raw, 2}, {opener.raw, 0}};
        check(held, 2, opener.remap, first, "held Fn opener cannot move or activate on a repeated press");
        check(held, 4, opener.remap, first, "held Fn opener keeps the initial cell through release");
    }

    const RawKey distinct[] = {{RAW_UP, 1}, {RAW_UP_ALTERNATE, 1}, {RAW_UP_ALTERNATE, 0}, {RAW_UP, 1}};
    check(distinct, sizeof distinct / sizeof distinct[0], SK_COUNT, lowerRow,
          "a distinct physical key mapped to the same action navigates while the opener is held");

    const RawKey freshHold[] = {{RAW_UP, 1}, {RAW_UP, 0}, {RAW_UP, 1}, {RAW_UP, 1}, {RAW_UP, 2}, {RAW_UP, 0}};
    check(freshHold, sizeof freshHold / sizeof freshHold[0], SK_COUNT, lowerRow,
          "holding the same physical key after release navigates normally");

    const RawKey closeHeld[] = {
        {RAW_UP, 1}, {RAW_MENU, 1}, {RAW_MENU, 0}, {RAW_UP, 1}, {RAW_UP, 2},
        {RAW_UP, 0}, {RAW_UP, 1}, {RAW_UP, 0},
    };
    check(closeHeld, 5, SK_COUNT, shooting, "opener repeats cannot reopen Fn after Menu closes it");
    check(closeHeld, sizeof closeHeld / sizeof closeHeld[0], SK_COUNT, first,
          "fresh opener can reopen Fn after closing and releasing");

    const RawKey oneShot[] = {{RAW_UP, 1, EV_KEY_ONESHOT}, {RAW_UP, 1, EV_KEY_ONESHOT}};
    check(oneShot, sizeof oneShot / sizeof oneShot[0], SK_COUNT, lowerRow,
          "separate console Fn actions do not need a physical release");

    const RawKey mixed[] = {{RAW_UP, 1}, {RAW_UP, 1, EV_KEY_ONESHOT}, {RAW_UP, 1}, {RAW_UP, 0}};
    check(mixed, sizeof mixed / sizeof mixed[0], SK_COUNT, lowerRow,
          "console navigation does not consume the physical opener latch");

    Fixture injected(nullptr, nullptr);
    injected.app.injectAction(ACT_NAV_UP, 1);
    injected.app.injectAction(ACT_NAV_UP, 1);
    require(injected.frame().rgb == lowerRow.rgb, "injected Fn actions do not need a physical release");
}

class DriveKeyConfig : public ShootKeymapStore {
public:
    const ShootKey remap;
    int writes = 0;

    explicit DriveKeyConfig(ShootKey key) : remap(key) {}
    bool read(char *buf, int n) override {
        std::snprintf(buf, n, "# a5k shooting custom-key map v1\n%s drive-picker\n", shootKeyToken(remap));
        return true;
    }
    bool write(const char *) override { ++writes; return true; }
};

void checkDriveKeyEdges(const RawKey *keys, int count, ShootKey remap, const Frame &frame,
                        const char *description, unsigned nativeModeKeys = 0) {
    RawPickerInput input(keys, count);
    DriveKeyConfig saved(remap);
    Fixture f(nullptr, nullptr, nullptr, &input, remap == SK_COUNT ? nullptr : &saved);
    input.clock = &f.clock;
    if (nativeModeKeys) {
        f.camera.state.nativeModePickerKeys = nativeModeKeys;
        require(f.app.model().refresh(), "mock reports a native Shooting Mode assignment");
    }
    f.app.run();
    require(f.display.last.rgb == frame.rgb && f.camera.calls == 0 && f.camera.handoffs == 0 &&
            saved.writes == 0, description);
}

void driveOpenerEdges() {
    Fixture reference(nullptr, nullptr);
    const Frame shooting = reference.frame();
    reference.tap(ACT_NAV_LEFT);
    const Frame first = reference.frame();
    reference.tap(ACT_NAV_DOWN, 3);
    const Frame timer = reference.frame();
    require(timer.rgb != first.rgb, "direct Drive test distinguishes the timer family");
    reference.tap(ACT_NAV_UP, 4);
    const Frame last = reference.frame();
    require(last.rgb != first.rgb, "direct Drive test distinguishes the last family");
    reference.tap(ACT_NAV_DOWN, 6);
    reference.tap(ACT_NAV_RIGHT);
    const Frame bracketFirst = reference.frame();
    reference.tap(ACT_NAV_DOWN, 3);
    const Frame bracketFourth = reference.frame();
    require(bracketFourth.rgb != bracketFirst.rgb, "direct Drive test distinguishes held variant movement");

    const struct { int raw; ShootKey remap; } openers[] = {
        {RAW_LEFT, SK_COUNT}, {RAW_UP, SK_UP}, {RAW_DOWN, SK_DOWN},
        {RAW_RIGHT, SK_RIGHT}, {RAW_CONFIRM, SK_CENTER}, {RAW_C1, SK_C1},
    };
    for (const auto &opener : openers) {
        const RawKey hold[] = {{opener.raw, 1}, {opener.raw, 1}, {opener.raw, 2}, {opener.raw, 0}};
        checkDriveKeyEdges(hold, sizeof hold / sizeof hold[0], opener.remap, first,
              "direct Drive opener stays on its initial choice through repeated edges");
    }

    const struct { int raw; ShootKey key; } nativeOpeners[] = {{RAW_DOWN, SK_DOWN}, {RAW_C1, SK_C1}};
    for (const auto &opener : nativeOpeners) {
        const unsigned nativeModeKey = 1u << opener.key;
        const RawKey press[] = {{opener.raw, 1}, {opener.raw, 0}};
        checkDriveKeyEdges(press, sizeof press / sizeof press[0], opener.key, first,
                           "saved Drive action overrides the native Shooting Mode assignment", nativeModeKey);

        RawPickerInput input(press, sizeof press / sizeof press[0]);
        Fixture f(nullptr, nullptr, nullptr, &input);
        input.clock = &f.clock;
        f.camera.state.nativeModePickerKeys = nativeModeKey;
        f.camera.systemResult = SA_DONE;
        require(f.app.model().refresh(), "mock reports the same native key without a custom override");
        f.app.run();
        require(f.camera.calls == 0 && f.camera.handoffs == 1 &&
                f.camera.lastAction == SYS_STOCK_ITEM && f.camera.lastGroup == "193",
                "the unmodified native Shooting Mode assignment stays reachable");
    }

    const RawKey distinct[] = {{RAW_UP, 1}, {RAW_UP_ALTERNATE, 1}, {RAW_UP_ALTERNATE, 0},
                               {RAW_UP, 1}, {RAW_UP, 0}};
    checkDriveKeyEdges(distinct, sizeof distinct / sizeof distinct[0], SK_UP, last,
          "a distinct raw control sharing the opener action still moves the Drive selection");

    const RawKey freshHold[] = {{RAW_DOWN, 1}, {RAW_DOWN, 0}, {RAW_DOWN, 1},
                                {RAW_DOWN, 1}, {RAW_DOWN, 2}, {RAW_DOWN, 0}};
    checkDriveKeyEdges(freshHold, sizeof freshHold / sizeof freshHold[0], SK_DOWN, timer,
          "direct Drive repeats vertical movement after the opening release");

    const RawKey variantHold[] = {
        {RAW_LEFT, 1}, {RAW_LEFT, 1}, {RAW_LEFT, 0},
        {RAW_DOWN, 1}, {RAW_DOWN, 1}, {RAW_DOWN, 1}, {RAW_DOWN, 1}, {RAW_DOWN, 2}, {RAW_DOWN, 0},
        {RAW_RIGHT, 1}, {RAW_RIGHT, 0},
        {RAW_DOWN, 1}, {RAW_DOWN, 1}, {RAW_DOWN, 2}, {RAW_DOWN, 0},
    };
    checkDriveKeyEdges(variantHold, sizeof variantHold / sizeof variantHold[0], SK_COUNT, bracketFourth,
          "a fresh vertical hold repeats in Drive's Options rail");

    const RawKey closeHeld[] = {{RAW_DOWN, 1}, {RAW_MENU, 1}, {RAW_MENU, 0},
                                {RAW_DOWN, 1}, {RAW_DOWN, 0}, {RAW_DOWN, 1}, {RAW_DOWN, 0}};
    checkDriveKeyEdges(closeHeld, 4, SK_DOWN, shooting, "a held direct Drive opener cannot reopen after cancel");
    checkDriveKeyEdges(closeHeld, sizeof closeHeld / sizeof closeHeld[0], SK_DOWN, first,
          "a new direct Drive press can reopen after cancel and release");

    const RawKey oneShot[] = {{RAW_DOWN, 1, EV_KEY_ONESHOT}, {RAW_DOWN, 1, EV_KEY_ONESHOT},
                               {RAW_DOWN, 1, EV_KEY_ONESHOT}, {RAW_DOWN, 1, EV_KEY_ONESHOT}};
    checkDriveKeyEdges(oneShot, sizeof oneShot / sizeof oneShot[0], SK_DOWN, timer,
          "direct Drive one-shots retain ordinary movement");
}

void nativeFocusCase(const RawKey *keys, int count, int nativeResult,
                     int handoffs, bool child, const char *description) {
    RawPickerInput input(keys, count);
    Fixture f(nullptr, nullptr, nullptr, &input);
    input.clock = &f.clock;
    input.camera = &f.camera;
    const int focus = menuItemIndex("focus-area");
    f.camera.options[focus] = optionForRaw("focus-area", 3);
    f.camera.systemResult = nativeResult;
    f.menu(focus);
    f.app.run();
    require(f.camera.handoffs == handoffs && f.camera.lastAction == SYS_STOCK_ITEM &&
            f.camera.lastGroup == "187" && f.camera.calls == 0, description);
    require(!std::strcmp(f.app.topTitle(), child ? "SHOOTING" : "MENU"), description);
}

void nativeFocusInput() {
    const RawKey resume[] = {
        {RAW_CONFIRM, 1}, {RAW_CONFIRM, 0}, // Open the local picker.
        {RAW_CONFIRM, 1}, {RAW_CONFIRM, 1}, {RAW_CONFIRM, 2}, // Native placement owns the view.
        // The native owner consumes the prior release. This is a new physical press.
        {RAW_CONFIRM, 1, EV_KEY, true}, {RAW_CONFIRM, 1}, {RAW_CONFIRM, 2}, {RAW_CONFIRM, 0},
    };
    nativeFocusCase(resume, 5, SA_DONE, 1, false,
                    "holding Confirm cannot re-enter the chooser during native ownership");
    nativeFocusCase(resume, sizeof resume / sizeof resume[0], SA_DONE, 1, true,
                    "first fresh Confirm after native return opens the chooser without reapplying");

    const RawKey refused[] = {
        {RAW_CONFIRM, 1}, {RAW_CONFIRM, 0}, // Open the local picker.
        {RAW_CONFIRM, 1}, {RAW_CONFIRM, 1}, {RAW_CONFIRM, 2},
        {RAW_CONFIRM, 0}, {RAW_CONFIRM, 1}, {RAW_CONFIRM, 1},
    };
    nativeFocusCase(refused, 5, SA_NOT_AVAILABLE, 1, true,
                    "refused native placement keeps the chooser and ignores held Confirm");
    nativeFocusCase(refused, sizeof refused / sizeof refused[0], SA_NOT_AVAILABLE, 2, true,
                    "a new Confirm after release may retry refused native placement once");
}

void pendingFocus() {
    const int focus = menuItemIndex("focus-area");
    const int zone = optionForRaw("focus-area", 6);
    enum Result { APPLIED, REMAINS_OPEN, CANCELLED };
    const struct {
        bool menu;
        int result;
        long reveal;
        Result disposition;
    } cases[] = {
        {false, APPLY_PENDING, 430, APPLIED},
        {true, APPLY_PENDING, 430, APPLIED},
        {false, APPLY_PENDING, -1, REMAINS_OPEN},
        {false, APPLY_REJECTED, 430, REMAINS_OPEN},
        {false, APPLY_PENDING, 430, CANCELLED},
    };

    for (const auto &test : cases) {
        std::vector<RawKey> keys = {{RAW_CONFIRM, 1}, {RAW_CONFIRM, 0}};
        if (test.disposition == CANCELLED)
            keys.emplace_back(RAW_FN, 1);
        else if (test.result == APPLY_PENDING && test.reveal >= 0) {
            // A second fresh press while read-back is pending cannot write again.
            keys.emplace_back(RAW_CONFIRM, 1);
            keys.emplace_back(RAW_CONFIRM, 0);
        }
        keys.insert(keys.end(), test.reveal >= 0 ? 13 : 34, RawKey(0, 0, EV_NONE));
        // Exercise read-back after the App has used its startup render budget.
        keys.insert(keys.begin(), 12, RawKey(0, 0, EV_NONE));

        RawPickerInput input(keys.data(), static_cast<int>(keys.size()));
        Fixture f(nullptr, nullptr, nullptr, &input);
        input.clock = &f.clock;
        f.camera.applyClock = &f.clock;
        f.camera.delayedItem = focus;
        f.camera.delayedResult = test.result;
        f.camera.revealDelay = test.reveal;

        if (test.menu) f.menu(focus);
        else f.fn(5);
        f.frame();
        f.tap(ACT_CONFIRM);
        f.tap(ACT_NAV_DOWN);
        const Frame picker = f.frame();
        f.app.run();
        require(f.camera.calls == 1 && f.camera.lastItem == focus &&
                f.camera.lastOption == zone && f.camera.handoffs == 0,
                "delayed Zone confirmation issues one exact local apply");

        Fixture expected(nullptr, nullptr);
        if (test.disposition == APPLIED) {
            expected.camera.options[focus] = zone;
            if (test.menu) expected.menu(focus);
            else expected.fn(5);
            require(f.capture("").rgb == expected.frame().rgb,
                    "read-back returns directly to the updated Fn cell or parent Menu frame");
        } else if (test.disposition == CANCELLED) {
            require(f.capture("").rgb == expected.frame().rgb,
                    "cancelling pending Focus Area restores shooting");
            for (long elapsed : f.camera.readsAfterIssue)
                require(elapsed < 200, "cancelled apply does not keep polling for Zone");
        } else {
            const Frame current = f.capture("");
            require(current.rgb != picker.rgb, "unsuccessful Zone keeps the existing chooser and shows status");
            leftPicker(expected.frame(), current, "unsuccessful Focus Area", true);
        }
    }
}

void pendingFocusSnapshots() {
    Fixture f(nullptr, nullptr);
    const int focus = menuItemIndex("focus-area");
    f.camera.applyClock = &f.clock;
    f.camera.delayedItem = focus;
    f.camera.delayedResult = APPLY_PENDING;
    f.camera.revealDelay = 430;
    f.menu(focus);
    f.frame();
    f.tap(ACT_CONFIRM);
    f.tap(ACT_NAV_DOWN);
    f.tap(ACT_CONFIRM);
    f.frame();
    const size_t reads = f.camera.readsAfterIssue.size();
    f.clock.time += 500;

    char file[] = "/tmp/left-picker-frame.XXXXXX";
    const int fd = mkstemp(file);
    require(fd >= 0, "allocate a private screenshot path");
    close(fd);
    const bool shot = f.app.saveScreenshot(file);
    std::remove(file);
    std::remove((std::string(file) + ".pam").c_str());
    require(shot && f.app.remotePanel(ACT_NONE, "/dev/null", false), "capture both snapshot paths");
    require(f.camera.readsAfterIssue.size() == reads, "snapshots do not consume pending read-back");
    f.frame();
    require(!std::strcmp(f.app.topTitle(), "MENU") && f.camera.calls == 1,
            "the next presented frame completes the pending Menu selection");
}

void asciiMenuLabels() {
    for (int i = 0; i < MENU_ITEMS; ++i) {
        const MenuItem &item = kMenuItems[i];
        if (item.type != MT_ENUM && item.type != MT_BOOL && item.type != MT_RANGE &&
            item.type != MT_PREF) continue;
        for (int j = 0; j < item.nOpts; ++j) {
            const char *label = menuPickerEnglish(item.opts[j].label);
            const std::string option = std::string(item.key) + " / " + item.opts[j].raw;
            require(label && *label, option + " requires a readable picker fallback");
            for (const char *p = label; *p; ++p)
                require(static_cast<unsigned char>(*p) < 0x80, option + " fallback must use ASCII glyphs");
        }
    }
}

void zoomPickerCurrent(const Frame &frame, int focused, int current, const char *stage) {
    // S46 has three visible rows, each 72 px high. The outline and saved dot
    // test independent state: moving the outline never changes the dot.
    const u8 outline[] = {255, 188, 74};
    for (int row = 0; row < 3; ++row) {
        const int top = 84 + 72 * row;
        const bool selected = !std::memcmp(frame.pixel(22, top), outline, sizeof outline);
        const bool marked = !std::memcmp(frame.pixel(269, top + 35), outline, sizeof outline);
        require(selected == (row == focused), std::string(stage) + " focus at option " + std::to_string(row));
        require(marked == (row == current), std::string(stage) + " saved marker at option " + std::to_string(row));
    }
}

void armDelayedEnum(Fixture &fixture, int item, long revealDelay) {
    fixture.camera.delayedItem = item;
    fixture.camera.delayedResult = APPLY_PENDING;
    fixture.camera.applyClock = &fixture.clock;
    fixture.camera.revealDelay = revealDelay;
    fixture.camera.watchedItem = item;
}

void pendingZoomSetting(const char *assets, const char *path) {
    const int zoom = menuItemIndex("zoom-setting");
    const Rect status = {22, 402, 256, 27};
    Fixture f(assets, path);
    armDelayedEnum(f, zoom, 4807);
    f.menu(zoom);
    f.frame();
    const int initialReads = f.camera.watchedCurrentReads;
    f.tap(ACT_CONFIRM);
    zoomPickerCurrent(f.frame(), 0, 0, "Optical 03/01");
    require(f.camera.watchedCurrentReads == initialReads && f.camera.confirmationReads == 0,
            "ordinary native enum open reuses the warm row without read-back");
    f.tap(ACT_NAV_DOWN);
    const Frame staged = f.frame();
    zoomPickerCurrent(staged, 1, 0, "highlight Clear before applying");
    f.tap(ACT_CONFIRM);
    const Frame pending = f.frame("menu-zoom-checking");
    zoomPickerCurrent(pending, 1, 0, "Clear still checking with Optical current");
    require(changed(staged, pending, status) > 0 && f.camera.confirmationReads == 0,
            "pending status is shown before the first scheduled check");
    require(changed(staged, pending, {22, 427, 256, 24}) > 0,
            "pending footer switches to the actual cancellation actions");
    f.tap(ACT_CONFIRM);
    f.tap(ACT_NAV_DOWN);
    f.clock.time += 200;
    zoomPickerCurrent(f.frame(), 1, 0, "hold and movement cannot change the pending request");
    require(f.camera.calls == 1 && f.camera.lastItem == zoom && f.camera.lastOption == 1 &&
            f.camera.confirmationReads == 1 && f.camera.handoffs == 0, "Clear issues one local apply");
    f.clock.time += 249;
    f.frame();
    require(f.camera.confirmationReads == 1, "checks for a pending setting are spaced by at least 250 ms");
    f.clock.time += 4362;
    require(f.frame().rgb != pending.rgb && f.camera.confirmationReads == 2,
            "settled Clear closes to the parent without another button");
    f.tap(ACT_CONFIRM);
    zoomPickerCurrent(f.frame("menu-zoom-current"), 1, 1, "reopened Clear 03/00");

    f.camera.delayedItem = -1;
    f.camera.rejectedItem = zoom;
    f.tap(ACT_NAV_DOWN);
    f.tap(ACT_CONFIRM);
    f.frame();
    f.tap(ACT_NAV_RIGHT);
    zoomPickerCurrent(f.frame(), 1, 1, "reopen after real Digital refusal");
    require(f.camera.calls == 2 && f.camera.confirmationReads == 2,
            "a real refusal does not start pending checks or retry the write");
    f.camera.rejectedItem = -1;
    f.tap(ACT_NAV_DOWN);
    f.tap(ACT_CONFIRM);
    f.frame();
    f.tap(ACT_NAV_RIGHT);
    zoomPickerCurrent(f.frame(), 2, 2, "reopened Digital 05/00");
    require(f.camera.calls == 3 && f.camera.handoffs == 0, "Digital uses one local write");

    Fixture different(assets, path);
    armDelayedEnum(different, zoom, 500);
    different.camera.revealOption = 2;
    different.menu(zoom);
    different.frame();
    different.tap(ACT_CONFIRM);
    different.tap(ACT_NAV_DOWN);
    different.tap(ACT_CONFIRM);
    different.clock.time += 500;
    const Frame wrong = different.frame();
    zoomPickerCurrent(wrong, 1, 2, "different live Digital does not confirm requested Clear");
    const int timeoutReads = different.camera.confirmationReads;
    different.camera.revealOption = 1;
    different.clock.time += 150000;
    const Frame timedOut = different.frame("menu-zoom-unconfirmed");
    zoomPickerCurrent(timedOut, 1, 2, "timeout keeps the authoritative Digital marker");
    require(changed(wrong, timedOut, status) > 0, "expiry replaces checking with unconfirmed status");
    different.tap(ACT_NAV_LEFT);
    different.frame();
    require(different.camera.confirmationReads == timeoutReads,
            "a long scheduling gap cannot poll or auto-close a timed-out request");
    different.tap(ACT_CONFIRM);
    zoomPickerCurrent(different.frame(), 1, 1, "late settlement refreshes the same warm row after timeout");
    require(different.camera.confirmationReads == timeoutReads + 1 && different.camera.calls == 1,
            "reopen checks only the unresolved row and performs no writes");

    Fixture cancel(assets, path);
    armDelayedEnum(cancel, zoom, 900);
    cancel.camera.options[zoom] = 1;
    cancel.camera.displayFallbackItem = zoom;
    cancel.menu(zoom);
    cancel.frame();
    cancel.tap(ACT_CONFIRM);
    cancel.tap(ACT_NAV_UP);
    cancel.tap(ACT_CONFIRM);
    cancel.camera.options[zoom] = -1;
    require(cancel.app.model().readOption(zoom) == 0, "fixture reproduces the RAW Optical display fallback");
    cancel.clock.time += 250;
    zoomPickerCurrent(cancel.frame(), 0, -1, "display fallback cannot confirm pending Optical");
    cancel.tap(ACT_MENU);
    cancel.frame();
    const int cancelledReads = cancel.camera.confirmationReads;
    cancel.camera.revealDelay = -1;
    cancel.clock.time += 150000;
    cancel.frame();
    require(cancel.camera.confirmationReads == cancelledReads, "Back stops checking a pending write");
    cancel.tap(ACT_CONFIRM);
    zoomPickerCurrent(cancel.frame(), 0, 0, "reopening preserves the RAW Optical display fallback");
    cancel.tap(ACT_BACK);
    cancel.frame();
    cancel.camera.revealDelay = 900;
    cancel.tap(ACT_CONFIRM);
    zoomPickerCurrent(cancel.frame(), 0, 0, "late restored Optical 03/01 refreshes the warm row after cancel");
    require(cancel.camera.calls == 1 && cancel.camera.confirmationReads == cancelledReads + 2,
            "unverified fallback does not clear the pending row's next strict check");

    Fixture grey(assets, path);
    armDelayedEnum(grey, zoom, 500);
    grey.menu(zoom);
    grey.frame();
    grey.tap(ACT_CONFIRM);
    grey.tap(ACT_NAV_DOWN);
    grey.tap(ACT_CONFIRM);
    grey.camera.optionAvailability[zoom][1] = AV_GREYED;
    grey.clock.time += 5100;
    zoomPickerCurrent(grey.frame(), 1, 1, "a matching but newly grey option does not auto-close");
    require(grey.camera.calls == 1 && grey.camera.confirmationReads == 1,
            "last sample during the idle grace period does not retry a now-unavailable write");
}

void pendingEnumOwnership() {
    const int item = menuItemIndex("release-wo-lens");
    for (const auto event : {ACT_RETURN_TO_SHOOTING, ACT_NONE}) {
        Fixture f(nullptr, nullptr);
        armDelayedEnum(f, item, 1000);
        f.menu(item);
        f.frame();
        f.tap(ACT_CONFIRM);
        f.tap(ACT_NAV_DOWN);
        f.tap(ACT_CONFIRM);
        if (event == ACT_NONE) f.camera.stockOpen = true;
        else f.tap(event);
        f.clock.time += 1200;
        f.frame();
        require(f.camera.calls == 1 && f.camera.confirmationReads == 0,
                "no pending read after half-press return or native ownership");
    }

    for (bool reopen : {false, true}) {
        std::vector<RawKey> keys(12, RawKey(0, 0, EV_NONE));
        keys.emplace_back(RAW_CONFIRM, 1);
        keys.insert(keys.end(), 15, RawKey(0, 0, EV_NONE));
        keys.emplace_back(RAW_CONFIRM, 1);
        keys.emplace_back(RAW_CONFIRM, 2);
        keys.emplace_back(RAW_CONFIRM, 0);
        if (reopen) {
            keys.emplace_back(RAW_CONFIRM, 1);
            keys.emplace_back(RAW_CONFIRM, 0);
        }
        RawPickerInput input(keys.data(), static_cast<int>(keys.size()));
        Fixture f(nullptr, nullptr, nullptr, &input);
        f.camera.options[item] = 0;
        armDelayedEnum(f, item, 430);
        input.clock = &f.clock;
        f.menu(item);
        f.frame();
        f.tap(ACT_CONFIRM);
        f.tap(ACT_NAV_DOWN);
        f.frame();
        f.app.run();
        require(f.camera.calls == 1 && f.camera.lastItem == item && f.camera.lastOption == 1 &&
                f.camera.confirmationReads > 0 && f.camera.handoffs == 0,
                "pending group checks live option in the warm normal run and issues one apply");
        Fixture expected(nullptr, nullptr);
        expected.camera.options[item] = 1;
        expected.menu(item);
        expected.frame();
        if (reopen) expected.tap(ACT_CONFIRM);
        require(f.capture("").rgb == expected.frame().rgb,
                "only a fresh Confirm after release can reopen a successfully changed enum");
    }
}

void disabledMenuOption(const char *assets, const char *path) {
    Fixture f(assets, path);
    const int item = menuItemIndex("iso");
    f.camera.optionAvailability[item][1] = AV_HIDDEN;
    f.camera.optionAvailability[item][2] = AV_GREYED;
    f.menu(item);
    const Frame menu = f.frame();
    f.tap(ACT_CONFIRM);
    const Frame first = f.frame();
    f.tap(ACT_NAV_DOWN);
    const Frame moved = f.frame("menu-iso-skipped");
    require(first.rgb != moved.rgb && f.camera.calls == 0, "menu scroll stages selection");
    f.tap(ACT_CONFIRM);
    require(f.camera.calls == 1 && f.camera.lastItem == item && f.camera.lastOption == 3,
            "menu applies the next available option");
    require(f.frame().rgb != moved.rgb && !std::strcmp(f.app.topTitle(), "MENU"),
            "menu remains focused on the parent screen");
    f.tap(ACT_RETURN_TO_SHOOTING);
    require(!std::strcmp(f.app.topTitle(), "SHOOTING") && f.frame().rgb != menu.rgb,
            "return-to-shooting clears the menu stack");
}

class TestWifi : public Wifi {
public:
    const char *ssid = "LONG-SAVED-NETWORK-FOR-LEFT-RAIL";
    bool enabled() override { return true; }
    void setEnabled(bool) override {}
    int mode() override { return WM_STA; }
    void setMode(int) override {}
    bool beginScan() override { return true; }
    bool scanning() override { return false; }
    int scanResults(WifiNetwork *, int) override { return 0; }
    bool connect(const char *target, const char *) override {
        ++connectCalls;
        require(std::strcmp(target, ssid) == 0, "Wi-Fi connects to selected SSID");
        return true;
    }
    void disconnect() override {}
    int savedCount() override { return 1; }
    bool savedAt(int index, char out[33], bool *secured) override {
        if (index != 0) return false;
        std::snprintf(out, 33, "%s", ssid);
        *secured = true;
        return true;
    }
    bool forget(const char *) override { ++forgetCalls; return true; }
    bool startAp(const char *, const char *) override { return false; }
    void stopAp() override {}
    void status(WifiStatusInfo *out) override {
        *out = WifiStatusInfo{};
        out->state = WS_IDLE;
        out->mode = WM_STA;
    }

    int connectCalls = 0;
    int forgetCalls = 0;
};

void utilityPickers(const char *assets, const char *path) {
    {
        Fixture f(assets, path);
        f.app.pushScreen(createKeyConfigScreen());
        const ShootFunc current = shootKeymap().func(SK_UP);
        const Frame keys = f.frame();
        f.tap(ACT_NAV_RIGHT);
        const Frame picker = f.frame("key-configuration");
        const Rect focus = leftPicker(keys, picker, "custom key picker", false);
        require(hasLabelInk(picker, focus), "key picker shows its current assignment");
        f.tap(ACT_NAV_DOWN);
        f.tap(ACT_NAV_LEFT);
        expectCancel(f, keys, "key picker Left");
        require(shootKeymap().func(SK_UP) == current, "cancelling leaves the key assignment");
        f.tap(ACT_CONFIRM);
        f.tap(ACT_NAV_DOWN);
        f.tap(ACT_NAV_RIGHT);
        require(shootKeymap().func(SK_UP) == static_cast<ShootFunc>((current + 1) % SF_COUNT),
                "key picker preserves Right confirmation");
    }
    {
        TestWifi wifi;
        Fixture f(assets, path, &wifi);
        f.app.pushScreen(createWifiScreen(WP_SAVED));
        const Frame saved = f.frame();
        f.tap(ACT_CONFIRM);
        const Frame picker = f.frame("wifi-network-options");
        const Rect focus = leftPicker(saved, picker, "Wi-Fi network options", false);
        require(hasLabelInk(picker, focus), "Wi-Fi options show readable actions");
        f.tap(ACT_NAV_DOWN);
        f.tap(ACT_MENU);
        require(wifi.connectCalls == 0 && wifi.forgetCalls == 0, "cancelling doesn't change Wi-Fi");
        expectCancel(f, saved, "Wi-Fi options Menu");
        f.tap(ACT_CONFIRM);
        f.tap(ACT_CONFIRM);
        require(wifi.connectCalls == 1 && wifi.forgetCalls == 0, "confirm connects to the right network");
    }
}

void run(const char *assets, const char *path) {
    component(assets, path);
    fnGrid(assets, path);
    fnPickers(assets, path);
    directPickers(assets, path);
    shootingDisabled(assets, path);
    nativeChoiceAvailability(assets, path);
    pickerSnapshot(assets);
    styleHandoff(assets, path);
    directDrive(assets, path);
    driveVariants(assets, path, false);
    driveVariants(assets, path, true);
    fnDriveAvailability(assets, path);
    menuPickers(assets, path);
    menuScroll(assets, path);
    namedMenuPickers(assets, path);
    pendingZoomSetting(assets, path);
    disabledMenuOption(assets, path);
    utilityPickers(assets, path);
}

} // namespace

int main(int argc, char **argv) {
    const char *path = argc > 2 ? argv[2] : nullptr;
    run(nullptr, path);
    if (argc > 1) run(argv[1], path);
    rawMenuPickers();
    heldFnGrid();
    fnOpenerEdges();
    driveOpenerEdges();
    nativeFocusInput();
    pendingFocus();
    pendingFocusSnapshots();
    pendingEnumOwnership();
    asciiMenuLabels();
    std::puts("PASS left picker composition and dispatch");
}
