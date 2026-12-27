// Functions assigned in the camera's Custom Key Settings: each one opens a screen of ours.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/custom_keys.h"
#include "uicore/menu_gen.h"
#include "uicore/platform.h"
#include "uicore/screen.h"
#include <cstdio>
#include <cstring>
#include <string>

using namespace uicore;

struct TestClock : Clock { long t; TestClock() : t(1000) {} long nowMs() { return t += 200; } };
struct TestCamera : CameraControl {
    unsigned char key[8]; int stock; std::string focus; int lockOn;
    TestCamera() : stock(0), lockOn(0) { memset(key, 0, sizeof key); }
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *s) {
        *s = CameraState(); s->valid = true; s->has[SET_EXPOSURE_MODE] = true; s->v[SET_EXPOSURE_MODE] = 16;
        s->nativeModePickerKeys = 1u << SK_CENTER; memcpy(s->customKey, key, sizeof key); return true;
    }
    int itemAvail(int, int) { return AV_OK; }
    int readSettingOption(int item) { return kMenuItems[item].group == 29 ? lockOn : 0; }
    int systemAction(int kind, const char *arg) { if (kind == SYS_FOCUS_VIEW) focus = arg; else ++stock; return SA_DONE; }
};

static int failures;
static void check(const std::string &what, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", what.c_str()); if (!ok) ++failures; }

int main() {
    // The value ids of the menu rows and of the function table must be the same sets.
    static const struct { const char *row; ShootKey key; } rows[] = {
        { "custom-key-c", SK_C1 }, { "custom-key-center", SK_CENTER }, { "custom-key-left", SK_LEFT },
        { "custom-key-right", SK_RIGHT }, { "custom-key-down", SK_DOWN } };
    for (unsigned r = 0; r < 5; ++r) {
        const MenuItem &row = kMenuItems[menuItemIndex(rows[r].row)];
        bool known = true;
        for (int o = 0; o < row.nOpts; ++o) {
            const CustomKey &f = customKeyAt(customKeyIndex(rows[r].key, row.opts[o].eng));
            if (f.kind == CK_NONE && strcmp(row.opts[o].label, "설정되지 않음")) { printf("  %s: %s\n", rows[r].row, row.opts[o].label); known = false; }
        }
        check(std::string("every option of ") + rows[r].row + " is known", known);
    }
    for (int i = 0;; ++i) {
        const CustomKey &f = customKeyAt(i);
        if (f.kind == CK_NONE) break;
        if (f.item && menuItemIndex(f.item) < 0) check(std::string("menu row ") + f.item, false);
        if (f.kind == CK_STOCK) continue;
        for (int lock = 0; lock < (f.kind == CK_STANDARD ? 2 : 1); ++lock) {
            TestClock clk; TestCamera cam; cam.key[SK_CENTER] = i; cam.lockOn = lock;
            Platform plat = Platform(); plat.camera = &cam; plat.clock = &clk;
            App app; app.init(Options(), plat); app.model().refresh();
            static Canvas plain, after;
            Screen *shooting = createShootingScreen();
            app.pushScreen(shooting);
            shooting->draw(plain, app);
            app.injectAction(ACT_CONFIRM, 1); app.injectAction(ACT_CONFIRM, 0);
            shooting->draw(after, app);
            const bool ours = strcmp(app.topTitle(), "SHOOTING") || !cam.focus.empty() ||
                              memcmp(plain.pixels(), after.pixels(), PANEL_W * PANEL_H * 4);
            if (f.kind == CK_STANDARD) check("standard follows Lock-on AF", lock == !strcmp(app.topTitle(), "LOCK-ON"));
            check(std::string(f.item ? f.item : "standard") + " -> " + app.topTitle() + " " + cam.focus, ours && !cam.stock);
        }
    }
    return failures ? 1 : 0;
}
