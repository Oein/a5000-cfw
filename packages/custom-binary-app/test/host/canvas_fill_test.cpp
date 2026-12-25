// cd uicore && make TARGET=host && c++ -std=c++11 -Iinclude ../test/host/canvas_fill_test.cpp build/host/libuicore.a -o /tmp/cf && /tmp/cf
// Canvas::fillRect must give exactly what setPixel() gives per pixel, for every size and alpha (input/0004 s8).
#include "uicore/canvas.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
using namespace uicore;
static void testClear() {
    Canvas canvas;
    canvas.fillRect(0, 0, canvas.width(), canvas.height(), rgb(119, 77, 53));
    static const Color colors[] = { {0, 0, 0, 0}, {0, 0, 0, 255}, {42, 101, 209, 117} };
    for (unsigned n = 0; n < sizeof colors / sizeof *colors; ++n) {
        canvas.resetDirty();
        const Color c = colors[n];
        canvas.clear(c);
        const u8 expected[] = { c.r, c.g, c.b, c.a };
        const u8 *pixels = canvas.pixels();
        for (int y = 0; y < canvas.height(); ++y) {
            assert(canvas.rowDirtyBlocks(y) == Canvas::allDirtyBlocks());
            for (int x = 0; x < canvas.width(); ++x)
                assert(memcmp(pixels + (y * canvas.width() + x) * 4, expected, sizeof expected) == 0);
        }
    }
}

static void noise(Canvas &c) {
    unsigned s = 1;
    for (int y = 0; y < c.height(); y++) for (int x = 0; x < c.width(); x++) {
        s = s * 1103515245u + 12345u;
        c.setPixel(x, y, rgb((u8)(s >> 8), (u8)(s >> 16), (u8)(s >> 24)));
    }
}
int main() {
    testClear();
    static const int R[][4] = { {0,0,640,480}, {101,39,250,390}, {-20,-9,300,200}, {500,400,300,300}, {5,5,20,10}, {0,0,64,64} };
    static const int A[] = { 0, 1, 40, 0x99, 0xaa, 254, 255 };
    int bad = 0;
    for (unsigned r = 0; r < sizeof R / sizeof *R; r++) for (unsigned k = 0; k < sizeof A / sizeof *A; k++) {
        Canvas a, b; noise(a); noise(b);
        const Color col = rgba(200, 30, 7, (u8)A[k]);
        a.fillRect(R[r][0], R[r][1], R[r][2], R[r][3], col);
        for (int y = 0; y < R[r][3]; y++) for (int x = 0; x < R[r][2]; x++) b.setPixel(R[r][0] + x, R[r][1] + y, col);
        bool ok = !memcmp(a.pixels(), b.pixels(), (size_t)a.width() * a.height() * 4);
        if (!ok) { printf("FAIL rect %u alpha %d\n", r, A[k]); bad++; }
    }
    printf("canvas_fill: %s\n", bad ? "FAILED" : "all passed");
    return bad != 0;
}
