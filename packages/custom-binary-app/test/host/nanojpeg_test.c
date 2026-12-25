// Compile with platform/a5000-inproc/nanojpeg.c and -Iplatform/a5000-inproc -std=c99.
// Synthetic, single-component JPEG. Give DC and EOB each possible code length.
// Test table replacement, fast and long codes, byte stuffing and restart markers.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nanojpeg.h"

static unsigned char jpeg[512];
static unsigned size, allocations;
static void put(int n) { jpeg[size++] = (unsigned char)n; }
static void marker(int id, unsigned len) {
    put(255); put(id); put(len >> 8); put(len);
}
static void table(int kind, int bits, int symbol) {
    marker(0xc4, 20);
    put(kind);
    for (int b = 1; b <= 16; ++b) put(bits == b);
    put(symbol);
}
static void block(int bits, int magnitudeBits, unsigned magnitude) {
    // Zero DC prefix, DC payload, zero EOB prefix, one padding.
    unsigned n = bits * 2 + magnitudeBits;
    uint64_t payload = (uint64_t)magnitude << bits;
    while (n % 8) { payload = (payload << 1) | 1; ++n; }
    while (n > 0) {
        n -= 8;
        unsigned char byte = (unsigned char)(payload >> n);
        put(byte);
        if (byte == 0xff) put(0);
    }
}
static void build(int bits, int magnitudeBits, unsigned magnitude) {
    size = 0;
    put(255); put(0xd8);
    marker(0xdb, 67); put(0);
    for (int j = 0; j < 64; ++j) put(1);
    marker(0xc0, 11); put(8); put(0); put(8); put(0); put(16);
    put(1); put(1); put(0x11); put(0);
    table(0, 1, 0);
    table(0, bits, magnitudeBits);
    table(16, bits, 0);
    marker(0xdd, 4); put(0); put(1);
    marker(0xda, 8); put(1); put(1); put(0); put(0); put(63); put(0);
    block(bits, magnitudeBits, magnitude); put(255); put(0xd0);
    block(bits, magnitudeBits, magnitude); put(255); put(0xd9);
}
static void *counted(size_t bytes) { ++allocations; return malloc(bytes); }

int main(void) {
    njSetAlloc(counted, free);
    if (!njInit() || allocations != 0) return 1;
    njSetPlanes(1);
    for (int i = 0; i < 18; ++i) {
        int expected = 129;
        if (i < 16) {
            build(i + 1, 4, 8);
        } else {
            // An 8-bit prefix aligns the 11-bit DC payload to the next byte.
            // All ones exercise 0xff stuffing. All zeros represent -2047.
            build(8, 11, i == 16 ? 2047 : 0);
            expected = i == 16 ? 255 : 0;
        }
        for (int scale = 0; scale <= 2; ++scale) {
            int w, h, stride;
            njSetScale(scale);
            allocations = 0;
            if (njDecode(jpeg, size) != NJ_OK || allocations != 1) return 2;
            const unsigned char *p = njGetPlane(0, &w, &h, &stride);
            if (!p || w != (16 >> scale) || h != (8 >> scale)) return 3;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    if (p[y * stride + x] != expected) return 4;
            njDone();
        }
    }
    puts("PASS 54 JPEG scans, byte stuffing, restart, table redefinition and plane allocation");
    return 0;
}
