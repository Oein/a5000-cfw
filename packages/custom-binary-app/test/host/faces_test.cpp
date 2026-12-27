// Face Registration and AF Micro Adj. screens: which requests each key makes (docs/RE/menu/0022).
#include "uicore/app.h"
#include "uicore/canvas.h"
#include "uicore/platform.h"
#include "uicore/screen.h"
#include <cstdio>
#include <cstring>

using namespace uicore;

struct TestClock : Clock { long t; TestClock() : t(1000) {} long nowMs() { return t; } };
struct TestCamera : CameraControl {
    FaceList list; FaceState state;
    bool open, capture, accept, aim; int answers, edits, what, place, before, pictures;
    AfAdjust af; int afWrites, clears;
    TestCamera() : state(FACE_OPENING), open(false), capture(false), accept(true), aim(false), answers(0), edits(0), what(-1), place(-1),
                   before(-1), pictures(0), afWrites(0), clears(0) { set(0); }
    void set(int n) { list.count = n; for (int i = 0; i < FACES; ++i) list.id[i] = (unsigned char)i; }
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *s) { *s = CameraState(); return true; }
    bool faceOpen() { open = true; state = FACE_READY; return true; }
    void faceClose() { open = capture = false; }
    FaceState faceState() { return state; }
    bool faceList(FaceList *out) { *out = list; return true; }
    bool facePicture(int, unsigned char *yuv) { ++pictures; memset(yuv, 128, FACE_SIZE * FACE_SIZE * 2); return true; }
    bool faceEdit(int w, int p, int b) {
        ++edits; what = w; place = p; before = b;
        if (accept && w == FACE_DELETE) --list.count;
        if (accept && w == FACE_DELETE_ALL) list.count = 0;
        return accept;
    }
    bool faceCapture(bool on) { capture = on; state = on ? FACE_FRAMING : FACE_READY; return true; }
    void faceAnswer(bool save) { answers = answers * 10 + (save ? 1 : 2); }
    void afAdjustAim(bool on) { aim = on; }
    bool readAfAdjust(AfAdjust *v) { *v = af; return true; }
    bool setAfAdjust(bool on, int amount) { ++afWrites; if (accept) { af.on = on; af.amount = amount; } return accept; }
    bool clearAfAdjust() { ++clears; af.amount = 0; return true; }
};

static int failures;
static void check(const char *what, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", what); if (!ok) ++failures; }
static void tap(App &app, Action a, int n = 1) { while (n--) { app.injectAction(a, 1); app.injectAction(a, 0); } }
static void frame(App &app) { app.remotePanel(ACT_NONE, "/dev/null", true); }
static bool top(App &app, const char *t) { return !strcmp(app.topTitle(), t); }

int main() {
    TestClock clk; TestCamera cam;
    Platform plat = Platform(); plat.camera = &cam; plat.clock = &clk;
    App app;
    if (!app.init(Options(), plat)) return 1;

    app.pushScreen(createEditorScreen(app, 76));
    frame(app);
    check("the face screen opens our own list", cam.open && top(app, "FACES"));
    tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM); tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM); frame(app);
    check("order and delete do nothing without a face", !cam.pictures && !cam.edits);

    tap(app, ACT_NAV_UP, 2); tap(app, ACT_CONFIRM);
    frame(app);
    check("new registration shows the capture screen", cam.capture && top(app, "FACE-CAPTURE"));
    app.injectAction(ACT_RETURN_TO_SHOOTING, 1);
    check("a half press focuses and does not close it", top(app, "FACE-CAPTURE"));
    tap(app, ACT_CONFIRM);
    check("OK registers nothing while framing", !cam.answers);
    cam.state = FACE_WORKING; frame(app); tap(app, ACT_MENU);
    check("nothing interrupts the check of the picture", top(app, "FACE-CAPTURE") && !cam.answers);
    cam.state = FACE_FOUND; frame(app); tap(app, ACT_MENU);
    check("MENU on a found face discards it and stays", cam.answers == 2 && top(app, "FACE-CAPTURE"));
    cam.state = FACE_MISSING; frame(app); tap(app, ACT_CONFIRM);
    check("no face: nothing can be saved", cam.answers == 2);
    cam.state = FACE_FOUND; frame(app); tap(app, ACT_CONFIRM); tap(app, ACT_CONFIRM);
    check("OK saves the face once", cam.answers == 21);
    cam.state = FACE_SAVED; cam.set(1); frame(app);
    check("the saved message stays", top(app, "FACE-CAPTURE"));
    clk.t += 3000; frame(app); frame(app);
    check("then the list comes back by itself", top(app, "FACES") && !cam.capture);

    cam.set(3); tap(app, ACT_MENU); app.pushScreen(createEditorScreen(app, 76)); frame(app);
    tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM); frame(app);
    check("order reads one picture for each face", cam.pictures == 3);
    tap(app, ACT_CONFIRM); tap(app, ACT_NAV_RIGHT, 3); frame(app);
    tap(app, ACT_CONFIRM);
    check("the first face moves behind the last", cam.edits == 1 && cam.what == CameraControl::FACE_MOVE && cam.place == 0 && cam.before == 3);
    tap(app, ACT_CONFIRM); tap(app, ACT_MENU, 2);
    check("MENU leaves the order as it is", cam.edits == 1 && top(app, "FACES"));

    tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM); tap(app, ACT_NAV_RIGHT); tap(app, ACT_CONFIRM); frame(app); tap(app, ACT_CONFIRM);
    check("deleting starts on Cancel", cam.edits == 1);
    tap(app, ACT_CONFIRM); tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM); frame(app);
    check("the chosen face is deleted", cam.edits == 2 && cam.what == CameraControl::FACE_DELETE && cam.place == 1 && cam.list.count == 2);
    tap(app, ACT_MENU); tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM); tap(app, ACT_NAV_UP); tap(app, ACT_CONFIRM); frame(app);
    check("delete all asks first and then empties the list", cam.edits == 3 && cam.what == CameraControl::FACE_DELETE_ALL && !cam.list.count);

    cam.set(8); tap(app, ACT_MENU); app.pushScreen(createEditorScreen(app, 76)); frame(app); tap(app, ACT_CONFIRM);
    check("a full list takes no new face", !cam.capture && top(app, "FACES"));
    app.injectAction(ACT_RETURN_TO_SHOOTING, 1);
    check("a half press in the list closes everything", !cam.open && top(app, "SHOOTING"));

    app.pushScreen(createEditorScreen(app, 76)); frame(app);
    cam.state = FACE_GONE; frame(app);
    check("the list follows the camera back to shooting", !cam.open && top(app, "SHOOTING"));
    cam.set(0); app.pushScreen(createEditorScreen(app, 76)); frame(app); tap(app, ACT_CONFIRM); frame(app);
    const bool framing = cam.capture;
    cam.state = FACE_GONE; frame(app);
    check("and so does the capture screen", framing && !cam.open && top(app, "SHOOTING"));

    app.pushScreen(createEditorScreen(app, 78));
    check("AF micro adjustment aims at the centre while it is open", cam.aim && top(app, "EDITOR"));
    tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM, 2); frame(app);
    check("no amount without a suitable lens", !cam.afWrites);
    cam.af.supported = cam.af.settable = true;
    tap(app, ACT_NAV_UP); tap(app, ACT_CONFIRM);
    check("the switch is stored", cam.afWrites == 1 && cam.af.on);
    tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM); tap(app, ACT_NAV_UP, 25); frame(app); tap(app, ACT_CONFIRM);
    check("the amount stops at +20", cam.af.amount == 20);
    tap(app, ACT_CONFIRM); tap(app, ACT_NAV_DOWN, 3); tap(app, ACT_MENU);
    check("MENU keeps the old amount", cam.afWrites == 2 && cam.af.amount == 20);
    tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM, 2);
    check("clearing starts on Cancel", !cam.clears);
    cam.af.settable = false;                                 // read again after the next change
    tap(app, ACT_CONFIRM); tap(app, ACT_NAV_DOWN); tap(app, ACT_CONFIRM);
    check("and clears after a yes", cam.clears == 1 && cam.af.amount == 0);
    tap(app, ACT_NAV_UP); tap(app, ACT_CONFIRM, 2);
    check("a full lens table takes no amount", cam.afWrites == 2);
    tap(app, ACT_MENU);
    check("leaving gives the focus area back", !cam.aim && top(app, "SHOOTING"));
    return failures ? 1 : 0;
}
