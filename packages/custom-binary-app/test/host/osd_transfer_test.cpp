// Build from packages/custom-binary-app with c++ -std=c++11 -O2 -Iuicore/include
// test/host/osd_transfer_test.cpp uicore/src/{canvas,log}.cpp -o /tmp/osd-transfer-test
#include "../../platform/a5000-inproc/osd_transfer.h"
#include <assert.h>
#include <stdio.h>
#include <vector>

using namespace uicore;
namespace osd = a5kinproc::osd;

static u16 reference(const u8 *p) {
    return (u16)(((p[0] >> 4) << 12) | ((p[1] >> 4) << 8) | ((p[2] >> 4) << 4) | (p[3] >> 4));
}

static u32 randomWord() {
    static u32 state = 147841;
    state = state * 1664525u + 1013904223u;
    return state ^ (state >> 13);
}

static void testPack() {
    u8 bytes[PANEL_W * 4 + 4];
    u16 packed[PANEL_W + 2];
    for (unsigned n = 0; n < sizeof bytes; ++n) bytes[n] = (u8)(randomWord() >> 24);
    for (int offset = 0; offset < 4; ++offset) {
        for (int test = 0; test < 500; ++test) {
            const int left = randomWord() % PANEL_W;
            const int end = left + randomWord() % (PANEL_W - left + 1);
            for (int x = 0; x < PANEL_W + 2; ++x) packed[x] = 0xaaaa;
            osd::packSpan(packed + 1, bytes + offset, left, end);
            assert(packed[0] == 0xaaaa && packed[PANEL_W + 1] == 0xaaaa);
            for (int x = 0; x < PANEL_W; ++x)
                assert(packed[x + 1] == (x >= left && x < end ? reference(bytes + offset + x * 4) : 0xaaaa));
            assert(osd::matchesPackedSpan(packed + 1, bytes + offset, left, end));
            if (left < end) {
                const int middle = left + (end - left) / 2;
                packed[middle + 1] ^= 1;
                assert(!osd::matchesPackedSpan(packed + 1, bytes + offset, left, end));
                packed[middle + 1] ^= 1;
            }
        }
    }
    u8 pixel[] = { 0xe5, 0x79, 0x8c, 0 };
    for (int a = 0; a <= 255; ++a) {
        pixel[3] = (u8)a;
        assert(osd::packPixel(pixel) == (0xe780 | (a >> 4)));
    }
}

static void testUpdates() {
    u8 src[PANEL_W * 4 + 1] = {};
    u16 dst[PANEL_W] = {}, shadow[PANEL_W] = {}, packed[PANEL_W];
    src[1 + 3 * 4] = 0xf0;
    src[1 + 8 * 4 + 3] = 0x0f; // invisible within the target alpha precision
    src[1 + 67 * 4 + 3] = 0xf0;
    src[1 + 639 * 4] = 0xf0;
    assert(!osd::matchesPackedSpan(shadow, src + 1, 0, PANEL_W));
    assert(osd::updateRow(dst, shadow, packed, src + 1, Canvas::allDirtyBlocks()) == 3);
    assert(dst[3] == 0xf000 && dst[8] == 0 && dst[67] == 0x000f && dst[639] == 0xf000);
    assert(osd::matchesPackedSpan(shadow, src + 1, 0, PANEL_W));
    src[1 + 8 * 4 + 3] = 0x03;
    assert(osd::matchesPackedSpan(shadow, src + 1, 0, PANEL_W));
    assert(osd::updateRow(dst, shadow, packed, src + 1, Canvas::allDirtyBlocks()) == 0);

    for (int test = 0; test < 600; ++test) {
        const u32 blocks = (test % 5 == 0 ? Canvas::allDirtyBlocks() : randomWord() & Canvas::allDirtyBlocks());
        u16 before[PANEL_W];
        memcpy(before, dst, sizeof before);
        for (int edit = 0; edit < test % PANEL_W; ++edit) {
            const int x = randomWord() % PANEL_W;
            const u32 rgba = randomWord();
            memcpy(src + 1 + x * 4, &rgba, sizeof rgba);
        }
        int changed = 0;
        const int written = osd::updateRow(dst, shadow, packed, src + 1, blocks);
        for (int x = 0; x < PANEL_W; ++x) {
            const bool dirty = (blocks >> (x / Canvas::DIRTY_BLOCK)) & 1;
            const u16 expected = dirty ? reference(src + 1 + x * 4) : before[x];
            assert(dst[x] == expected && shadow[x] == expected);
            changed += (expected != before[x]);
        }
        assert(written >= changed && (written == 0) == (changed == 0));
    }
}

static void testScroll() {
    Canvas canvas;
    const size_t pixels = PANEL_W * PANEL_H;
    std::vector<u8> before(pixels * 4);
    std::vector<u16> shadow(pixels), dst(pixels);
    u16 packed[PANEL_W];
    const Rect region = { -3, 19, PANEL_W + 8, PANEL_H - 21 };
    const int deltas[][2] = { { -33, 0 }, { 41, 0 }, { 0, -37 }, { 0, 27 }, { -3, 15 }, { 9, -9 } };
    for (unsigned i = 0; i < sizeof deltas / sizeof *deltas; ++i) {
        for (size_t x = 0; x < pixels * 4; ++x) before[x] = (u8)(randomWord() >> 24);
        memcpy(canvas.pixels(), before.data(), before.size());
        for (size_t x = 0; x < pixels; ++x) dst[x] = shadow[x] = reference(&before[x * 4]);
        canvas.resetDirty();
        canvas.markPresented();
        const int dx = deltas[i][0], dy = deltas[i][1];
        canvas.scrollRect(region, dx, dy);
        canvas.fillRect(11, 0, 5, 18, rgba(11, 61, 84, 249));
        Rect moved;
        int hintDx, hintDy;
        assert(canvas.scrollHint(moved, hintDx, hintDy) && hintDx == dx && hintDy == dy);
        for (int row = 0; row < PANEL_H; ++row) {
            const int y = dy > 0 ? PANEL_H - 1 - row : row;
            const u8 *src = canvas.pixels() + y * PANEL_W * 4;
            const bool movedRow = y >= moved.y && y < moved.y + moved.h;
            const u16 *prior = movedRow ? &shadow[(y - dy) * PANEL_W + moved.x - dx] : 0;
            osd::updateRow(&dst[y * PANEL_W], &shadow[y * PANEL_W], packed, src,
                           canvas.rowDirtyBlocks(y), prior, moved.x, moved.x + moved.w);
            for (int x = 0; x < PANEL_W; ++x) {
                const bool inMoved = movedRow && x >= moved.x && x < moved.x + moved.w;
                if (inMoved) assert(!memcmp(src + x * 4, &before[((y - dy) * PANEL_W + x - dx) * 4], 4));
                assert(dst[y * PANEL_W + x] == reference(src + x * 4));
            }
        }
        canvas.markPresented();
        assert(!canvas.scrollHint(moved, hintDx, hintDy));
        canvas.resetDirty();
        canvas.scrollRect(region, dx, dy);
        assert(canvas.scrollHint(moved, hintDx, hintDy));
        canvas.fillRect(moved.x, moved.y, 1, 1, rgb(0, 0, 0));
        assert(!canvas.scrollHint(moved, hintDx, hintDy));
        canvas.resetDirty();
        canvas.scrollRect(region, dx, dy);
        assert(!canvas.scrollHint(moved, hintDx, hintDy));
    }
}

int main() {
    testPack();
    testUpdates();
    testScroll();
    puts("osd_transfer: 2000 spans, 256 alpha values, 600 updates and 6 scroll directions passed");
}
