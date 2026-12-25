// Build alongside canvas.cpp and log.cpp with the uicore include directory.
#include "../../platform/a5000-inproc/osd_transfer.h"
#include <assert.h>
#include <stdio.h>
#include <vector>

using namespace uicore;
namespace osd = a5kinproc::osd;
enum { W = PANEL_W, H = PANEL_H, SWEEP_PERIOD = 16 };

static u16 reference(const u8 *p) {
    return (u16)(((p[0] >> 4) << 12) | ((p[1] >> 4) << 8) | ((p[2] >> 4) << 4) | (p[3] >> 4));
}

static u32 noise() {
    static u32 state = 5432510u;
    state = state * 1664525u + 1013904223u;
    return state ^ (state >> 15);
}

struct FakeDisplay {
    std::vector<u16> dst, shadow;
    bool first;
    unsigned phase;
    FakeDisplay() : dst(W * H), shadow(W * H), first(true), phase(0) {}

    int transfer(const Canvas &c) {
        u16 packed[W];
        Rect moved = {};
        int dx = 0, dy = 0;
        const bool sweep = first || phase % SWEEP_PERIOD == SWEEP_PERIOD - 1;
        const bool scroll = !sweep && c.scrollHint(moved, dx, dy);
        int written = 0;
        for (int r = 0; r < H; ++r) {
            const int y = dy > 0 ? H - r - 1 : r;
            const u32 dirty = c.rowDirtyBlocks(y);
            const u32 blocks = sweep ? Canvas::allDirtyBlocks() : dirty;
            if (!blocks) continue;
            const u8 *src = c.pixels() + y * W * 4;
            u16 *out = &dst[y * W], *past = &shadow[y * W];
            if (first) {
                osd::packSpan(packed, src, 0, W);
                written += osd::copySpan(out, past, packed, 0, W);
            } else {
                if (sweep && !dirty && osd::matchesPackedSpan(past, src, 0, W)) continue;
                const int sourceY = y - dy;
                const bool reuse = scroll && y >= moved.y && y < moved.y + moved.h;
                const u16 *movedPixels = reuse ? &shadow[sourceY * W + moved.x - dx] : 0;
                written += osd::updateRow(out, past, packed, src, blocks, movedPixels, moved.x, moved.x + moved.w);
            }
        }
        phase++;
        first = false;
        c.markPresented();
        return written;
    }

    void check(const Canvas &c) const {
        for (int x = 0; x < W * H; ++x) {
            assert(dst[x] == reference(c.pixels() + x * 4));
            assert(shadow[x] == dst[x]);
        }
    }
};

static void checkMovingDamage() {
    const Rect all = { 0, 0, W, H };
    {
        Canvas c;
        FakeDisplay d;
        d.transfer(c);
        d.phase = 0;
        c.resetDirty();
        c.pixels()[(31 * W + 81) * 4] = 255;
        d.transfer(c);
        assert(d.dst[31 * W + 81] == 0x000f);
        c.resetDirty();
        c.scrollRect(all, 0, -3);
        d.transfer(c);
        assert(d.dst[28 * W + 81] == 0x000f);
        for (int i = 2; i < SWEEP_PERIOD; ++i) {
            c.resetDirty();
            d.transfer(c);
        }
        assert(d.dst[28 * W + 81] == 0xf00f);
        d.check(c);
    }

    // Each move carries an unreported pixel. Check both mostly horizontal
    // and cross-band motion, including movement after an idle wrap.
    const int directions[][2] = {
        {40, 0}, {-40, 0}, {0, 76}, {0, -76},
        {40, 76}, {-40, 76}, {40, -76}, {-40, -76},
    };
    for (unsigned n = 0; n < sizeof directions / sizeof *directions; ++n) {
        for (unsigned p = 0; p < SWEEP_PERIOD; ++p) {
            Canvas c;
            FakeDisplay d;
            d.transfer(c);
            d.phase = p;
            c.resetDirty();
            c.pixels()[(215 * W + 255) * 4] = 255;
            for (int i = 0; i < SWEEP_PERIOD; ++i) {
                c.resetDirty();
                if (i % 3 == 1) {
                    const int sign = (i / 3) & 1 ? 1 : -1;
                    c.scrollRect(all, sign * directions[n][0], sign * directions[n][1]);
                    // The printed row is outside the moving marker on every transition.
                    c.fillRect(0, H - 1, W, 1, rgb(11, 21, i));
                }
                d.transfer(c);
            }
            d.check(c);
        }
    }
}

int main() {
    checkMovingDamage();
    Canvas c;
    FakeDisplay d;
    assert(d.transfer(c) == W * H);
    c.resetDirty();
    for (int i = 0; i < SWEEP_PERIOD; ++i) assert(d.transfer(c) == 0);
    for (int frame = 0; frame < 128; ++frame) {
        c.resetDirty();
        switch (frame % 7) {
            case 0:
                c.clear(rgba(noise(), noise(), noise(), noise()));
                c.fillRect(1, 8, 117, 90, rgba(11, 111, 74, 67));
                c.fillRect(573, 408, 90, 90, rgba(235, 1, 4, 118));
                for (int y = 100; y < 290; ++y) {
                    const int x = (y * 11) % W;
                    c.pixels()[(y * W + x) * 4] = (u8)noise();
                    c.markDirty(x, y, 1, 1);
                }
                break;
            case 1:
            case 4: {
                const Rect region = { -4, 31, 587, 431 };
                c.scrollRect(region, frame % 3 ? -37 : 53, frame % 2 ? 19 : -27);
                c.fillRect(10, 0, 100, 10, rgb(1, 9, 98));
                break;
            }
            case 2:
            case 5:
                c.fillRect(620, 434, 20, 46, rgba(249, 1, 18, 209));
                c.fillRect(2, 13, 19, 22, rgba(200, 15, 163, 21));
                break;
            case 3:
            case 6:
                break;
        }
        d.transfer(c);
        d.check(c);
    }

    // A new backing surface and corrupt shadow force an exact complete transfer.
    d.first = true;
    c.clear(rgb(0, 0, 0));
    c.resetDirty();
    for (int n = 0; n < W * H; ++n) {
        d.dst[n] = 0xabcd;
        d.shadow[n] = 0x1234;
        // Deliberately leave subsequent pixel writes unreported.
        c.pixels()[n * 4] = (u8)noise();
    }
    assert(d.transfer(c) == W * H);
    d.check(c);

    // Damage all rows immediately after a full check. Exactly one
    // unreported pixel per row is restored by the next full sweep.
    d.phase = 0;
    c.resetDirty();
    for (int y = 0; y < H; ++y) {
        c.pixels()[(y * W + 81) * 4] ^= 0xf0;
        assert(d.dst[y * W + 81] != reference(c.pixels() + (y * W + 81) * 4));
    }
    for (int i = 0; i < SWEEP_PERIOD; ++i) {
        const int n = d.transfer(c);
        assert(n == (i == SWEEP_PERIOD - 1 ? H : 0));
    }
    d.check(c);

    // Marked draws in other rows must not postpone checking an unreported write.
    c.resetDirty();
    c.pixels()[(7 * W + 8) * 4] ^= 0xf0;
    for (unsigned i = 0; i < SWEEP_PERIOD; ++i) {
        c.resetDirty();
        c.fillRect(1, 300, 80, 20, rgb(7, 8, i));
        d.transfer(c);
    }
    d.check(c);
    puts("sweep: 128 complete frames, 16 unchanged presents, full rebind, and static or moving damage repaired within 16 passes");
}
