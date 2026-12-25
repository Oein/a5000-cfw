// Link with the host uicore library and its public includes.
#include "uicore/app.h"
#include "uicore/keymap_shoot.h"
#include "uicore/screen.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <vector>

using namespace uicore;

namespace {
const unsigned c1Down = (1u << SK_C1) | (1u << SK_DOWN);
const unsigned others = (1u << SK_LEFT) | (1u << SK_RIGHT) | (1u << SK_CENTER);
const Binding keys[] = {{103, CTX_GLOBAL, ACT_NAV_UP}, {108, CTX_GLOBAL, ACT_NAV_DOWN},
                        {105, CTX_GLOBAL, ACT_NAV_LEFT}, {106, CTX_GLOBAL, ACT_NAV_RIGHT},
                        {232, CTX_GLOBAL, ACT_CONFIRM}, {595, CTX_SHOOTING, ACT_CUSTOM_1},
                        {514, CTX_GLOBAL, ACT_MENU}, {516, CTX_SHOOTING, ACT_SHUTTER_HALF}};
int failures = 0;

void check(const char *name, bool passed) {
    std::printf("%s %s\n", passed ? "PASS" : "FAIL", name);
    failures += !passed;
}

struct Saved : ShootKeymapStore {
    const char *text;
    explicit Saved(const char *text) : text(text) {}
    bool read(char *out, int size) override { std::snprintf(out, size, "%s", text); return true; }
    bool write(const char *) override { return false; }
};

struct Camera : CameraControl {
    CameraState state;
    ItemAvail shootMode = AV_OK;
    int modeResult = SA_DONE;
    int actions = 0;
    int otherActions = 0;

    Camera() {
        state.has[SET_EXPOSURE_MODE] = true;
        state.v[SET_EXPOSURE_MODE] = 16;
        state.has[SET_DRIVE] = true;
        state.v[SET_DRIVE] = 0;
        state.nativeModePickerKeys = c1Down;
        state.nativeShootingKeys = c1Down | others;
    }
    bool connect() override { return true; }
    void disconnect() override {}
    bool connected() const override { return true; }
    bool dryrun() const override { return false; }
    int readInfo(int *, int *, int) override { return 0; }
    bool readState(CameraState *out) override { *out = state; return true; }
    int itemAvail(int item, int) override { return item == menuItemIndex("shoot-mode") ? shootMode : AV_OK; }
    int systemAction(int kind, const char *arg) override {
        if (kind == SYS_STOCK_ITEM && arg && !std::strcmp(arg, "193")) {
            ++actions;
            return modeResult;
        }
        ++otherActions;
        return SA_DONE;
    }
};

struct Step {
    EventKind kind;
    int raw, value;
    unsigned expectedMask;
    bool expectedDown;
    Step(int raw, int value, unsigned mask, bool down = false)
        : kind(raw ? EV_KEY : EV_NONE), raw(raw), value(value), expectedMask(mask), expectedDown(down) {}
    Step(EventKind kind, unsigned mask, bool down = false)
        : kind(kind), raw(0), value(0), expectedMask(mask), expectedDown(down) {}
};

struct Script : Input, Clock {
    std::vector<Step> steps;
    std::size_t i = 0;
    unsigned mask = 0;
    bool downOpensModeDial = false;
    long now = 1000;
    bool masksMatch = true;

    explicit Script(std::initializer_list<Step> events) : steps(events) {}
    bool init() override { return true; }
    void shutdown() override {}
    long nowMs() override { return now; }
    void setNativeShootingKeys(unsigned next, bool downs) override {
        mask = next;
        downOpensModeDial = downs;
    }
    int poll(InputEvent *out, int, int waitMs) override {
        now += waitMs > 40 ? waitMs : 40;
        if (i == steps.size()) {
            out->kind = EV_QUIT;
            return 1;
        }
        const Step step = steps[i++];
        masksMatch &= mask == step.expectedMask && downOpensModeDial == step.expectedDown;
        if (mask != step.expectedMask || downOpensModeDial != step.expectedDown)
            std::printf("  step %zu: mask %u/%u, Down %d/%d\n", i, mask, step.expectedMask,
                        downOpensModeDial, step.expectedDown);
        out->kind = step.kind;
        out->raw = step.raw;
        out->value = step.value;
        return 1;
    }
};

void run(const char *name, Camera &camera, Script &input, int expectedActions, const char *saved = "") {
    Saved preferences(saved);
    Platform platform = {};
    platform.input = &input;
    platform.clock = &input;
    platform.camera = &camera;
    platform.keymapStore = &preferences;
    platform.bindings = keys;
    platform.bindingCount = sizeof keys / sizeof keys[0];
    Options opts = {};
    opts.frameMs = 40;
    App app;
    if (!app.init(opts, platform) || !app.model().refresh()) {
        check(name, false);
        return;
    }
    app.run();
    if (!input.masksMatch || camera.actions != expectedActions || camera.otherActions)
        std::printf("  mask match %d, Shooting Mode requests %d, other requests %d\n",
                    input.masksMatch, camera.actions, camera.otherActions);
    check(name, input.masksMatch && camera.actions == expectedActions && camera.otherActions == 0);
}
} // namespace

int main() {
    {
        Camera camera;
        Script keys{{595, 1, others, true}, {595, 2, others, true}, {595, 0, others, true},
                    {108, 1, others, true}, {108, 2, others, true}, {108, 0, others, true}};
        run("C and Down send one native mode request per gesture, others retain native routing", camera, keys, 2);
    }
    {
        Camera camera;
        Script keys{{103, 1, others, true}, {108, 1, 0}, {595, 1, 0}, {514, 1, 0},
                    {0, 0, others, true}};
        run("Fn owns the assigned keys until it closes", camera, keys, 0);
    }
    {
        Camera camera;
        const unsigned active = others & ~(1u << SK_LEFT);
        Script keys{{105, 1, active, true}, {106, 1, 0}, {108, 1, 0}, {595, 1, 0},
                    {514, 1, 0}, {0, 0, active, true}};
        run("the Drive and self-timer picker keeps its direction keys", camera, keys, 0, "left drive-picker\n");
    }
    {
        Camera camera;
        const unsigned active = others & ~(1u << SK_RIGHT);
        Script keys{{595, 1, active}, {108, 1, active}, {514, 1, 0},
                       {106, 1, active}, {516, 1, 0}, {516, 0, active}};
        run("saved DISP, Down exposure and Right ISO retain priority and can exit", camera, keys, 0,
            "c1 disp\ndown exposure-control\nright iso-picker\n");
    }
    {
        Camera camera;
        camera.state.nativeModePickerKeys = 0;
        Script keys{{0, 0, others | c1Down}};
        run("other native C and Down assignments stay with the physical hook", camera, keys, 0);
    }
    {
        Camera camera;
        camera.state.modeMark = MODE_MARK_PANORAMA;
        Script keys{{108, 1, others, true}};
        run("an eligible panorama shooting screen can open the assigned mode picker", camera, keys, 1);
    }
    {
        Camera camera;
        camera.state.settingsSyncPending = true;
        Script keys{{595, 1, 0}, {108, 1, 0}, {514, 1, 0}};
        run("pending settings synchronization keeps native key dispatch inactive", camera, keys, 0);
    }
    {
        Camera camera;
        camera.state.modeMark = MODE_MARK_MOVIE;
        camera.state.movieState = MOVIE_REC;
        camera.shootMode = AV_GREYED;
        Script keys{{595, 1, others, true}, {108, 1, others, true}};
        run("stock Shooting Mode availability still governs the remap during recording", camera, keys, 0);
    }
    {
        Camera camera;
        const unsigned active = others & ~(1u << SK_LEFT);
        Script keys{{105, 1, active, true}, {105, 1, 0}, {105, 2, 0},
                    {514, 1, 0}, {514, 0, active, true}, {105, 1, active, true}, {105, 2, active, true},
                    {105, 0, active, true}, {105, 1, active, true}, {595, 1, 0}, {595, 0, 0},
                    {EV_RETURN_TO_SHOOTING, 0}, {595, 1, active, true}, {595, 0, active, true},
                    {0, 0, active, true}};
        run("held Left does not reopen Fn after Menu closes it, and Half restores the C assignment",
            camera, keys, 1, "left stock-fn\n");
    }
    {
        Camera camera;
        camera.modeResult = SA_NOT_AVAILABLE;
        Script keys{{595, 1, others, true}, {595, 0, others, true},
                    {108, 1, others, true}, {108, 0, others, true},
                    {514, 1, others, true}, {EV_RETURN_TO_SHOOTING, 0},
                    {595, 1, others, true}, {595, 0, others, true}};
        run("native refusal, Menu exit and Half restore independent C and Down gestures", camera, keys, 3);
    }
    return failures != 0;
}
