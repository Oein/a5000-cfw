// Start the gallery and apply a queued zoom from one physical-key batch.
#include "uicore/app.h"
#include "zoom_keys.h"
#include <cstdio>
#include <cstring>

using namespace uicore;

static int failures;
static void check(bool ok, const char *name) {
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    failures += !ok;
}

struct TestInput : Input, Clock {
    TestInput(bool closeBeforeZoom, bool exitWhileHeld)
      : closeBeforeZoom(closeBeforeZoom), exitWhileHeld(exitWhileHeld), ownsZoom(false), now(5), stage(0) {}

    const bool closeBeforeZoom;
    const bool exitWhileHeld;
    bool ownsZoom;
    long now;
    int stage;

    bool init() { return true; }
    void shutdown() {}
    long nowMs() { return now; }
    void setZoomKeys(bool owns, bool, bool) { ownsZoom = owns; }

    static void event(InputEvent *out, EventKind kind, int raw, int value) {
        out->kind = kind;
        out->raw = raw;
        out->value = value;
    }

    int poll(InputEvent *out, int, int wait) {
        now += wait + 10;
        if (stage++ == 0) {
            int n = 0;
            event(out + n++, EV_KEY, 207, 1);
            if (closeBeforeZoom) event(out + n++, EV_KEY, 207, 1);
            event(out + n++, EV_GALLERY_ZOOM, 610, 1);
            if (!exitWhileHeld) event(out + n++, EV_GALLERY_ZOOM, 610, 0);
            return n;
        }
        if (stage == 2 && exitWhileHeld) {
            event(out, EV_KEY, 207, 1);
            event(out + 1, EV_GALLERY_ZOOM, 610, 0);
            return 2;
        }
        event(out, EV_QUIT, 0, 0);
        return 1;
    }
};

struct TestMedia : Media {
    explicit TestMedia(TestInput &source) : input(source), refreshedWithOwner(false) {}
    TestInput &input;
    bool refreshedWithOwner;
    int count() { return 1; }
    bool info(int, MediaEntry *e) {
        std::memset(e, 0, sizeof *e);
        return true;
    }
    bool load(int, int, int, bool, MediaImage *) { return false; }
    void release(MediaImage *) {}
    void refresh() {
        refreshedWithOwner = input.ownsZoom;
        input.now += 12000;
    }
};

static void appScenario(bool closeBeforeZoom, bool exitWhileHeld, const char *name) {
    static const Binding bindings[] = {
        {207, CTX_GLOBAL, ACT_PLAYBACK}, {610, CTX_GLOBAL, ACT_ZOOM_T}
    };
    TestInput input(closeBeforeZoom, exitWhileHeld);
    TestMedia media(input);
    Platform platform = {};
    platform.input = &input;
    platform.media = &media;
    platform.clock = &input;
    platform.bindings = bindings;
    platform.bindingCount = 2;
    Options options = {};
    options.frameMs = 66;
    App app;
    app.init(options, platform);
    app.run();
    const bool remainsInGallery = !closeBeforeZoom && !exitWhileHeld;
    int zoomPresses = 0;
    int zoomReleases = 0;
    for (int i = 0; i < app.actionLogCount(); ++i) {
        const ActionLog &event = app.actionLog()[i];
        if (event.action == ACT_ZOOM_T) {
            if (event.value) ++zoomPresses;
            else ++zoomReleases;
        }
    }
    check(input.ownsZoom == remainsInGallery && media.refreshedWithOwner &&
          zoomPresses == !closeBeforeZoom && zoomReleases == remainsInGallery, name);
}

int main() {
    ZoomKeys routing = {};
    check(routing.owner(1) == ZoomKeys::NATIVE, "start routes zoom to native");
    routing.publish(ZoomKeys::SHOOTING, false);
    routing.play(10);
    check(routing.owner(11) == ZoomKeys::PROMISED, "accepted PLAY reserves fast zoom");
    routing.play(12);
    check(routing.owner(13) == ZoomKeys::SHOOTING, "second PLAY cancels an unhandled open request");
    routing.play(15);
    routing.publish(ZoomKeys::SHOOTING, false);
    check(routing.owner(20) == ZoomKeys::PROMISED, "unrelated shooting action retains queued PLAY");
    routing.publish(ZoomKeys::SHOOTING, true);
    check(routing.owner(21) == ZoomKeys::SHOOTING, "declined opening returns zoom to native");
    routing.play(25);
    check(routing.owner(25 + ZoomKeys::PLAY_TIMEOUT_MS) == ZoomKeys::SHOOTING, "lost PLAY reservation expires");
    routing.play(30 + ZoomKeys::PLAY_TIMEOUT_MS);
    routing.cancelPlay();
    check(routing.owner(31 + ZoomKeys::PLAY_TIMEOUT_MS) == ZoomKeys::SHOOTING, "queue overrun or handoff cancels reservation");
    routing.publish(ZoomKeys::OWNED, true);
    check(routing.owner(99) == ZoomKeys::OWNED, "committed screen owns zoom");
    appScenario(false, false, "PLAY and zoom pair in the same poll, with blocking refresh");
    appScenario(true, false, "two PLAY presses exit and discard later gallery zoom");
    appScenario(false, true, "release after gallery exit does not zoom shooting");
    return failures != 0;
}
