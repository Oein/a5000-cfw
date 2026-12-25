// Compile with -I uicore/include and link with uicore/build/host/libuicore.a.
#include "uicore/app.h"
#include "uicore/screen.h"
#include <cassert>
#include <cstdio>
#include <cstring>
using namespace uicore;

static bool stopping;
static int panel_ticks;
static bool terminalRequested() { return stopping; }
static void servicePanel(App &) { ++panel_ticks; }

struct TestInput : Input, Clock {
    TestInput(bool stop) : whenPolled(stop), polls(0), time(1000) {}
    bool init() { return true; }
    void shutdown() {}
    int poll(InputEvent *out, int, int wait) {
        ++polls;
        time += wait;
        stopping = whenPolled;
        out->kind = whenPolled ? EV_RETURN_TO_SHOOTING : EV_QUIT;
        return 1;
    }
    long nowMs() { return time; }
    bool whenPolled;
    int polls;
    long time;
};

struct TestDisplay : Display {
    TestDisplay() : presents(0), shutdowns(0) {}
    bool init() { return true; }
    void present(const Canvas &, const Rect &) { ++presents; }
    void shutdown() { ++shutdowns; }
    const char *name() const { return "host fixture"; }
    int presents, shutdowns;
};

struct TestCamera : CameraControl {
    TestCamera() : reads(0), disconnects(0) {}
    bool connect() { return true; }
    void disconnect() { ++disconnects; }
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *) { ++reads; return false; }
    int reads, disconnects;
};

struct PendingMedia : Media {
    PendingMedia() : requested(0), drains(0), loading(false) {}
    int count() { return 1; }
    bool info(int i, MediaEntry *entry) {
        assert(i == 0);
        memset(entry, 0, sizeof *entry);
        entry->folderNo = 101;
        entry->fileNo = 1;
        strcpy(entry->name, "_DSC0001.JPG");
        return true;
    }
    bool load(int, int, int, bool, MediaImage *) { return false; }
    void release(MediaImage *) {}
    PreviewState preview(int, int, int, bool, MediaImage *) {
        ++requested;
        loading = true;
        return PREVIEW_LOADING;
    }
    void cancelPreview(bool wait) {
        if (wait && loading) { ++drains; loading = false; }
    }
    int requested, drains;
    bool loading;
};

static void run_terminal_case(bool gallery) {
    stopping = false;
    panel_ticks = 0;
    TestInput input(true);
    TestDisplay display;
    TestCamera camera;
    PendingMedia media;
    Platform platform = Platform();
    platform.input = &input;
    platform.clock = &input;
    platform.display = &display;
    platform.camera = &camera;
    platform.media = &media;
    Options options = Options();
    options.frameMs = 66;
    {
        App app;
        assert(app.init(options, platform));
        if (gallery) {
            Screen *screen = createPlaybackScreen();
            app.pushScreen(screen);
            app.injectAction(ACT_CONFIRM, 1);
            screen->draw(app.canvas(), app);
            assert(media.requested == 1 && media.loading);
        }
        const int actions = app.actionLogCount();
        assert(app.run(servicePanel, terminalRequested) == 0);
        assert(input.polls == 1 && stopping && app.actionLogCount() == actions);
        assert(!panel_ticks && !camera.reads && !display.presents);
        assert(!camera.disconnects && !display.shutdowns);
    }
    assert(!media.loading && media.drains == (gallery ? 1 : 0));
    puts(gallery ? "PASS terminal gallery stop drops queued input and drains pending preview on teardown"
                 : "PASS terminal shooting stop drops queued input and leaves native display and camera to UPM");
}

int main() {
    run_terminal_case(true);
    run_terminal_case(false);
    stopping = false;
    TestInput input(false);
    TestDisplay display;
    TestCamera camera;
    Platform platform = Platform();
    platform.input = &input;
    platform.clock = &input;
    platform.display = &display;
    platform.camera = &camera;
    Options options = Options();
    options.frameMs = 66;
    App app;
    assert(app.init(options, platform));
    assert(app.run() == 0);
    assert(input.polls == 1 && display.shutdowns == 1 && camera.disconnects == 1);
    puts("PASS ordinary quit still shuts down its display and disconnects its camera");
    return 0;
}
