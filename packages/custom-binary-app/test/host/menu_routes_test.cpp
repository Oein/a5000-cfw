/* From uicore, run make TARGET=host, then:
 *   g++ -std=c++11 -fno-rtti -fno-exceptions -Iinclude ../test/host/menu_routes_test.cpp \
 *       build/host/libuicore.a -o /tmp/menu_routes_test
 *   /tmp/menu_routes_test [assets-directory]
 * Uses the real menu and App dispatch with an inert camera adapter.
 */
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/menu_gen.h"
#include "uicore/screen.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace uicore;

namespace {

struct Route {
    const char *key;
    int stock;
    int group;
};

const Route routes[] = {
    {"send-smartphone", 56, 173}, {"send-computer", 57, 174},
    {"view-on-tv", 58, 175},      {"nfc", 59, 213},
    {"wps-push", 61, 162},        {"access-point", 62, 164},
    {"device-name", 63, 163},     {"mac-address", 64, 161},
    {"ssid-pw-reset", 65, 165},   {"network-reset", 66, 166},
    {"app-list", 67, 211},        {"introduction", 68, 212},
};

int failures = 0;

bool check(bool ok, const Route &route, const char *step) {
    if (!ok) {
        std::fprintf(stderr, "FAIL S%02d %s: %s\n", route.stock, route.key, step);
        ++failures;
    }
    return ok;
}

struct MockCamera : CameraControl {
    int disabledItem = -1, generation = 0, preparations = 0, writes = 0;
    int action = -1, calls = 0, result = SA_NOT_AVAILABLE;
    CardSession cardSession = CARD_NONE;
    std::string argument;
    bool handedOff = false;

    bool connect() override { return true; }
    void disconnect() override {}
    bool connected() const override { return true; }
    bool dryrun() const override { return false; }
    int readInfo(int *, int *, int) override { return 0; }
    bool readState(CameraState *out) override {
        *out = CameraState();
        out->cardSession = cardSession;
        return true;
    }
    int applySetting(int, int) override { ++writes; return 0; }
    int itemAvail(int item, int) override { return item == disabledItem ? AV_GREYED : AV_OK; }
    int menuPrepGen() override { return generation; }
    void menuOpened() override { ++preparations; }
    bool stockScreenOpen() override { return handedOff; }
    int systemAction(int kind, const char *arg) override {
        ++calls;
        action = kind;
        argument = arg ? arg : "";
        handedOff = result == SA_DONE;
        return result;
    }

    void setDisabled(int item) {
        disabledItem = item;
        ++generation;
    }

    bool matches(const Route &route, int count) const {
        return action == SYS_STOCK_ITEM && argument == std::to_string(route.group) &&
               calls == count && writes == 0;
    }
};

struct FormatLog : Log {
    bool refused = false;
    void line(const char *text) override {
        if (std::strstr(text, "menu-action: 145 refused: card session")) refused = true;
    }
};

void tap(App &app, const MockCamera &camera, Action action) {
    app.injectAction(action, 1);
    // The mock hand-off keeps further input outside the custom menu until close.
    if (!camera.handedOff) app.injectAction(action, 0);
}

bool selectItem(App &app, const MockCamera &camera, int item) {
    for (int cat = 0; cat < MENU_CATS; ++cat) {
        for (int j = 0; j < kMenuCats[cat].nGroups; ++j) {
            const MenuGroup &group = kMenuGroups[kMenuCats[cat].firstGroup + j];
            if (item < group.first || item >= group.first + group.count) continue;
            for (int i = 0; i < cat; ++i) tap(app, camera, ACT_NAV_DOWN);
            tap(app, camera, ACT_NAV_RIGHT);
            for (int i = 0; i < j; ++i) tap(app, camera, ACT_NAV_DOWN);
            tap(app, camera, ACT_NAV_RIGHT);
            for (int i = group.first; i < item; ++i) tap(app, camera, ACT_NAV_DOWN);
            return true;
        }
    }
    return false;
}

bool isMenu(const App &app) {
    return !std::strcmp(app.topTitle(), "MENU");
}

std::vector<u8> render(Screen *menu, App &app) {
    if (!isMenu(app)) return {};
    Canvas &frame = app.canvas();
    menu->draw(frame, app);
    return std::vector<u8>(frame.pixels(), frame.pixels() + PANEL_W * PANEL_H * 4);
}

void run(const Route &route, const char *assets) {
    const int item = menuItemIndex(route.key);
    if (!check(item >= 0, route, "missing menu item")) return;
    const MenuItem &entry = kMenuItems[item];
    check(entry.stock == route.stock && entry.group == route.group &&
          entry.type == MT_ACTION && entry.route == MR_STOCK_ITEM, route, "catalog route");

    MockCamera camera;
    Platform platform = {};
    platform.camera = &camera;
    Options opts = {};
    opts.assetsDir = assets;
    App app;
    if (!check(app.init(opts, platform) && app.model().refresh(), route, "mock setup")) return;
    if (assets && !check(app.gfx().hasFonts(), route, "supplied font atlases did not load")) return;

    Screen *menu = createMenuScreen();
    app.pushScreen(menu);
    if (!check(selectItem(app, camera, item), route, "row is not in the menu tree")) return;
    const auto selected = render(menu, app);
    if (!check(!selected.empty(), route, "custom menu did not open")) return;
    check(camera.calls == 0 && camera.writes == 0, route, "navigation dispatched an action");

    camera.setDisabled(item);
    const auto disabled = render(menu, app);
    check(!disabled.empty() && disabled != selected, route, "greyed row did not change its drawing");
    tap(app, camera, ACT_CONFIRM);
    check(camera.calls == 0 && camera.writes == 0 && render(menu, app) == disabled,
          route, "Confirm acted on a greyed row");
    camera.setDisabled(-1);
    check(render(menu, app) == selected, route, "availability refresh did not restore the row");

    tap(app, camera, ACT_CONFIRM);
    check(camera.matches(route, 1) && !camera.handedOff && isMenu(app) && render(menu, app) != selected,
          route, "unavailable result did not show a caution after the expected action");
    tap(app, camera, ACT_BACK);
    check(camera.calls == 1 && render(menu, app) == selected,
          route, "Back did not dismiss the caution to the same row");

    camera.result = SA_DONE;
    tap(app, camera, ACT_CONFIRM);
    check(camera.matches(route, 2) && camera.handedOff && isMenu(app),
          route, "mock hand-off lost the menu or used the wrong route");
    const int preparations = camera.preparations;
    camera.handedOff = false;
    ++camera.generation;
    check(render(menu, app) == selected && camera.preparations == preparations + 1,
          route, "mock hand-off close did not refresh and restore the same row");
    tap(app, camera, ACT_MENU);
    check(!std::strcmp(app.topTitle(), "SHOOTING") && camera.matches(route, 2),
          route, "Menu did not return to shooting");
}


void runShootingPicker(const Route &route, const char *assets, int quality) {
    const int item = menuItemIndex(route.key);
    if (!check(item >= 0 && kMenuItems[item].type == MT_ENUM &&
               kMenuItems[item].route == MR_GROUP, route, "host fallback catalog")) return;

    struct PickerCamera : MockCamera {
        int row = -1, value = 1, reads = 0, quality = 0;
        int availability = AV_OK;

        bool readState(CameraState *out) override {
            if (!MockCamera::readState(out)) return false;
            out->has[SET_STORAGE_FMT] = true;
            out->v[SET_STORAGE_FMT] = quality;
            return true;
        }
        int itemAvail(int n, int option) override {
            return n == row && option < 0 ? availability : MockCamera::itemAvail(n, option);
        }
        int readSettingOption(int n) override {
            if (n != row) return -1;
            ++reads;
            return value;
        }
    } camera;
    camera.row = item;
    camera.quality = quality;
    Platform platform = {};
    platform.camera = &camera;
    Options opts = {};
    opts.assetsDir = assets;
    App app;
    if (!check(app.init(opts, platform) && app.model().refresh(), route, "mock setup")) return;
    if (assets && !check(app.gfx().hasFonts(), route, "supplied font atlases did not load")) return;
    Screen *menu = createMenuScreen();
    app.pushScreen(menu);
    if (!check(selectItem(app, camera, item), route, "row is not in the menu tree")) return;
    const auto selected = render(menu, app);
    if (!check(!selected.empty(), route, "custom menu did not render")) return;

    for (int inhibited : { AV_GREYED, AV_HIDDEN }) {
        camera.availability = inhibited;
        ++camera.generation;
        const auto disabled = render(menu, app);
        tap(app, camera, ACT_CONFIRM);
        check(disabled != selected && render(menu, app) == disabled &&
              camera.calls == 0 && camera.writes == 0, route, "inhibited row dispatched an edit");
    }
    camera.availability = AV_OK;
    ++camera.generation;
    check(render(menu, app) == selected, route, "availability did not restore the same row");

    camera.result = SA_NOT_AVAILABLE;
    camera.availability = AV_UNKNOWN;
    tap(app, camera, ACT_CONFIRM);
    const auto refusal = render(menu, app);
    check(camera.matches(route, 1) && refusal != selected && !camera.handedOff,
          route, "failed native preflight did not show the normal refusal");
    camera.availability = AV_OK;
    tap(app, camera, ACT_BACK);
    check(render(menu, app) == selected, route, "Back did not restore the refused row");

    camera.result = SA_DONE;
    tap(app, camera, ACT_CONFIRM);
    check(camera.matches(route, 2) && camera.handedOff && isMenu(app),
          route, "ordinary confirm did not open once without a scalar write");
    const int reads = camera.reads;
    check(render(menu, app) == selected && camera.reads == reads,
          route, "hidden draw consumed the pending refresh during native ownership");
    camera.handedOff = false;
    check(render(menu, app) == selected && camera.reads > reads,
          route, "native cancel did not refresh the retained row");
    tap(app, camera, ACT_CONFIRM);
    check(camera.matches(route, 3) && camera.handedOff, route, "fresh confirm after native cancel was lost");

    camera.value = 0;   // value now reported by the native editor
    camera.handedOff = false;
    const int beforeRefresh = camera.reads;
    const auto refreshed = render(menu, app);
    check((!assets || refreshed != selected) && camera.reads > beforeRefresh &&
          camera.matches(route, 3), route, "returned row did not refresh the camera value");
    app.injectAction(ACT_RETURN_TO_SHOOTING, 1);
    check(!std::strcmp(app.topTitle(), "SHOOTING"), route, "normal return-to-shooting did not close the menu");

    menu = createMenuScreen();
    app.pushScreen(menu);
    if (!check(selectItem(app, camera, item), route, "failed to reopen the ordinary menu row")) return;
    const auto beforeHostPicker = render(menu, app);
    camera.result = SA_UNSUPPORTED;
    tap(app, camera, ACT_CONFIRM);
    check(camera.matches(route, 4) && !camera.handedOff && render(menu, app) != beforeHostPicker,
          route, "unsupported host did not retain the local picker");
    tap(app, camera, ACT_NAV_DOWN);
    tap(app, camera, ACT_MENU);
    check(render(menu, app) == beforeHostPicker && camera.matches(route, 4),
          route, "host picker cancel did not restore the menu without a write");
}

bool showsEndCardSession(App &app, const std::vector<u8> &frame) {
    if (frame.empty()) return false;
    // Match the visible confirmation line independently of the cursor state.
    const int x = LX(141 + 31);
    const int baseline = (PANEL_H - 236) / 2 + 80;
    const int top = baseline - app.gfx().fontAscent(GF_UI_24);
    const int right = LX(711 - 20);
    Canvas expected;
    expected.clear(rgba(0x20, 0x22, 0x26, 255));
    app.gfx().text(expected, GF_UI_24, x, baseline, "카드 세션을 종료합니다.",
                   rgba(0xb9, 0xbc, 0xc0, 255), false);
    for (int y = top; y < baseline + 3; ++y) {
        const int offset = (y * PANEL_W + x) * 4;
        if (std::memcmp(frame.data() + offset, expected.pixels() + offset, (right - x) * 4))
            return false;
    }
    return true;
}

void runFormatCardSession(CardSession state, const char *assets) {
    const Route route = {"format", 93, 145};
    const int item = menuItemIndex(route.key);
    if (!check(item >= 0 && kMenuItems[item].stock == route.stock &&
               kMenuItems[item].group == route.group, route, "Format route")) return;

    FormatLog log;
    MockCamera camera;
    camera.cardSession = state;
    Platform platform = {};
    platform.camera = &camera;
    platform.log = &log;
    Options opts = {};
    opts.assetsDir = assets;
    App app;
    if (!check(app.init(opts, platform) && app.model().refresh(), route, "mock setup")) return;

    Screen *menu = createMenuScreen();
    app.pushScreen(menu);
    if (!check(selectItem(app, camera, item), route, "Format row is not in the menu")) return;
    const auto selected = render(menu, app);
    tap(app, camera, ACT_CONFIRM);
    const auto modal = render(menu, app);
    check(!selected.empty() && !modal.empty() && modal != selected &&
          camera.calls == 0 && camera.writes == 0, route, "Format guard did not open locally");
    if (state == CARD_UP) {
        check(showsEndCardSession(app, modal) && !log.refused,
              route, "UP did not show the End Card Session confirmation");
    } else {
        check(log.refused, route, state == CARD_AWAY ? "AWAY did not refuse Format" :
                                                     "LATCHED did not refuse Format");
    }

    tap(app, camera, ACT_CONFIRM);
    check(render(menu, app) == selected && camera.calls == 0 && camera.writes == 0,
          route, "Cancel or refusal acknowledgement did not restore the same row without a request");
    tap(app, camera, ACT_MENU);
    check(!std::strcmp(app.topTitle(), "SHOOTING") && camera.calls == 0 && camera.writes == 0,
          route, "Menu did not return to shooting after the Format guard");
}

} // namespace

int main(int argc, char **argv) {
    const char *assets = argc > 1 ? argv[1] : nullptr;
    for (const Route &route : routes) run(route, assets);
    for (const Route &route : {Route{"lock-on-af", 25, 29}, Route{"soft-skin", 27, 32}}) {
        runShootingPicker(route, assets, 0);   // JPEG availability is supplied by the camera
        runShootingPicker(route, assets, 1);   // RAW uses the same provider gates
    }
    for (CardSession state : {CARD_UP, CARD_AWAY, CARD_LATCHED})
        runFormatCardSession(state, assets);
    if (!failures)
        std::printf("PASS 12 menu routes, S25/S27 native entry and fallback, and 3 S93 card-session cases (%s)\n",
                    assets ? "with font atlases" : "fallback font");
    return failures ? 1 : 0;
}
