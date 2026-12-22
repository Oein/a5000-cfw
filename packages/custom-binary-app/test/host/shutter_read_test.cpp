// cd uicore && make TARGET=host && g++ -std=c++11 -O1 -fno-rtti -fno-exceptions -Iinclude \
//   ../test/host/shutter_read_test.cpp build/host/libuicore.a -o /tmp/shutter_read && /tmp/shutter_read
// A shutter edge (CEV_SHUTTER) makes the model read at once and then every 250 ms for
// 1.5 s, then back to the 2 s idle period. While the flash charges the reads stay fast
// (display/0017).
#include "uicore/camera_model.h"
#include <cstdio>
using namespace uicore;

static int failures = 0;
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "PASS" : "FAIL", name); failures += !ok; }

struct FakeClock : Clock { long t; FakeClock() : t(0) {} long nowMs() { return t; } };

struct FakeCam : CameraControl {
    int reads, pending, mark;
    long readAt[64];
    FakeClock *clk;
    explicit FakeCam(FakeClock *c) : reads(0), pending(0), mark(FLASH_MARK_NONE), clk(c) {}
    bool connect() { return true; }
    void disconnect() {}
    bool connected() const { return true; }
    bool dryrun() const { return false; }
    int  readInfo(int *, int *, int) { return 0; }
    bool readState(CameraState *s) {
        if (reads < 64) readAt[reads] = clk->nowMs();
        reads++;
        s->valid = true; s->flashMark = mark;
        return true;
    }
    int  pollEvents(CameraEvent *out, int max) {
        if (!pending || max <= 0) return 0;
        pending = 0;
        out[0].kind = CEV_SHUTTER; out[0].msgId = 0; out[0].a = 1; out[0].b = 0;
        return 1;
    }
};

// Run the model every 66 ms (the app frame) from the clock's time to `until`.
static void run(CameraModel &m, FakeClock &c, long until) {
    for (; c.t <= until; c.t += 66) m.tick();
}

int main() {
    FakeClock clk;
    FakeCam cam(&clk);
    CameraModel m;
    m.attach(&cam, &clk);

    clk.t = 1000;
    m.tick();                                   // first read (dirty at start)
    check("startup read", cam.reads == 1);
    run(m, clk, 2900);
    check("no read inside the idle period", cam.reads == 1);

    int before = cam.reads;
    cam.pending = 1;                            // S1 press seen by the hook
    long edge = clk.t;
    m.tick();
    check("read in the same tick as the edge", cam.reads == before + 1 && cam.readAt[cam.reads - 1] == edge);

    run(m, clk, edge + 1500);
    int fast = cam.reads - before;
    check("fast reads for 1.5 s (7 reads incl. the edge read)", fast >= 6 && fast <= 8);
    bool spaced = true;
    for (int i = before + 1; i < cam.reads; i++)
        if (cam.readAt[i] - cam.readAt[i - 1] > 330) spaced = false;   // 250 ms + one frame
    check("fast reads at most 330 ms apart", spaced);

    run(m, clk, edge + 1500 + 2400);
    int k = before;                             // first read at or after the end of the window
    while (k < cam.reads && cam.readAt[k] < edge + 1500) k++;
    check("one more fast read closes the window", k < cam.reads && cam.readAt[k] - edge < 1500 + 330);
    check("then the 2 s idle period again", k + 1 < cam.reads && cam.readAt[k + 1] - cam.readAt[k] >= 1950 &&
                                              cam.readAt[k + 1] - cam.readAt[k] <= 2066);

    // A second edge during the idle period (capture): again an immediate read.
    before = cam.reads;
    cam.pending = 1;
    edge = clk.t;
    m.tick();
    check("capture edge read at once", cam.reads == before + 1 && cam.readAt[cam.reads - 1] == edge);

    // The flash charges after the fire: fast reads until the charge ends, then idle again.
    cam.mark = FLASH_MARK_CHARGING;
    run(m, clk, edge + 1500 + 4000);
    before = cam.reads;
    run(m, clk, clk.t + 2000);
    check("fast reads while charging", cam.reads - before >= 7);
    cam.mark = FLASH_MARK_NONE;
    long end = clk.t;
    run(m, clk, end + 330);
    check("charge end seen within one fast read", m.state().flashMark == FLASH_MARK_NONE);
    before = cam.reads;
    run(m, clk, clk.t + 1800);
    check("idle period after the charge", cam.reads - before <= 1);
    return failures != 0;
}
