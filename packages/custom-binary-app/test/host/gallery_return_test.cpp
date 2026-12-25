// cd uicore && make TARGET=host && g++ -std=c++11 -O1 -fno-rtti -fno-exceptions -Iinclude \
//   ../test/host/gallery_return_test.cpp build/host/libuicore.a -o /tmp/gallery_return && /tmp/gallery_return
// The gallery stays open below a stock player (docs/RE/playback/0003): nothing is loaded while the stock screen is
// open, the card is read again when it closes, the same file is selected, a deleted file leaves the selection in
// range, and a return to shooting still closes the gallery.
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/screen.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
using namespace uicore;

static int failures = 0;
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", name); failures += !ok; }

struct TestClock : Clock { long t; TestClock() : t(1000) {} long nowMs() { return t; } };

struct TestMedia : Media {
    std::vector<int> card, list;         // file numbers on the card, and as last read; oldest first
    int loads, held, refreshes;
    bool still, paused;
    int requested, requests, drains;
    TestMedia() : loads(0), held(0), refreshes(0), still(false), paused(false), requested(-1), requests(0), drains(0) { for (int i = 1; i <= 5; i++) card.push_back(i); list = card; }
    int  count() { return (int)list.size(); }
    bool info(int i, MediaEntry *e) {
        if (i < 0 || i >= count()) return false;
        memset(e, 0, sizeof *e);
        e->folderNo = 100; e->fileNo = list[i]; e->w = 1920; e->h = 1080; e->movie = !still;
        snprintf(e->name, sizeof e->name, "MAH%05d.MP4", list[i]);
        snprintf(e->folder, sizeof e->folder, "100ANV01");
        return true;
    }
    bool load(int, int, int, bool, MediaImage *out) {
        loads++; held++;
        out->w = out->h = 16; out->px = (u8 *)calloc(16 * 16, 4);
        return true;
    }
    PreviewState preview(int i, int w, int h, bool thumb, MediaImage *out) {
        requested = i;
        requests++;
        if (paused) return PREVIEW_LOADING;
        return Media::preview(i, w, h, thumb, out);
    }
    void cancelPreview(bool wait) { if (wait) drains++; }
    void release(MediaImage *im) { if (im->px) { free(im->px); im->px = 0; held--; } }
    void refresh() { refreshes++; list = card; }
    bool stockPosition(int i, int, int *g, int *n) { *g = 1; *n = i + 1; return true; }
};

struct TestCamera : CameraControl {
    bool open; int result, actions; char arg[64];
    TestCamera() : open(false), result(SA_DONE), actions(0) { arg[0] = 0; }
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int  readInfo(int *, int *, int) { return 0; }
    int  systemAction(int, const char *a) {
        actions++; snprintf(arg, sizeof arg, "%s", a ? a : "");
        if (result == SA_DONE) open = true;
        return result;
    }
    bool stockScreenOpen() { return open; }
};

static bool inGallery(App &app) { return !strcmp(app.topTitle(), "playback"); }

int main() {
    TestCamera cam; TestClock clk; TestMedia media;
    Platform plat = Platform();
    plat.camera = &cam; plat.clock = &clk; plat.media = &media;
    App app;
    if (!app.init(Options(), plat)) { printf("FAIL init\n"); return 1; }
    Canvas canvas;
    Screen *s = createPlaybackScreen();                     // above the shooting screen that init() made
    const std::string root = app.topTitle();
    app.pushScreen(s);

    app.injectAction(ACT_CONFIRM, 1);                       // single view of the newest file, 5
    app.injectAction(ACT_NAV_RIGHT, 1);                     // file 4
    s->draw(canvas, app); s->draw(canvas, app);
    cam.result = SA_NOT_AVAILABLE;
    app.injectAction(ACT_CONFIRM, 1);
    s->draw(canvas, app);
    check("a refused player leaves the gallery usable", inGallery(app) && media.refreshes == 0);

    cam.result = SA_DONE;
    app.injectAction(ACT_CONFIRM, 1);
    check("the player opens at the selected file", !strcmp(cam.arg, "0:0:1:1:4"));
    check("the gallery stays open below the player", inGallery(app));
    check("no image is held while the player is open", media.held == 0);
    int loads = media.loads;
    s->draw(canvas, app); s->draw(canvas, app);
    app.injectAction(ACT_NAV_RIGHT, 1);
    check("nothing is loaded and no key acts meanwhile", media.loads == loads && media.refreshes == 0);

    media.card.push_back(6);                                // the list got longer: the index of file 4 changes
    cam.open = false;
    s->draw(canvas, app);
    check("the card is read again once on return", media.refreshes == 1);
    s->draw(canvas, app);
    check("and only once", media.refreshes == 1);
    app.injectAction(ACT_CONFIRM, 1);
    check("the same file is selected, in the single view", !strcmp(cam.arg, "0:0:1:1:4") && cam.actions == 3);

    media.card.erase(media.card.begin() + 3);               // stock deletes file 4
    cam.open = false;
    s->draw(canvas, app);
    app.injectAction(ACT_CONFIRM, 1);
    check("after a deletion the selection keeps its place", !strcmp(cam.arg, "0:0:1:1:3"));

    media.card.resize(1);                                   // the place itself is gone
    cam.open = false;
    app.injectAction(ACT_CONFIRM, 1);                       // a key can come before the next draw
    check("the selection stays inside a shorter list", !strcmp(cam.arg, "0:0:1:1:1"));

    media.card.clear();
    cam.open = false;
    s->draw(canvas, app);
    int before = cam.actions;
    app.injectAction(ACT_CONFIRM, 1);
    check("an empty card opens nothing", cam.actions == before && inGallery(app));

    app.injectAction(ACT_RETURN_TO_SHOOTING, 1);
    check("a return to shooting closes the gallery", root == app.topTitle());
    check("all images were given back", media.held == 0);
    media.list = {1, 2, 3, 4, 5};
    media.still = true;
    media.paused = true;
    s = createPlaybackScreen();
    app.pushScreen(s);
    app.injectAction(ACT_CONFIRM, 1);
    s->draw(canvas, app);
    check("a pending preview requests another frame", s->wantsFrame() && media.requested == 4);
    app.injectAction(ACT_NAV_RIGHT, 1);
    s->draw(canvas, app);
    check("a new selection replaces the pending request", media.requested == 3);
    media.paused = false;
    s->draw(canvas, app);
    int requests = media.requests;
    app.injectAction(ACT_ZOOM_T, 1);
    s->draw(canvas, app);
    app.injectAction(ACT_ZOOM_W, 1);
    s->draw(canvas, app);
    check("fit and zoom reuse the same decoded still", media.requests == requests && media.held == 1);
    int drains = media.drains;
    app.injectAction(ACT_PLAYBACK, 1);
    check("leaving gallery drains the loader and releases the preview", media.drains == drains + 1 && media.held == 0);
    return failures != 0;
}
