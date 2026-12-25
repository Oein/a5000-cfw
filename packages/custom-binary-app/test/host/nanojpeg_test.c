// Compile with platform/a5000-inproc/nanojpeg.c and -Iplatform/a5000-inproc -std=c99.
// Synthetic, single-component JPEG. Give DC and EOB each possible code length.
// Test table replacement, fast and long codes, byte stuffing and restart markers.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nanojpeg.h"

static unsigned char jpeg[4608];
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

struct StreamCheck {
    int expected, width, height, rows, stopRow, failAt, errors;
};

static int read_at(void *opaque, unsigned char *dst, int bytes, int offset) {
    const struct StreamCheck *s = opaque;
    if (offset < 0 || bytes < 0 || (unsigned)offset > size || (unsigned)bytes > size - offset)
        return 0;
    if (s->failAt >= 0 && offset + bytes > s->failAt) return 0;
    memcpy(dst, jpeg + offset, bytes);
    return 1;
}

static int see_rows(struct StreamCheck *s, int row, int w, int h,
                    const unsigned char *pixels, int channels) {
    if (w != s->width || h != s->height) ++s->errors;
    if (row < 0) {
        if (pixels || s->rows != -1) ++s->errors;
        s->rows = 0;
        return 1;
    }
    if (row != s->rows++) ++s->errors;
    for (int i = 0; i < w * channels; ++i)
        if (pixels[i] != s->expected) ++s->errors;
    return row != s->stopRow;
}

static int rgb_row(void *opaque, int row, int w, int h, const unsigned char *pixels) {
    return see_rows(opaque, row, w, h, pixels, 3);
}

static int plane_row(void *opaque, int row, int w, int h, int cw,
                     const unsigned char *const *planes) {
    struct StreamCheck *s = opaque;
    if (cw || (planes && (planes[1] || planes[2]))) ++s->errors;
    return see_rows(s, row, w, h, planes ? planes[0] : 0, 1);
}

static void pad_header(unsigned bytes) {
    memmove(jpeg + 2 + bytes, jpeg + 2, size - 2);
    const unsigned old_size = size;
    size = 2;
    marker(0xe3, bytes - 2);
    while (size < bytes + 2) put(0);
    size = old_size + bytes;
}

static int test_streams(void) {
    for (int bits = 1; bits <= 16; ++bits) {
        build(bits, 4, 8);
        const unsigned padding = 3940 + bits;
        pad_header(padding);
        struct StreamCheck rgb = {129, 16, 8, -1, -1, -1, 0};
        if (njDecodeStream(size, read_at, rgb_row, &rgb, 128) != NJ_OK ||
            rgb.errors || rgb.rows != 8) return 0;
        njDone();
        struct StreamCheck plane = {129, 8, 4, -1, -1, -1, 0};
        if (njDecodePlaneStream(size, read_at, plane_row, &plane, 128) != NJ_OK ||
            plane.errors || plane.rows != 4) return 0;
        njDone();
        plane.rows = -1;
        plane.stopRow = 1;
        if (njDecodePlaneStream(size, read_at, plane_row, &plane, 128) == NJ_OK ||
            plane.errors || plane.rows != 2) return 0;
        njDone();
        rgb.rows = -1;
        rgb.failAt = 4096;
        if (njDecodeStream(size, read_at, rgb_row, &rgb, 128) == NJ_OK) return 0;
        njDone();
    }
    return 1;
}

static int asymmetric_chroma(void) {
    size = 0;
    put(255); put(0xd8);
    marker(0xdb, 67); put(0);
    for (int i = 0; i < 64; ++i) put(1);
    marker(0xc0, 17); put(8); put(0); put(16); put(0); put(16); put(3);
    put(1); put(0x22); put(0);
    put(2); put(0x11); put(0);
    put(3); put(0x12); put(0);
    table(0, 1, 0);
    table(16, 1, 0);
    marker(0xda, 12); put(3);
    put(1); put(0); put(2); put(0); put(3); put(0);
    put(0); put(63); put(0);
    // One MCU, seven zero DC/EOB pairs, and two pad bits.
    put(0); put(3); put(255); put(0xd9);

    njSetPlanes(1); njSetScale(1);
    if (njDecode(jpeg, size) != NJ_OK || njHasPairedChroma()) return 0;
    njDone();

    struct StreamCheck plane = {128, 8, 8, -1, -1, -1, 0};
    if (njDecodePlaneStream(size, read_at, plane_row, &plane, 256) != NJ_UNSUPPORTED ||
        plane.rows != -1) return 0;
    njDone();

    // The JPEG itself is valid. The general RGB decoder can upsample each
    // component on its own and produces the expected pixels.
    njSetPlanes(0); njSetScale(0);
    if (njDecode(jpeg, size) != NJ_OK || njGetImageSize() != 16 * 16 * 3) return 0;
    const unsigned char *rgb = njGetImage();
    for (int i = 0; i < njGetImageSize(); ++i) if (rgb[i] != 128) return 0;
    njDone();
    return 1;
}

static int scan_without_frame(void) {
    size = 0;
    put(255); put(0xd8);
    marker(0xda, 6); put(0); put(0); put(63); put(0);
    put(255); put(0xd9);

    if (njDecode(jpeg, size) != NJ_SYNTAX_ERROR) return 0;
    njDone();

    struct StreamCheck check = {0, 0, 0, -1, -1, -1, 0};
    if (njDecodeStream(size, read_at, rgb_row, &check, 256) != NJ_SYNTAX_ERROR ||
        check.rows != -1) return 0;
    njDone();
    if (njDecodePlaneStream(size, read_at, plane_row, &check, 256) != NJ_SYNTAX_ERROR ||
        check.rows != -1) return 0;
    njDone();
    return 1;
}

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
    if (!test_streams()) return 5;
    if (!asymmetric_chroma()) return 6;
    if (!scan_without_frame()) return 7;
    puts("PASS buffered and streamed scans reject SOS before a frame header");
    puts("PASS asymmetric chroma uses independent RGB upsampling and rejects paired planar output");
    puts("PASS 64 streaming RGB, planar, callback-stop and I/O-error checks");
    puts("PASS 54 JPEG scans, byte stuffing, restart, table redefinition and plane allocation");
    return 0;
}
