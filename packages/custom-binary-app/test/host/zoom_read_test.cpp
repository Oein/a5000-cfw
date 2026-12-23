// cd uicore && make TARGET=host && g++ -std=c++11 -O1 -fno-rtti -fno-exceptions -Iinclude \
//   ../test/host/zoom_read_test.cpp build/host/libuicore.a -o /tmp/zoom_read && /tmp/zoom_read
// The zoom bar follows the lens (display/0016 s22): a zoom lever event (CEV_ZOOM) makes the model
// read at once and then every 250 ms, a held lever keeps the reads at 250 ms (not every frame), a
// zoom position that changes between reads keeps them fast, and 1.5 s after the last move the
// reads fall back to the 2 s idle period.
#include "uicore/camera_model.h"
#include <cstdio>
using namespace uicore;

static int failures = 0;
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", name); failures += !ok; }

struct FakeClock : Clock { long t; FakeClock() : t(0) {} long nowMs() { return t; } };

struct FakeCam : CameraControl {
    int reads, lever, permille, focal;
    bool moving;                    // the lens moves one step at every read
    long readAt[256];
    FakeClock *clk;
    explicit FakeCam(FakeClock *c) : reads(0), lever(0), permille(0), focal(16), moving(false), clk(c) {}
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int  readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *s) {
        if (reads < 256) readAt[reads] = clk->nowMs();
        reads++;
        if (moving && permille < 1000) { permille += 20; focal++; }
        s->valid = true; s->zoomPermille = permille; s->focalMm = focal;
        return true;
    }
    int  pollEvents(CameraEvent *out, int max) {
        if (!lever || max <= 0) return 0;
        lever = 0;
        out[0].kind = CEV_ZOOM; out[0].msgId = 0; out[0].a = 0; out[0].b = 0;
        return 1;
    }
};

// Run the model every 66 ms (the app frame) from the clock's time to `until`.
static void run(CameraModel &m, FakeClock &c, long until, FakeCam *held = 0) {
    for (; c.t <= until; c.t += 66) { if (held) held->lever = 1; m.tick(); }
}
static bool spacedFast(const FakeCam &cam, int from) {
    for (int i = from + 1; i < cam.reads; i++) {
        long d = cam.readAt[i] - cam.readAt[i - 1];
        if (d < 240 || d > 330) return false;           // 250 ms, rounded up to the next frame
    }
    return cam.reads > from + 1;
}

int main() {
    FakeClock clk;
    FakeCam cam(&clk);
    CameraModel m;
    m.attach(&cam, &clk);

    clk.t = 1000;
    m.tick();
    check("startup read", cam.reads == 1);
    run(m, clk, 2900);
    check("no read inside the idle period", cam.reads == 1);

    // Lever pushed: the hook sees an event every frame while it is held.
    int before = cam.reads;
    long push = clk.t;
    cam.lever = 1; cam.moving = true;
    m.tick();
    check("read in the same tick as the first lever event", cam.reads == before + 1 && cam.readAt[cam.reads - 1] == push);
    run(m, clk, push + 2000, &cam);
    check("held lever: reads every 250 ms, not every frame", spacedFast(cam, before));
    check("held lever: the bar position follows", m.state().zoomPermille == cam.permille && m.state().focalMm == cam.focal);

    // Lever released, lens still moving (momentum / long move): no lever events, reads stay fast.
    before = cam.reads;
    run(m, clk, clk.t + 4000);                  // longer than one 1.5 s window
    check("lens still moving: reads stay at 250 ms", spacedFast(cam, before));

    // Lens stops: one 1.5 s window, then the 2 s idle period.
    cam.moving = false;
    long stop = clk.t;
    run(m, clk, stop + 5000);
    int k = before;
    while (k < cam.reads && cam.readAt[k] < stop + 330) k++;       // the read that first sees no move
    int last = k;
    while (last + 1 < cam.reads && cam.readAt[last + 1] - cam.readAt[last] <= 330) last++;
    check("fast reads end about 1.5 s after the last move", cam.readAt[last] - stop >= 1100 && cam.readAt[last] - stop <= 1900);
    check("then the 2 s idle period again", last + 1 < cam.reads && cam.readAt[last + 1] - cam.readAt[last] >= 1950 &&
                                              cam.readAt[last + 1] - cam.readAt[last] <= 2066);

    // A move seen by an idle read (no lever event, e.g. the lens ring or a remote): fast reads follow.
    run(m, clk, clk.t + 2100);
    before = cam.reads;
    cam.permille = 300; cam.focal = 24;
    run(m, clk, clk.t + 2100);
    check("idle read sees the move", m.state().zoomPermille == 300 && m.state().focalMm == 24);
    int afterMove = 0;
    for (int i = before + 1; i < cam.reads; i++) if (cam.readAt[i] - cam.readAt[i - 1] <= 330) afterMove++;
    check("fast reads after a move seen by an idle read", afterMove >= 4);

    // A lever event during a fast window does not force an extra read.
    run(m, clk, clk.t + 5000);
    cam.lever = 1;
    m.tick();
    before = cam.reads;
    long t0 = clk.t;
    clk.t += 66; cam.lever = 1; m.tick();
    check("a repeat inside the fast window does not read again", cam.reads == before && clk.t - t0 < 250);
    return failures != 0;
}
