/*
 * CXD90014 YC codec: 2:1 compressed YC 4:2:2 rows in DRAM (a5000).
 *
 * av-cam.bin 1.10 drives two groups of codec units.  Readers: base table
 * 0x43B2DBCC, setter 438BC728, panel YUV 0xF3442000 (second stage
 * 0xF3448000), line YUV 0xF3443000 (0xF3449000).  Writers: base table
 * 0x43B2DC0C, setter 438BC7C8, RC live-view output 0xF388E000, VFX movie
 * output 0xF3802000 / 0xF3902000.  Unit registers:
 *   +0x0C status, +0x10/+0x1C/+0x20 reset, +0x18 mode [?], +0x24 bypass
 *   (1 for a packed 2 B/px layer, 0 for the 1 B/px layer, 438F6F6C..6FA8),
 *   +0x28 bytes per row, +0x2C rows, +0x30/+0x34 offsets / 4 [?].
 *   A bypassed unit keeps stale +0x28/+0x2C values.
 * The RC memory check (437714A6..437714D4) asks for pitch * lines * 2 bytes
 * and halves it for the same "1 B/px" output mode: the buffer holds 4:2:2
 * samples at half size, not a luma plane (docs/RE/playback/0001).
 *
 * PRIVATE, SYNTHETIC LAYOUT.  Sony's bit layout is NOT known: the ARM never
 * parses it and no dump of a real buffer is available.  The layout below is
 * ours; it only has to agree between the writer and the reader models.
 * Colour is carried through it, the loss is this code's, not the hardware's.
 *
 * Block = 8 pixels (16 bytes Cb Y Cr Y ...) -> 8 bytes.
 *   b0 <= b1: Y end points b0..b1, 8 x 4-bit indices in b2..b5 (LSB first),
 *             one Cb, Cr pair in b6, b7 (stored ^ 0x80)
 *   b0 >  b1: Y end points b1..b0, 8 x 3-bit indices in b2..b4, two Cb, Cr
 *             pairs (pixels 0..3, 4..7), 6 bits each (stored ^ 0x20)
 * An all-zero block is black, as in memory nothing has written yet.
 */
#ifndef HW_MISC_CXD90014_YCC_H
#define HW_MISC_CXD90014_YCC_H

#define CXD_YCC_PIXELS      8
#define CXD_YCC_BLOCK       8       /* bytes per compressed block */

#define CXD_YCC_BYPASS      0x24
#define CXD_YCC_BYTES       0x28

static inline void cxd_ycc_unpack(const uint8_t *in, uint8_t *out)
{
    unsigned a = in[0], b = in[1];

    if (a <= b) {
        for (int i = 0; i < 8; i++) {
            unsigned v = (in[2 + i / 2] >> (4 * (i & 1))) & 15;
            out[2 * i + 1] = a + (v * (b - a) + 7) / 15;
            out[2 * i] = in[6 + (i & 1)] ^ 0x80;
        }
    } else {
        uint32_t y = in[2] | in[3] << 8 | in[4] << 16;
        uint32_t c = in[5] | in[6] << 8 | in[7] << 16;
        for (int i = 0; i < 8; i++) {
            unsigned v = (y >> (3 * i)) & 7;
            out[2 * i + 1] = b + (v * (a - b) + 3) / 7;
            v = ((c >> (6 * ((i / 4) * 2 + (i & 1)))) & 63) ^ 0x20;
            out[2 * i] = v << 2;
        }
    }
}

static inline unsigned cxd_ycc_error(const uint8_t *px, const uint8_t *code)
{
    uint8_t got[16];
    unsigned sum = 0;

    cxd_ycc_unpack(code, got);
    for (int i = 0; i < 16; i++) {
        int d = px[i] - got[i];
        sum += d * d;
    }
    return sum;
}

static inline void cxd_ycc_pack(const uint8_t *px, uint8_t *out)
{
    unsigned lo = 255, hi = 0, sum[2][2] = { { 0 } };
    uint8_t one[8] = { 0 }, two[8] = { 0 };

    for (int i = 0; i < 8; i++) {
        lo = MIN(lo, px[2 * i + 1]);
        hi = MAX(hi, px[2 * i + 1]);
        sum[i / 4][i & 1] += px[2 * i];
    }
    unsigned range = hi - lo;

    one[0] = lo;
    one[1] = hi;
    for (int i = 0; range && i < 8; i++) {
        unsigned v = ((px[2 * i + 1] - lo) * 15 + range / 2) / range;
        one[2 + i / 2] |= v << (4 * (i & 1));
    }
    one[6] = ((sum[0][0] + sum[1][0] + 2) / 4) ^ 0x80;
    one[7] = ((sum[0][1] + sum[1][1] + 2) / 4) ^ 0x80;
    memcpy(out, one, 8);
    if (!range) {
        return;
    }

    uint32_t y = 0, c = 0;
    for (int i = 0; i < 8; i++) {
        y |= (((px[2 * i + 1] - lo) * 7 + range / 2) / range) << (3 * i);
    }
    for (int i = 0; i < 4; i++) {
        unsigned v = MIN(((sum[i / 2][i & 1] + 1) / 2 + 2) >> 2, 63u);
        c |= (v ^ 0x20) << (6 * i);
    }
    two[0] = hi;
    two[1] = lo;
    two[2] = y;
    two[3] = y >> 8;
    two[4] = y >> 16;
    two[5] = c;
    two[6] = c >> 8;
    two[7] = c >> 16;
    if (cxd_ycc_error(px, two) < cxd_ycc_error(px, one)) {
        memcpy(out, two, 8);
    }
}

#endif
