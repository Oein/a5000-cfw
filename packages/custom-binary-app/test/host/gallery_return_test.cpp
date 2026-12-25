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
    bool prefetch = false, missing = false, lastThumb = false;
    int imageWidth = 240, imageHeight = 180;
    int thumbWidth = 160, thumbHeight = 120;
    int bytesHeld = 0, peakBytes = 0;
    int peakHeld = 0, fullRequests = 0;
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
    bool canPrefetch() const { return prefetch; }
    bool load(int index, int, int, bool thumb, MediaImage *out) {
        if (missing) return false;
        loads++; held++;
        if (peakHeld < held) peakHeld = held;
        out->w = thumb ? thumbWidth : imageWidth; out->h = thumb ? thumbHeight : imageHeight;
        const int bytes = out->w * out->h * 4;
        out->px = (u8 *)malloc(bytes);
        bytesHeld += bytes;
        if (peakBytes < bytesHeld) peakBytes = bytesHeld;
        for (int i = 0; i < out->w * out->h; ++i) {
            out->px[4 * i] = (u8)(index * 29 + (i % out->w));
            out->px[4 * i + 1] = (u8)(i / out->w);
            out->px[4 * i + 2] = (u8)(i * 17);
            out->px[4 * i + 3] = 255;
        }
        return true;
    }
    PreviewState preview(int i, int w, int h, bool thumb, MediaImage *out) {
        requested = i;
        requests++;
        lastThumb = thumb;
        if (!thumb) ++fullRequests;
        if (paused) return PREVIEW_LOADING;
        return Media::preview(i, w, h, thumb, out);
    }
    void cancelPreview(bool wait) { if (wait) drains++; }
    void release(MediaImage *im) {
        if (!im->px) return;
        bytesHeld -= im->w * im->h * 4;
        free(im->px);
        im->px = 0;
        held--;
    }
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
static bool dirty(const Canvas &c, int first = 0, int end = PANEL_H) {
    int left, right;
    for (int y = first; y < end; ++y)
        if (c.rowDirty(y, &left, &right)) return true;
    return false;
}
static std::vector<u8> pixels(const Canvas &c) {
    return std::vector<u8>(c.pixels(), c.pixels() + PANEL_W * PANEL_H * 4);
}
static void settle(Screen *s, Canvas &canvas, App &app) {
    int frames = 32;
    do { s->draw(canvas, app); } while (s->wantsFrame() && --frames);
    if (!frames) check("finite gallery refresh", false);
}

static void checkPendingGrid(const Options &options) {
    TestMedia media;
    media.paused = media.prefetch = true;
    Platform plat = Platform();
    plat.media = &media;
    App app;
    app.init(options, plat);
    Canvas canvas;
    canvas.clear(rgba(100, 150, 200, 255));
    Screen *s = createPlaybackScreen();
    s->draw(canvas, app);
    const u8 *p = canvas.pixels();
    const u8 gray[] = {0x1a, 0x1a, 0x1a, 255};
    const u8 black[] = {0, 0, 0, 255};
    check("a partially populated grid paints only its five placeholders",
          s->wantsFrame() && media.requests == 1 &&
          !memcmp(p + (70 * PANEL_W + 80) * 4, gray, 4) &&
          !memcmp(p + (200 * PANEL_W + 80) * 4, gray, 4) &&
          !memcmp(p + (200 * PANEL_W + 240) * 4, black, 4) &&
          !memcmp(p + (350 * PANEL_W + 80) * 4, black, 4) &&
          !memcmp(p + (169 * PANEL_W + 240) * 4, black, 4));
    delete s;
}

static void checkClippedBar(const Gfx &gfx) {
    if (!gfx.hasFonts()) return;
    Canvas full, clipped;
    const Color background = rgba(13, 109, 81, 255);
    full.clear(background);
    clipped.clear(background);
    const std::vector<u8> before = pixels(clipped);
    const char *hint = "방향 이동   T 확대   W 축소   OK 원래대로   재생 나가기";
    const Rect area = {90, 452, 115, 24};
    gfx.text(full, GF_UI_19, 10, 470, hint, rgba(191, 194, 198, 255), true);
    gfx.atlasTextClipped(clipped, GF_UI_19, 10, 470, hint, rgba(191, 194, 198, 255), true, area);
    bool exact = true, changed = false;
    for (int y = 0; y < PANEL_H; ++y) {
        for (int x = 0; x < PANEL_W; ++x) {
            const int offset = (y * PANEL_W + x) * 4;
            const bool inside = x >= area.x && x < area.x + area.w && y >= area.y && y < area.y + area.h;
            const u8 *actual = clipped.pixels() + offset;
            const u8 *expected = inside ? full.pixels() + offset : &before[offset];
            exact = exact && !memcmp(actual, expected, 4);
            changed = changed || (inside && memcmp(actual, &before[offset], 4));
        }
    }
    check("clipped outlined bar pixels match the full outline and preserve the outside", exact && changed);

    const Color white = rgba(255, 255, 255, 255);
    full.clear(white);
    clipped.clear(white);
    const int baseline = 53;
    const Rect shadowRow = {20, baseline - gfx.fontAscent(GF_OSD_40) - 4, 40, 1};
    const char *corner = "└";
    gfx.text(full, GF_OSD_40, 20, baseline, corner, white, true);
    gfx.atlasTextClipped(clipped, GF_OSD_40, 20, baseline, corner, white, true, shadowRow);
    const int offset = (shadowRow.y * PANEL_W + shadowRow.x) * 4;
    check("clipping retains the shadow above a tall baked glyph",
          !memcmp(full.pixels() + offset, clipped.pixels() + offset, shadowRow.w * 4));
}

static void checkPans(int width, int height, const char *name, const Options &options) {
    TestMedia media;
    media.still = true;
    media.imageWidth = width;
    media.imageHeight = height;
    Platform plat = Platform();
    plat.media = &media;
    App app;
    app.init(options, plat);
    Screen *s = createPlaybackScreen();
    Canvas moved, rebuilt;
    std::vector<Action> history = { ACT_CONFIRM, ACT_ZOOM_T };
    for (Action a : history) s->onAction(a, 1, app);
    s->draw(moved, app);
    const Action gestures[][2] = {
        {ACT_NAV_RIGHT, ACT_NONE}, {ACT_NAV_DOWN, ACT_NAV_LEFT},
        {ACT_NAV_UP, ACT_NONE}, {ACT_ZOOM_T, ACT_ZOOM_T},
        {ACT_NAV_RIGHT, ACT_NAV_DOWN}, {ACT_NAV_RIGHT, ACT_NAV_RIGHT},
        {ACT_NAV_RIGHT, ACT_NAV_RIGHT}, {ACT_NAV_RIGHT, ACT_NAV_RIGHT},
        {ACT_NAV_LEFT, ACT_NAV_LEFT}, {ACT_ZOOM_W, ACT_NAV_UP},
        {ACT_ZOOM_W, ACT_NAV_UP}, {ACT_CONFIRM, ACT_CONFIRM}
    };
    bool exact = true, firstPan = true;
    for (const auto &gesture : gestures) {
        for (Action a : gesture) {
            if (a == ACT_NONE) continue;
            s->onAction(a, 1, app);
            history.push_back(a);
        }
        moved.markPresented();
        moved.resetDirty();
        s->draw(moved, app);
        if (firstPan) {
            Rect shifted;
            int dx, dy;
            exact = moved.scrollHint(shifted, dx, dy) && dx < 0 && dx % 4 == 0 && dy == 0;
            firstPan = false;
        }
        Screen *fresh = createPlaybackScreen();
        for (Action a : history) fresh->onAction(a, 1, app);
        fresh->draw(rebuilt, app);
        exact = exact && pixels(moved) == pixels(rebuilt);
        delete fresh;
    }
    check(name, exact);
    delete s;
}

int main(int argc, char **argv) {
    Options options = Options();
    if (argc > 1) options.assetsDir = argv[1];
    TestCamera cam; TestClock clk; TestMedia media;
    Platform plat = Platform();
    plat.camera = &cam; plat.clock = &clk; plat.media = &media;
    App app;
    if (!app.init(options, plat)) { printf("FAIL init\n"); return 1; }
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
    canvas.resetDirty();
    s->draw(canvas, app);
    check("an unchanged empty card does not repaint", !dirty(canvas));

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

    media.prefetch = true;
    media.list.clear();
    for (int i = 0; i < 15; ++i) media.list.push_back(i + 1);
    s = createPlaybackScreen();
    app.pushScreen(s);
    media.fullRequests = 0;
    media.peakBytes = 0;
    settle(s, canvas, app);
    check("one page holds at most eight normal thumbnails and one selected source",
          media.held == 9 && media.peakHeld == 9 && media.fullRequests == 1 && media.requested == 14);
    check("normal thumbnail admission never allocates a ninth thumbnail",
          media.peakBytes == (8 * 160 * 120 + media.imageWidth * media.imageHeight) * 4);
    const std::vector<u8> page = pixels(canvas);
    canvas.resetDirty();
    requests = media.requests;
    app.injectAction(ACT_NAV_RIGHT, 1);
    s->draw(canvas, app);
    check("a move paints its header and focus before any new I/O",
          s->wantsFrame() && media.requests == requests && dirty(canvas, 0, 34) &&
          dirty(canvas, 34, 170) && !dirty(canvas, 170) && pixels(canvas) != page);
    app.injectAction(ACT_NAV_LEFT, 1);
    s->draw(canvas, app);
    check("the frame restores all thumbnail edge pixels on a round trip",
          pixels(canvas) == page && media.requests == requests);
    media.paused = true;
    canvas.resetDirty();
    s->draw(canvas, app);
    check("only the final selection starts a prefetch",
          media.requested == 14 && media.fullRequests == 2 && !dirty(canvas));
    app.injectAction(ACT_CONFIRM, 1);
    s->draw(canvas, app);
    const std::vector<u8> interim = pixels(canvas);
    check("entering a pending still presents the thumbnail first",
          s->wantsFrame() && dirty(canvas) && interim != page && !media.lastThumb);
    canvas.resetDirty();
    s->draw(canvas, app);
    check("loader polls leave the temporary image intact", !dirty(canvas) && s->wantsFrame());
    media.paused = false;
    settle(s, canvas, app);
    const std::vector<u8> fit = pixels(canvas);
    check("the completed source replaces the temporary image", dirty(canvas) && fit != interim);
    requests = media.requests;
    for (Action a : { ACT_NONE, ACT_CONFIRM, ACT_CONFIRM, ACT_ZOOM_T, ACT_NAV_LEFT, ACT_NAV_RIGHT, ACT_CONFIRM }) {
        if (a != ACT_NONE) app.injectAction(a, 1);
        settle(s, canvas, app);
        canvas.resetDirty();
        s->draw(canvas, app);
        if (dirty(canvas)) check("idle fit, details, zoom and pan leave the canvas clean", false);
    }
    check("details, zoom and pan return to the exact fit pixels without decoding",
          media.requests == requests && pixels(canvas) == fit);
    app.injectAction(ACT_NAV_LEFT, 1);
    media.paused = true;
    s->draw(canvas, app);
    check("wrapping to an uncached page asks for a thumbnail first",
          media.requested == 0 && media.lastThumb && s->wantsFrame());
    media.paused = false;
    settle(s, canvas, app);
    check("the newly loaded thumbnail is followed by the sharp source", media.requested == 0 && !media.lastThumb);
    app.injectAction(ACT_ZOOM_W, 1);
    settle(s, canvas, app);
    check("a different page clears the previous page and paints its selection", pixels(canvas) != page);
    for (int i = 0; i < 14; ++i) app.injectAction(ACT_NAV_LEFT, 1);
    settle(s, canvas, app);
    check("rebuilding the first page restores the identical grid", pixels(canvas) == page);
    app.injectAction(ACT_CONFIRM, 1);
    requests = media.requests;
    settle(s, canvas, app);
    check("opening a prefetched still performs no new reads", pixels(canvas) == fit && media.requests == requests);
    media.missing = true;
    app.injectAction(ACT_NAV_LEFT, 1);
    settle(s, canvas, app);
    requests = media.requests;
    canvas.resetDirty();
    s->draw(canvas, app);
    check("a missing file does not start a retry loop", !dirty(canvas) && !s->wantsFrame() && media.requests == requests);
    app.injectAction(ACT_PLAYBACK, 1);
    check("cached and prefetched images are released on exit", !media.held);
    media.missing = false;
    media.thumbWidth = 192;
    media.thumbHeight = 144;
    media.peakBytes = 0;
    s = createPlaybackScreen();
    app.pushScreen(s);
    settle(s, canvas, app);
    check("an in-flight large thumbnail fits within the cache allowance",
          media.held == 6 && media.peakBytes == (5 * 192 * 144 + media.imageWidth * media.imageHeight) * 4);
    app.injectAction(ACT_RETURN_TO_SHOOTING, 1);
    check("returning from a large thumbnail page releases all pixel allocations", media.bytesHeld == 0);
    checkPendingGrid(options);
    checkClippedBar(app.gfx());
    checkPans(270, 480, "portrait pans match full rendering after diagonal moves and edge clamps", options);
    checkPans(719, 480, "one-to-one source rows match on a return from zoom to fit", options);
    checkPans(800, 450, "landscape pans match full rendering through every zoom level", options);
    checkPans(800, 120, "panorama-shaped still pans match full rendering with bars outside the image", options);
    return failures != 0;
}
