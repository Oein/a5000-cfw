/*
 * CXD90014 SA0 H.264 recorder (opt-in: avc-mp4-spans=on for MP4,
 * avc-interlaced-fixture=on for AVCHD 60i).
 *
 * The host prepares every access unit up to its slice data.  A request is a
 * slot of 0x900 bytes at input + 0x11C, index (sequence - 1) & 7:
 *   +0x14 units of 12 bytes {bus address, bits, kind}, +0x104 their number,
 *   +0x174/+0x178 size of the picture in macroblocks.
 * Kinds: 0 SPS, 1 PPS, 2 SEI, 3 slice header, 4 access unit delimiter,
 * 7 buffering period SEI.  A unit starts with its NAL header byte and has
 * neither a start code nor emulation prevention bytes.  The slice header ends
 * with the CABAC alignment bits.  docs/RE/movie/0005, docs/RE/playback/0007.
 *
 * The model adds start codes (AVCHD) or 4-byte lengths (MP4), emulation
 * prevention and the slice data of a test picture [H]: eight colour bars, and
 * in the middle one macroblock as a mark.  Its place are the low four bits of
 * the picture order count, white or black is the next bit, so order and
 * parity of the pictures can be seen.  The mark and the start of each bar are
 * I_PCM.  Intra prediction without residual gives the rest of an I picture
 * and, in P and B pictures, removes the marks of other pictures; everything
 * else there is skipped.  A P or B picture then has about 500 bytes.  The
 * stream must stay small: the guest's CPUs share the time that -icount
 * allows, and a late V task ends a 60i recording (docs/RE/movie/0004 section
 * 9).
 */
#define SA_AVCE_SLOTS       0x11c
#define SA_AVCE_SLOT_SIZE   0x900
#define SA_AVCE_UNITS       20
#define SA_AVCE_UNIT_MAX    0x400
#define SA_AVCE_LANE        16

typedef struct SaCabac {
    GByteArray *out;
    uint32_t low, range, outstanding;
    unsigned used;                  /* bits in the last byte, 8: full */
    bool first;
    uint8_t state[128], mps[128];   /* by context index */
} SaCabac;

/* Table 9-44 */
static const uint8_t sa_cabac_range_lps[64][4] = {
    { 128, 176, 208, 240 }, { 128, 167, 197, 227 },
    { 128, 158, 187, 216 }, { 123, 150, 178, 205 },
    { 116, 142, 169, 195 }, { 111, 135, 160, 185 },
    { 105, 128, 152, 175 }, { 100, 122, 144, 166 },
    { 95, 116, 137, 158 }, { 90, 110, 130, 150 },
    { 85, 104, 123, 142 }, { 81, 99, 117, 135 },
    { 77, 94, 111, 128 }, { 73, 89, 105, 122 },
    { 69, 85, 100, 116 }, { 66, 80, 95, 110 },
    { 62, 76, 90, 104 }, { 59, 72, 86, 99 },
    { 56, 69, 81, 94 }, { 53, 65, 77, 89 },
    { 51, 62, 73, 85 }, { 48, 59, 69, 80 },
    { 46, 56, 66, 76 }, { 43, 53, 63, 72 },
    { 41, 50, 59, 69 }, { 39, 48, 56, 65 },
    { 37, 45, 54, 62 }, { 35, 43, 51, 59 },
    { 33, 41, 48, 56 }, { 32, 39, 46, 53 },
    { 30, 37, 43, 50 }, { 29, 35, 41, 48 },
    { 27, 33, 39, 45 }, { 26, 31, 37, 43 },
    { 24, 30, 35, 41 }, { 23, 28, 33, 39 },
    { 22, 27, 32, 37 }, { 21, 26, 30, 35 },
    { 20, 24, 29, 33 }, { 19, 23, 27, 31 },
    { 18, 22, 26, 30 }, { 17, 21, 25, 28 },
    { 16, 20, 23, 27 }, { 15, 19, 22, 25 },
    { 14, 18, 21, 24 }, { 14, 17, 20, 23 },
    { 13, 16, 19, 22 }, { 12, 15, 18, 21 },
    { 12, 14, 17, 20 }, { 11, 14, 16, 19 },
    { 11, 13, 15, 18 }, { 10, 12, 15, 17 },
    { 10, 12, 14, 16 }, { 9, 11, 13, 15 },
    { 9, 11, 12, 14 }, { 8, 10, 12, 14 },
    { 8, 9, 11, 13 }, { 7, 9, 11, 12 },
    { 7, 9, 10, 12 }, { 7, 8, 10, 11 },
    { 6, 8, 9, 11 }, { 6, 7, 9, 10 },
    { 6, 7, 8, 9 }, { 2, 2, 2, 2 },
};

/* Table 9-45; the MPS transition is one up, at most 62. */
static const uint8_t sa_cabac_next_lps[64] = {
    0, 0, 1, 2, 2, 4, 4, 5, 6, 7, 8, 9, 9, 11, 11, 12,
    13, 13, 15, 15, 16, 16, 18, 18, 19, 19, 21, 21, 22, 22, 23, 24,
    24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30, 31, 32, 32, 33,
    33, 33, 34, 34, 35, 35, 35, 36, 36, 36, 37, 37, 37, 38, 38, 63,
};

/* Initial values m, n of the contexts in use: I, then cabac_init_idc 0-2. */
static const struct {
    uint8_t context;
    int8_t value[4][2];
} sa_cabac_contexts[] = {
    { 3, { { 20, -15 }, { 20, -15 },
        { 20, -15 }, { 20, -15 } } },
    { 4, { { 2, 54 }, { 2, 54 },
        { 2, 54 }, { 2, 54 } } },
    { 5, { { 3, 74 }, { 3, 74 },
        { 3, 74 }, { 3, 74 } } },
    { 6, { { -28, 127 }, { -28, 127 },
        { -28, 127 }, { -28, 127 } } },
    { 7, { { -23, 104 }, { -23, 104 },
        { -23, 104 }, { -23, 104 } } },
    { 9, { { -1, 54 }, { -1, 54 },
        { -1, 54 }, { -1, 54 } } },
    { 10, { { 7, 51 }, { 7, 51 },
        { 7, 51 }, { 7, 51 } } },
    { 11, { { 0, 0 }, { 23, 33 },
        { 22, 25 }, { 29, 16 } } },
    { 12, { { 0, 0 }, { 23, 2 },
        { 34, 0 }, { 25, 0 } } },
    { 13, { { 0, 0 }, { 21, 0 },
        { 16, 0 }, { 14, 0 } } },
    { 14, { { 0, 0 }, { 1, 9 },
        { -2, 9 }, { -10, 51 } } },
    { 17, { { 0, 0 }, { 5, 57 },
        { 2, 65 }, { 26, 16 } } },
    { 18, { { 0, 0 }, { -13, 78 },
        { -6, 71 }, { -4, 85 } } },
    { 19, { { 0, 0 }, { -11, 65 },
        { -13, 79 }, { -24, 102 } } },
    { 20, { { 0, 0 }, { 1, 62 },
        { 5, 52 }, { 5, 57 } } },
    { 24, { { 0, 0 }, { 18, 64 },
        { 26, 34 }, { 20, 40 } } },
    { 25, { { 0, 0 }, { 9, 43 },
        { 19, 22 }, { 20, 10 } } },
    { 26, { { 0, 0 }, { 29, 0 },
        { 40, 0 }, { 29, 0 } } },
    { 27, { { 0, 0 }, { 26, 67 },
        { 57, 2 }, { 54, 0 } } },
    { 28, { { 0, 0 }, { 16, 90 },
        { 41, 36 }, { 37, 42 } } },
    { 29, { { 0, 0 }, { 9, 104 },
        { 26, 69 }, { 12, 97 } } },
    { 30, { { 0, 0 }, { -46, 127 },
        { -45, 127 }, { -32, 127 } } },
    { 31, { { 0, 0 }, { -20, 104 },
        { -15, 101 }, { -22, 117 } } },
    { 32, { { 0, 0 }, { 1, 67 },
        { -4, 76 }, { -2, 74 } } },
    { 33, { { 0, 0 }, { -13, 78 },
        { -6, 71 }, { -4, 85 } } },
    { 34, { { 0, 0 }, { -11, 65 },
        { -13, 79 }, { -24, 102 } } },
    { 35, { { 0, 0 }, { 1, 62 },
        { 5, 52 }, { 5, 57 } } },
    { 60, { { 0, 41 }, { 0, 41 },
        { 0, 41 }, { 0, 41 } } },
    { 64, { { -9, 83 }, { -9, 83 },
        { -9, 83 }, { -9, 83 } } },
    { 65, { { 4, 86 }, { 4, 86 },
        { 4, 86 }, { 4, 86 } } },
    { 66, { { 0, 97 }, { 0, 97 },
        { 0, 97 }, { 0, 97 } } },
    { 67, { { -7, 72 }, { -7, 72 },
        { -7, 72 }, { -7, 72 } } },
    { 85, { { -17, 123 }, { -7, 92 },
        { 0, 80 }, { 11, 80 } } },
    { 86, { { -12, 115 }, { -5, 89 },
        { -5, 89 }, { 5, 76 } } },
    { 87, { { -16, 122 }, { -7, 96 },
        { -7, 94 }, { 2, 84 } } },
    { 88, { { -11, 115 }, { -13, 108 },
        { -4, 92 }, { 5, 78 } } },
};

static void sa_cabac_bit(SaCabac *c, unsigned bit)
{
    if (c->used == 8) {
        uint8_t zero = 0;

        g_byte_array_append(c->out, &zero, 1);
        c->used = 0;
    }
    c->out->data[c->out->len - 1] |= bit << (7 - c->used++);
}

static void sa_cabac_put(SaCabac *c, unsigned bit)
{
    if (c->first) {
        c->first = false;
    } else {
        sa_cabac_bit(c, bit);
    }
    for (; c->outstanding; c->outstanding--) {
        sa_cabac_bit(c, !bit);
    }
}

static void sa_cabac_renorm(SaCabac *c)
{
    while (c->range < 256) {
        if (c->low < 256) {
            sa_cabac_put(c, 0);
        } else if (c->low >= 512) {
            c->low -= 512;
            sa_cabac_put(c, 1);
        } else {
            c->low -= 256;
            c->outstanding++;
        }
        c->range <<= 1;
        c->low <<= 1;
    }
}

static void sa_cabac_restart(SaCabac *c)
{
    c->low = 0;
    c->range = 510;
    c->first = true;
    c->outstanding = 0;
}

static void sa_cabac_init(SaCabac *c, GByteArray *out, const SaAvcSlice *slice)
{
    unsigned column = slice->type == 2 ? 0 : 1 + slice->cabac_init;

    c->out = out;
    c->used = 8;
    sa_cabac_restart(c);
    for (unsigned i = 0; i < ARRAY_SIZE(sa_cabac_contexts); i++) {
        const int8_t *v = sa_cabac_contexts[i].value[column];
        int state = MAX(1, MIN(126, ((v[0] * slice->qp) >> 4) + v[1]));
        unsigned context = sa_cabac_contexts[i].context;

        c->mps[context] = state > 63;
        c->state[context] = state > 63 ? state - 64 : 63 - state;
    }
}

static void sa_cabac_encode(SaCabac *c, unsigned context, unsigned bin)
{
    uint8_t *state = &c->state[context];
    uint32_t lps = sa_cabac_range_lps[*state][c->range >> 6 & 3];

    c->range -= lps;
    if (bin != c->mps[context]) {
        c->low += c->range;
        c->range = lps;
        c->mps[context] ^= !*state;
        *state = sa_cabac_next_lps[*state];
    } else {
        *state = MIN(*state + 1, 62);
    }
    sa_cabac_renorm(c);
}

/* A terminating one also flushes; its last bit is the stop bit of a slice. */
static void sa_cabac_terminate(SaCabac *c, unsigned bin)
{
    c->range -= 2;
    if (bin) {
        c->low += c->range;
        c->range = 2;
    }
    sa_cabac_renorm(c);
    if (bin) {
        sa_cabac_put(c, c->low >> 9 & 1);
        sa_cabac_bit(c, c->low >> 8 & 1);
        sa_cabac_bit(c, 1);
    }
}

typedef enum SaAvceMb { SA_MB_NONE, SA_MB_SKIP, SA_MB_PCM, SA_MB_INTRA } SaAvceMb;

enum {
    SA_AVCHD_WIDTH = 1920,
    SA_FIELD_ROWS = 540,
    SA_FIELD_CODED_ROWS = 544,
    SA_FRAME_ROWS = 1080,
    SA_FRAME_CODED_ROWS = 1088,
    SA_24P_SOURCE_ROWS = 648,
    SA_AVCHD_PITCH = 1920,
    SA_AVCHD_SLOT_SIZE = 0x200000,
    SA_FIELD_BOTTOM_OFFSET = 0xfd400,
};

/* Scale packed YC to visible rows, then pad to the coded height. */
static void sa_avce_scene_planes(const uint8_t *packed, uint8_t *planes,
                                 unsigned width, unsigned rows,
                                 unsigned pitch, unsigned visible_rows,
                                 unsigned coded_rows)
{
    unsigned pixels = width * coded_rows;

    for (unsigned y = 0; y < coded_rows; y += 2) {
        unsigned even_row = MIN(y, visible_rows - 1) * rows / visible_rows;
        unsigned odd_row = MIN(y + 1, visible_rows - 1) * rows / visible_rows;
        const uint8_t *even = packed + even_row * pitch;
        const uint8_t *odd = packed + odd_row * pitch;

        for (unsigned x = 0; x < width; x += CXD_YCC_BLOCK) {
            uint8_t top[2 * CXD_YCC_BLOCK], bottom[2 * CXD_YCC_BLOCK];
            unsigned chroma = y / 2 * (width / 2) + x / 2;

            cxd_ycc_unpack(even + x, top);
            cxd_ycc_unpack(odd + x, bottom);
            for (unsigned i = 0; i < CXD_YCC_BLOCK; i++) {
                planes[y * width + x + i] = top[2 * i + 1];
                planes[(y + 1) * width + x + i] = bottom[2 * i + 1];
            }
            for (unsigned i = 0; i < CXD_YCC_BLOCK / 2; i++) {
                planes[pixels + chroma + i] = (top[4 * i] + bottom[4 * i] + 1) / 2;
                planes[5 * pixels / 4 + chroma + i] =
                    (top[4 * i + 2] + bottom[4 * i + 2] + 1) / 2;
            }
        }
    }
}

/* The zero-residual intra modes copy reconstructed samples from above or
 * from the left. They are usable only when they reconstruct all three planes. */
static bool sa_avce_scene_predicts(const uint8_t *pixels, unsigned x,
                                  unsigned y, unsigned coded_rows,
                                  bool horizontal, bool chroma_only)
{
    if (chroma_only) {
        pixels += SA_AVCHD_WIDTH * coded_rows;
    }
    for (unsigned plane = chroma_only ? 1 : 0; plane < 3; plane++) {
        unsigned block = plane ? 8 : 16;
        unsigned width = plane ? SA_AVCHD_WIDTH / 2 : SA_AVCHD_WIDTH;
        unsigned rows = plane ? coded_rows / 2 : coded_rows;
        const uint8_t *at = pixels + y * block * width + x * block;

        for (unsigned row = 0; row < block; row++) {
            const uint8_t *line = at + row * width;

            if (horizontal) {
                for (unsigned col = 0; col < block; col++) {
                    if (line[col] != line[-1]) {
                        return false;
                    }
                }
            } else if (memcmp(line, at - width, block)) {
                return false;
            }
        }
        pixels += width * rows;
    }
    return true;
}

enum {
    SA_AVCE_LUMA_VERTICAL = 0,
    SA_AVCE_LUMA_HORIZONTAL = 1,
    SA_AVCE_LUMA_PLANE = 3,
    SA_AVCE_LUMA_ERROR = 4,
};

/*
 * Intra16x16 plane prediction can encode a gradual luma change without
 * coefficients. Compare against the reconstructed neighbours, retaining
 * the prediction for subsequent macroblocks only when it fits.
 */
static bool sa_avce_scene_luma(uint8_t *pixels, unsigned x, unsigned y,
                               unsigned mode)
{
    uint8_t *at = pixels + y * 16 * SA_AVCHD_WIDTH + x * 16;
    uint8_t predicted[16][16];
    const uint8_t *top = at - (y ? SA_AVCHD_WIDTH : 0);
    int a = 0, b = 0, c = 0;

    if (mode == SA_AVCE_LUMA_PLANE) {
        int h = 0, v = 0;

        for (int i = 1; i <= 8; i++) {
            h += i * (top[7 + i] - top[7 - i]);
            v += i * (at[(7 + i) * SA_AVCHD_WIDTH - 1] -
                      at[(7 - i) * SA_AVCHD_WIDTH - 1]);
        }
        a = 16 * (top[15] + at[15 * SA_AVCHD_WIDTH - 1]);
        b = (5 * h + 32) >> 6;
        c = (5 * v + 32) >> 6;
    }

    for (int row = 0; row < 16; row++) {
        const uint8_t *line = at + row * SA_AVCHD_WIDTH;

        for (int col = 0; col < 16; col++) {
            int sample;

            if (mode == SA_AVCE_LUMA_PLANE) {
                sample = CLAMP((a + b * (col - 7) + c * (row - 7) + 16) >> 5,
                               0, 255);
            } else {
                sample = mode == SA_AVCE_LUMA_HORIZONTAL ? line[-1] : top[col];
            }
            if (abs(sample - line[col]) > SA_AVCE_LUMA_ERROR) {
                return false;
            }
            predicted[row][col] = sample;
        }
    }
    for (unsigned row = 0; row < 16; row++) {
        memcpy(at + row * SA_AVCHD_WIDTH, predicted[row], 16);
    }
    return true;
}

static bool sa_avce_scene_modes(uint8_t *pixels, unsigned x, unsigned y,
                                unsigned coded_rows, unsigned *luma,
                                bool *horizontal)
{
    if (y && sa_avce_scene_predicts(pixels, x, y, coded_rows, false, false)) {
        *luma = SA_AVCE_LUMA_VERTICAL;
        *horizontal = false;
        return true;
    }
    if (x && sa_avce_scene_predicts(pixels, x, y, coded_rows, true, false)) {
        *luma = SA_AVCE_LUMA_HORIZONTAL;
        *horizontal = true;
        return true;
    }

    bool chroma_above = y &&
        sa_avce_scene_predicts(pixels, x, y, coded_rows, false, true);
    bool chroma_left = x &&
        sa_avce_scene_predicts(pixels, x, y, coded_rows, true, true);
    if (!chroma_above && !chroma_left) {
        return false;
    }

    *horizontal = !chroma_above;
    if (x && y && sa_avce_scene_luma(pixels, x, y, SA_AVCE_LUMA_PLANE)) {
        *luma = SA_AVCE_LUMA_PLANE;
        return true;
    }
    if (y && sa_avce_scene_luma(pixels, x, y, SA_AVCE_LUMA_VERTICAL)) {
        *luma = SA_AVCE_LUMA_VERTICAL;
        return true;
    }
    if (x && sa_avce_scene_luma(pixels, x, y, SA_AVCE_LUMA_HORIZONTAL)) {
        *luma = SA_AVCE_LUMA_HORIZONTAL;
        return true;
    }
    return false;
}

static void sa_avce_emit_pcm(SaCabac *c, const uint8_t *samples)
{
    g_byte_array_append(c->out, samples, 384);
    c->used = 8;
    sa_cabac_restart(c);
}

static void sa_avce_scene_pcm(SaCabac *c, const uint8_t *pixels,
                              unsigned x, unsigned y, unsigned coded_rows)
{
    uint8_t samples[384];
    uint8_t *out = samples;

    for (unsigned plane = 0; plane < 3; plane++) {
        unsigned block = plane ? 8 : 16;
        unsigned width = plane ? SA_AVCHD_WIDTH / 2 : SA_AVCHD_WIDTH;
        unsigned rows = plane ? coded_rows / 2 : coded_rows;
        const uint8_t *at = pixels + y * block * width + x * block;

        for (unsigned row = 0; row < block; row++) {
            memcpy(out, at + row * width, block);
            out += block;
        }
        pixels += width * rows;
    }
    sa_avce_emit_pcm(c, samples);
}

/* I_PCM macroblock of bar @bar; @luma 0: the luma of the bar. */
static void sa_avce_pcm(SaCabac *c, unsigned bar, uint8_t luma)
{
    static const uint8_t bars[8][3] = {     /* 75 %, BT.709 */
        { 180, 128, 128 }, { 168, 44, 136 }, { 145, 147, 44 }, { 133, 63, 52 },
        { 63, 193, 204 }, { 51, 109, 212 }, { 28, 212, 120 }, { 16, 128, 128 },
    };
    uint8_t samples[384];

    memset(samples, luma ? luma : bars[bar][0], 256);
    memset(samples + 256, bars[bar][1], 64);
    memset(samples + 320, bars[bar][2], 64);
    sa_avce_emit_pcm(c, samples);
}

/* Slice data of one field or frame after the slice header in @out. */
static void sa_avce_slice_data(GByteArray *out, const SaAvcSlice *slice,
                               unsigned width, unsigned height,
                               uint8_t *pixels)
{
    g_autofree uint8_t *above = g_new0(uint8_t, width);
    unsigned middle = height / 2, lane = (width - SA_AVCE_LANE) / 2;
    unsigned mark = lane + slice->poc % SA_AVCE_LANE;
    uint8_t mark_luma = slice->poc & SA_AVCE_LANE ? 16 : 235;
    bool intra = slice->type == 2;
    unsigned skip = slice->type == 1 ? 24 : 11;
    SaCabac c;

    sa_cabac_init(&c, out, slice);
    for (unsigned mb = 0; mb < width * height; mb++) {
        unsigned x = mb % width, y = mb / width, bar = x * 8 / width;
        uint8_t a = x ? above[x - 1] : SA_MB_NONE, b = above[x];
        bool marked = x == mark && y == middle;
        /* In an I picture the bar goes on below the mark. */
        bool pcm = marked || (intra && ((x == mark && y == middle + 1) ||
                              (!y && (!x || (x - 1) * 8 / width != bar))));
        bool skipped = !intra && (y != middle || x < lane ||
                                  x >= lane + SA_AVCE_LANE);
        /* Number of neighbours with a type other than skip. */
        unsigned coded = (a > SA_MB_SKIP) + (b > SA_MB_SKIP);
        unsigned type = 3 + coded;      /* contexts of the I types */
        unsigned type_next = 3;
        bool horizontal = !y;
        unsigned luma = horizontal ? SA_AVCE_LUMA_HORIZONTAL :
                                     SA_AVCE_LUMA_VERTICAL;

        if (pixels) {
            pcm = !sa_avce_scene_modes(pixels, x, y, height * 16,
                                       &luma, &horizontal);
            skipped = false;
        }
        if (!intra) {
            sa_cabac_encode(&c, skip + coded, skipped);
        }
        if (!skipped && slice->type == 0) {
            sa_cabac_encode(&c, 14, 1);
            type = type_next = 17;
        } else if (!skipped && slice->type == 1) {
            sa_cabac_encode(&c, 27 + coded, 1);
            sa_cabac_encode(&c, 30, 1);
            sa_cabac_encode(&c, 31, 1);
            sa_cabac_encode(&c, 32, 1);
            sa_cabac_encode(&c, 32, 0);
            sa_cabac_encode(&c, 32, 1);
            type = type_next = 32;
        }
        if (!skipped) {
            sa_cabac_encode(&c, type, 1);
            sa_cabac_terminate(&c, pcm);
        }
        if (pcm) {
            if (pixels) {
                sa_avce_scene_pcm(&c, pixels, x, y, height * 16);
            } else {
                sa_avce_pcm(&c, bar, marked ? mark_luma : 0);
            }
        } else if (!skipped) {
            /*
             * Intra16x16 without coefficients. Chroma copies from the
             * left (mode 1) or from above (mode 2).
             */
            unsigned step = intra ? 3 : 1;

            sa_cabac_encode(&c, type_next + step, 0);
            sa_cabac_encode(&c, type_next + step + 1, 0);
            sa_cabac_encode(&c, type_next + (intra ? 6 : 3), luma >> 1);
            sa_cabac_encode(&c, type_next + (intra ? 7 : 3), luma & 1);
            sa_cabac_encode(&c, 64 + (a == SA_MB_INTRA) + (b == SA_MB_INTRA),
                            1);
            sa_cabac_encode(&c, 67, !horizontal);
            if (!horizontal) {
                sa_cabac_encode(&c, 67, 0);
            }
            sa_cabac_encode(&c, 60, 0);     /* same quantizer */
            /* luma DC: none; I_PCM and no neighbour count as coded */
            sa_cabac_encode(&c, 85 + (a == SA_MB_NONE || a == SA_MB_PCM) +
                            2 * (b == SA_MB_NONE || b == SA_MB_PCM), 0);
        }
        above[x] = pcm ? SA_MB_PCM : skipped ? SA_MB_SKIP : SA_MB_INTRA;
        sa_cabac_terminate(&c, mb == width * height - 1);
    }
}

/*
 * Append one NAL unit with emulation prevention bytes, behind a start code or
 * behind its length (@mp4).
 */
static void sa_avce_nal(GByteArray *out, const uint8_t *data, uint32_t size,
                        bool mp4)
{
    static const uint8_t start_code[] = { 0, 0, 0, 1 }, prevention = 3;
    unsigned zeros = 0, start = out->len;

    g_byte_array_append(out, start_code, sizeof(start_code));
    for (uint32_t i = 0; i < size; i++) {
        if (zeros >= 2 && data[i] <= 3) {
            g_byte_array_append(out, &prevention, 1);
            zeros = 0;
        }
        g_byte_array_append(out, &data[i], 1);
        zeros = data[i] ? 0 : zeros + 1;
    }
    if (mp4) {
        stl_be_p(out->data + start, out->len - start - sizeof(start_code));
    }
}

/*
 * Build the access unit of request slot @slot (physical address) in @out and
 * its part of the report: units, number, class and reference flag.  Unit
 * addresses in @report are offsets in @out.  For MP4 the ARM cuts the access
 * unit at the delimiter (kind 4): what is before it is the configuration, the
 * rest is the sample (4389cb8c, 4389cbf8).
 */
static bool sa_avce_access_unit(CxdSaState *s, uint64_t slot, GByteArray *out,
                                uint8_t *report)
{
    uint32_t count = sa_rd32(slot + 0x104);
    uint32_t width = sa_rd32(slot + 0x174), height = sa_rd32(slot + 0x178);
    SaAvcSlice slice;
    bool done = false;

    if (count > SA_AVCE_UNITS || width < SA_AVCE_LANE || width > 120 ||
        height < 4 || height > 68) {
        return false;
    }
    for (unsigned i = 0; i < count; i++) {
        uint64_t unit = slot + 0x14 + 12 * i;
        uint32_t bus = sa_rd32(unit), bits = sa_rd32(unit + 4);
        uint32_t kind = sa_rd32(unit + 8), start = out->len;
        g_autoptr(GByteArray) nal = g_byte_array_new();

        if (done || (bits & 7) || bits < 16 || bits / 8 > SA_AVCE_UNIT_MAX ||
            (bus & 0x60000000)) {
            return false;
        }
        g_byte_array_set_size(nal, bits / 8);
        cpu_physical_memory_read(zj_pa(bus), nal->data, nal->len);
        if (kind == 0 && !sa_avc_parse_sps(&s->avc_params, nal->data,
                                           nal->len)) {
            return false;
        }
        if (kind == 1 && !sa_avc_parse_pps(&s->avc_params, nal->data,
                                           nal->len)) {
            return false;
        }
        if (kind == 3) {
            if (!sa_avc_parse_slice(&s->avc_params, nal->data, nal->len, true,
                                    &slice) ||
                !s->avc_params.cabac ||
                slice.field != s->avc_params.fields) {
                return false;       /* also MBAFF */
            }
            g_autofree uint8_t *pixels = NULL;

            if (s->avc_scene && !s->avc_mp4_spans) {
                uint32_t source = sa_rd32(slot);
                uint32_t offset = source & (SA_AVCHD_SLOT_SIZE - 1);
                uint32_t slot_base = source - offset;
                unsigned rows = slice.field ?
                                SA_FIELD_ROWS : SA_24P_SOURCE_ROWS;
                unsigned visible_rows = slice.field ?
                                        SA_FIELD_ROWS : SA_FRAME_ROWS;
                unsigned coded_rows = slice.field ?
                                      SA_FIELD_CODED_ROWS : SA_FRAME_CODED_ROWS;
                unsigned bytes = SA_AVCHD_PITCH * rows;
                g_autofree uint8_t *packed = NULL;

                if (width * 16 != SA_AVCHD_WIDTH ||
                    height * 16 != coded_rows || slot_base < 0x100000 ||
                    slot_base > 0x20000000 - SA_AVCHD_SLOT_SIZE ||
                    (offset != 0 && (!slice.field ||
                                     offset != SA_FIELD_BOTTOM_OFFSET))) {
                    return false;
                }
                /* Only field requests name a companion surface in the slot. */
                if (slice.field) {
                    source = slot_base +
                             (slice.bottom ? SA_FIELD_BOTTOM_OFFSET : 0);
                }
                packed = g_malloc(bytes);
                pixels = g_malloc(SA_AVCHD_WIDTH * coded_rows * 3 / 2);
                cpu_physical_memory_read(zj_pa(source), packed, bytes);
                sa_avce_scene_planes(packed, pixels, SA_AVCHD_WIDTH, rows,
                                      SA_AVCHD_PITCH, visible_rows, coded_rows);
            }
            sa_avce_slice_data(nal, &slice, width, height, pixels);
            done = true;
        }
        sa_avce_nal(out, nal->data, nal->len, s->avc_mp4_spans);
        stl_le_p(report + 8 + i * 12, start);
        stl_le_p(report + 12 + i * 12, (out->len - start) * 8);
        stl_le_p(report + 16 + i * 12, kind);
    }
    if (!done) {
        return false;
    }
    stl_le_p(report + 0xf8, count);
    /* 1 IDR, 2 I, 3 P, 4 B */
    stw_le_p(report + 0x100, slice.idr ? 1 : slice.type == 2 ? 2 :
                             slice.type == 0 ? 3 : 4);
    stw_le_p(report + 0x102, slice.reference);
    return true;
}

enum {
    SA_SCENE_WIDTH = 1440,
    SA_SCENE_HEIGHT = 1080,
    SA_SCENE_PITCH = 1472,
    SA_SCENE_PIXELS = SA_SCENE_WIDTH * SA_SCENE_HEIGHT,
    SA_SCENE_SOURCE = SA_SCENE_PITCH * SA_SCENE_HEIGHT,
    SA_SCENE_GOP = 30,
    SA_VGA_WIDTH = 640,
    SA_VGA_HEIGHT = 480,
    /* Coded macroblocks: height rounds up (1080 -> 68, 480 -> 30). */
    SA_SCENE_MB_W = SA_SCENE_WIDTH / 16,
    SA_SCENE_MB_H = (SA_SCENE_HEIGHT + 15) / 16,
    SA_VGA_MB_W = SA_VGA_WIDTH / 16,
    SA_VGA_MB_H = (SA_VGA_HEIGHT + 15) / 16,
};

/* planar YUV 4:2:0 bytes for one @width x @height frame. */
static inline unsigned sa_avce_frame_size(unsigned width, unsigned height)
{
    return width * height * 3 / 2;
}

/*
 * Encode one or two already-planar YUV 4:2:0 frames with libx264.  @first and
 * @second each hold sa_avce_frame_size(width, height) bytes.  The 1440 x 1080
 * MP4 scene and the opt-in 640 x 480 VGA scene share this path; only the frame
 * geometry differs.
 */
static GBytes *sa_avce_encode_scene(GBytes *first, GBytes *second,
                                   unsigned frames, unsigned width,
                                   unsigned height)
{
    g_autofree char *num_frames = g_strdup_printf("%u", frames);
    g_autofree char *video_size = g_strdup_printf("%ux%u", width, height);
    const char *const args[] = {
        "ffmpeg", "-nostdin", "-v", "error", "-threads", "1",
        "-f", "rawvideo", "-pixel_format", "yuv420p", "-color_range", "pc",
        "-video_size", video_size,
        "-framerate", "30000/1001", "-stream_loop", "-1", "-i", "@in",
        "-frames:v", num_frames,
        "-c:v", "libx264", "-threads", "1", "-preset", "ultrafast",
        "-crf", "16", "-color_range", "pc", "-color_primaries", "smpte170m",
        "-colorspace", "smpte170m", "-color_trc", "smpte170m",
        "-x264-params", "keyint=30:bframes=0:scenecut=0:cabac=1:"
                        "repeat-headers=1:aud=1",
        "-f", "h264", "-y", "@out", NULL,
    };
    unsigned frame_size = sa_avce_frame_size(width, height);
    unsigned input_size = second ? 2 * frame_size : frame_size;
    g_autoptr(GByteArray) planes = g_byte_array_sized_new(input_size);
    gsize length;
    char *encoded;

    g_byte_array_set_size(planes, input_size);
    memcpy(planes->data, g_bytes_get_data(first, NULL), frame_size);
    if (second) {
        memcpy(planes->data + frame_size, g_bytes_get_data(second, NULL),
               frame_size);
    }
    encoded = sa_host_tool(args, planes, &length);
    return encoded ? g_bytes_new_take(encoded, length) : NULL;
}

static const uint8_t *sa_avce_annex_start(const uint8_t *p, const uint8_t *end)
{
    while (end - p >= 3) {
        if (!p[0] && !p[1] && p[2] == 1) {
            return p;
        }
        p++;
    }
    return end;
}

typedef struct SaScenePicture {
    const uint8_t *nal[10];
    size_t sizes[10];
} SaScenePicture;

static bool sa_avce_scene_picture(GBytes *es, unsigned selected,
                                  SaScenePicture *result)
{
    size_t length;
    const uint8_t *data = g_bytes_get_data(es, &length);
    const uint8_t *end = data + length;
    const uint8_t *start = sa_avce_annex_start(data, end);

    unsigned picture = 0;

    while (start != end && end - start > 3) {
        const uint8_t *payload = start + 3;
        const uint8_t *next = sa_avce_annex_start(payload, end);
        const uint8_t *last = next;
        unsigned type = payload[0] & 31;

        while (last > payload && !last[-1]) {
            last--;
        }
        if (type == 7 || type == 8 || (picture == selected && type == 9)) {
            if (result->nal[type] || last == payload) {
                return false;
            }
            result->nal[type] = payload;
            result->sizes[type] = last - payload;
        }
        if (type == 1 || type == 5) {
            if (picture++ == selected) {
                if (type != (selected ? 1 : 5) || last == payload) {
                    return false;
                }
                result->nal[5] = payload;
                result->sizes[5] = last - payload;
                return result->nal[7] && result->nal[8] && result->nal[9];
            }
        }
        start = next;
    }
    return false;
}

/* A predicted picture from a new encoder process needs the same reference
 * picture and parameter sets as the group already sent to the guest. */
static bool sa_avce_scene_same_reference(GBytes *before, GBytes *after)
{
    SaScenePicture a = { 0 }, b = { 0 };
    static const uint8_t order[] = { 7, 8, 5 };

    if (!after || !sa_avce_scene_picture(before, 0, &a) ||
        !sa_avce_scene_picture(after, 0, &b)) {
        return false;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(order); i++) {
        unsigned type = order[i];

        if (a.sizes[type] != b.sizes[type] ||
            memcmp(a.nal[type], b.nal[type], a.sizes[type])) {
            return false;
        }
    }
    return true;
}

/*
 * Build the planar YUV 4:2:0 source for one scene request, or NULL when the
 * request is not a modelled scene.  The 1440 x 1080 MP4 request (90 x 68
 * macroblocks) reads and unpacks the compressed-YC surface the firmware placed
 * in DRAM.  The opt-in VGA request (40 x 30 macroblocks, 640 x 480) has no
 * DRAM surface the model fills: the stock camera reduces the recorded frame on
 * resize unit 0xF30A1000, whose output goes over the IIB (channel 1 bit 11)
 * and is not modelled (docs/RE/movie/0010 section 3, 0011).  With
 * x-avc-scene-vga set, that transfer is stood in for by downscaling the Movie
 * scene the preview already reconstructed.  Other sizes return NULL, so
 * sa_avce_access_unit still produces a complete file with its test picture.
 */
/* True when the request is a scene the model encodes, so sa_publish_avc_picture
 * routes it to sa_avce_scene instead of the test picture. */
static bool sa_avce_scene_applies(CxdSaState *s, uint64_t slot)
{
    uint32_t mb_w = sa_rd32(slot + 0x174), mb_h = sa_rd32(slot + 0x178);

    if (mb_w == SA_SCENE_MB_W && mb_h == SA_SCENE_MB_H) {
        return true;
    }
    return s->avc_scene_vga && mb_w == SA_VGA_MB_W && mb_h == SA_VGA_MB_H;
}

/*
 * @key receives the bytes that decide whether the scene changed since the
 * previous request: the packed DRAM surface for 1440 x 1080 (as before the
 * VGA scene, so that path stays byte-identical even when two packed surfaces
 * unpack to the same planar frame), the planar frame itself for VGA.
 */
static GBytes *sa_avce_scene_source(CxdSaState *s, uint64_t slot,
                                    uint32_t index, unsigned *width,
                                    unsigned *height, GBytes **key)
{
    uint32_t mb_w = sa_rd32(slot + 0x174), mb_h = sa_rd32(slot + 0x178);

    if (mb_w == SA_SCENE_MB_W && mb_h == SA_SCENE_MB_H) {
        uint32_t source = sa_rd32(slot);
        g_autofree uint8_t *packed = NULL;
        uint8_t *planar;

        if (source < 0x100000 || source > 0x20000000 - SA_SCENE_SOURCE ||
            (source & 0x1fffff)) {
            return NULL;
        }
        packed = g_malloc(SA_SCENE_SOURCE);
        cpu_physical_memory_read(zj_pa(source), packed, SA_SCENE_SOURCE);
        planar = g_malloc(sa_avce_frame_size(SA_SCENE_WIDTH, SA_SCENE_HEIGHT));
        sa_avce_scene_planes(packed, planar, SA_SCENE_WIDTH, SA_SCENE_HEIGHT,
                             SA_SCENE_PITCH, SA_SCENE_HEIGHT, SA_SCENE_HEIGHT);
        *width = SA_SCENE_WIDTH;
        *height = SA_SCENE_HEIGHT;
        *key = g_bytes_new_take(g_steal_pointer(&packed), SA_SCENE_SOURCE);
        return g_bytes_new_take(planar, sa_avce_frame_size(SA_SCENE_WIDTH,
                                                           SA_SCENE_HEIGHT));
    }
    if (s->avc_scene_vga && s->sweep_aif &&
        mb_w == SA_VGA_MB_W && mb_h == SA_VGA_MB_H) {
        unsigned size = sa_avce_frame_size(SA_VGA_WIDTH, SA_VGA_HEIGHT);
        uint8_t *planar = g_malloc(size);
        GBytes *frame;

        if (!cxd_aif_movie_scene_planar(s->sweep_aif, SA_VGA_WIDTH,
                                        SA_VGA_HEIGHT, planar)) {
            g_free(planar);
            return NULL;
        }
        frame = g_bytes_new_take(planar, size);
        *width = SA_VGA_WIDTH;
        *height = SA_VGA_HEIGHT;
        *key = g_bytes_ref(frame);
        return frame;
    }
    if (!index) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-sa0: avc scene: %ux%u macroblocks "
                      "from 0x%08x, test picture instead\n", mb_w, mb_h,
                      sa_rd32(slot));
    }
    return NULL;
}

static bool sa_avce_scene(CxdSaState *s, uint64_t slot, uint32_t index,
                          GByteArray *out, uint8_t *report)
{
    unsigned width = 0, height = 0;
    g_autoptr(GBytes) key = NULL;
    g_autoptr(GBytes) input = sa_avce_scene_source(s, slot, index,
                                                   &width, &height, &key);
    g_autoptr(GBytes) encoded = NULL;
    SaScenePicture picture = { 0 };
    GBytes *group = s->avc_scene_group;
    unsigned selected = s->avc_scene_picture;
    unsigned frames = s->avc_scene_group_size;
    unsigned count = 0;
    bool unchanged;

    if (!s->avc_mp4_spans || !input) {
        return false;
    }
    unchanged = s->avc_scene_key && g_bytes_equal(s->avc_scene_key, key);

    if (!index || !group || selected >= SA_SCENE_GOP ||
        (frames == 2 && selected == 2) || (!unchanged && selected != 1)) {
        selected = 0;
        if (!group || !unchanged || frames == 2) {
            frames = 1;
            encoded = sa_avce_encode_scene(input, NULL, frames, width, height);
        }
    } else if (selected == 1 && !unchanged) {
        frames = 2;
        encoded = sa_avce_encode_scene(s->avc_scene_input, input, frames,
                                       width, height);
    } else if (selected == 1 && frames == 1) {
        frames = SA_SCENE_GOP;
        encoded = sa_avce_encode_scene(input, NULL, frames, width, height);
    }

    if (selected && encoded && !sa_avce_scene_same_reference(group, encoded)) {
        g_clear_pointer(&encoded, g_bytes_unref);
        selected = 0;
        frames = 1;
        encoded = sa_avce_encode_scene(input, NULL, frames, width, height);
    }
    if (!encoded && (!group || !unchanged || frames != s->avc_scene_group_size)) {
        return false;
    }
    if (!sa_avce_scene_picture(encoded ? encoded : group, selected, &picture)) {
        return false;
    }
    /* The native writer takes SPS and PPS from before the delimiter. */
    static const uint8_t order[] = { 7, 8, 9, 5 };
    static const uint8_t kind[] = { 0, 1, 4, 3 };

    for (unsigned i = index ? 2 : 0; i < ARRAY_SIZE(order); i++) {
        unsigned type = order[i];
        unsigned offset = out->len;
        uint8_t word[4];

        stl_be_p(word, picture.sizes[type]);
        g_byte_array_append(out, word, sizeof(word));
        g_byte_array_append(out, picture.nal[type], picture.sizes[type]);
        stl_le_p(report + 8 + count * 12, offset);
        stl_le_p(report + 12 + count * 12, (out->len - offset) * 8);
        stl_le_p(report + 16 + count * 12, kind[i]);
        count++;
    }
    stl_le_p(report + 0xf8, count);
    stw_le_p(report + 0x100, selected ? 3 : 1);
    stw_le_p(report + 0x102, 1);
    if (encoded) {
        g_clear_pointer(&s->avc_scene_group, g_bytes_unref);
        s->avc_scene_group = g_steal_pointer(&encoded);
    }
    g_clear_pointer(&s->avc_scene_input, g_bytes_unref);
    s->avc_scene_input = g_steal_pointer(&input);
    g_clear_pointer(&s->avc_scene_key, g_bytes_unref);
    s->avc_scene_key = g_steal_pointer(&key);
    s->avc_scene_picture = selected + 1;
    s->avc_scene_group_size = frames;
    return true;
}
