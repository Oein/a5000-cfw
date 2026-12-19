/*
 * CXD90014 AIF DMA channel group (camera pipeline instances, a5000).
 *
 * The generic AIF driver of av-cam.bin 1.10 (pbl_aif_* at 43895C64..
 * 438967E0) addresses channel k through table 0x43B278D4
 * {group base, channel base, dir | nibble << 8}; a group is
 * base + 0x000 header, channels at base + 0x200 + 0x80 * k
 * (docs/RE/emulator/RE_SENSOR_ISP.md §2.4, docs/RE/emulator/RE_DISPLAY_SCANOUT.md §2).
 * One instance per group; VPH (0xF3441000) has its own model.
 *
 * Group header:
 *   +0x000  per-channel status nibbles, write-1-to-clear (read 43896484
 *           and 43AB98B6, acked with 0xF << 4k by 43AB98C6 and by the Pig
 *           "done" hook 438964B6).  Bit 0 of a nibble = transfer done OK
 *           (43AB8E64 treats a clear bit 0 as error 8).
 *   +0x004  error status, reads 0 (as in the VPH group)
 *   +0x008  per-channel interrupt enable nibbles, read-modify-write
 *           (43896442; e.g. 0xF3881008 = 0xF000 while channel 3 is
 *           waited for) [? enable meaning inferred]
 *   Interrupt: channel k's output (sysbus IRQ k) is asserted while
 *   (status nibble & enable nibble) != 0.  Only some channels are wired:
 *   the resize/RC groups' channel 1/3 completions are GIC 40..50 (av-cam
 *   ISRs 438CB804.. read and ack the nibble through objects whose status
 *   pointer / nibble index are e.g. {0xF3881000, 3} for IRQ 41).
 * Channel (+0x200 + 0x80 * k):
 *   +0x00  ctrl: bit0 = start / busy (set by 43896588, cleared by 43896614;
 *          pbl_aif_set_func returns -3 while it reads 1, 438965E8)
 *   +0x04  bit31 = running (43896650), bit30 / bit0 set / cleared by driver
 *   +0x08 .. +0x5C  address, size, offsets/counts (43896374, 438964EE,
 *          4389653A) -- read back as written
 * Completion model: a started channel is "running" (+0x04 bit31) until it
 * completes; then ctrl bit0 and +0x04 bit31 clear and status bit 0 of its
 * nibble sets.  With frame-sync=on
 * (front-end groups 0xF3002000 / 0xF3102000) the channel completes at the
 * next frame end of its CamCore unit (GPIO in 0, from cxd90014-campig);
 * otherwise after delay-us (hypothesis: the trigger of the develop /
 * resize engines is not decoded).  No data is moved: front-end channels
 * may point at the IIB (+0x20 = 0x6xxxxxxx), and image data is not
 * modelled.
 *
 * GPIO out "done" pulses once per completion (after the status nibbles
 * are set): the IDT develop block (cxd90014-idt) ends its frame on the
 * completion of group 0xF3020000 (docs/RE/emulator/RE_RAW_DEVELOP.md §7.2).
 *
 * Debug option (not hardware), docs/RE/emulator/RE_LIVEVIEW_IMAGE.md §4 option (a):
 * lv-source=bars|ramp|file:PATH writes one 8-bit luma frame into guest
 * DRAM when channel lv-ch completes, just before its status nibble / IRQ
 * are raised.  The board sets lv-ch = 3 only on the resize group
 * 0xF3881000 (ch26 = RC output = the ch51 live-view buffer); every other
 * instance has lv-ch = -1 and never writes.  The frame follows the
 * channel's own address generator (+0x20 address, +0x24 bytes per line,
 * +0x28 skip after each line, +0x2C lines - 1, outer loops +0x30..+0x44).
 * file: is a binary PGM (P5, maxval <= 255), scaled nearest-neighbour to
 * the programmed geometry.  Default (empty): nothing is written.
 *
 * yc-codec=on (board: -M yc-codec=on) writes that buffer the way the RC
 * does, as 2:1 compressed YC 4:2:2 (hw/misc/cxd90014_ycc.h).  bars are then
 * in colour and file: also accepts a PPM (P6).
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/cutils.h"
#include "hw/dma/cxd90014_aif.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/misc/a5k_capture.h"
#include "hw/misc/cxd90014_ycc.h"
#include "hw/qdev-properties.h"
#include "qapi/error.h"
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "system/address-spaces.h"
#include "qom/object.h"
#include "trace.h"

#define TYPE_CXD_AIF "cxd90014-aif"
OBJECT_DECLARE_SIMPLE_TYPE(AifState, CXD_AIF)

#define AIF_MAXCH 8
#define CH(k)     (0x200 + 0x80 * (k))
#define AIF_SIZE  CH(AIF_MAXCH)

#define AIF_LD_WORDS 30
/* Up to one descriptor per pair of items in a 65-item MDMA chain. */
#define AIF_LD_QUEUE_DEPTH 32
#define AIF_RC_PHOTO_WORDS 28

struct AifState {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    uint32_t r[AIF_SIZE / 4];
    uint32_t busy;                  /* bit k = channel k started */
    uint64_t base;
    uint32_t nch;
    uint32_t delay_us;
    bool frame_sync;
    bool spica_output_marker;
    QEMUTimer *done;
    qemu_irq irq[AIF_MAXCH];
    qemu_irq spica_pair_done;
    qemu_irq done_out;              /* "done": pulse per group completion */
    /* debug live-view source (see header) */
    char *lv_source;
    char *sweep_source;
    char *raw_source;                /* still scene: 8-bit PGM or sensor RGB PPM */
    bool ccnr_rc_crop;
    bool ccnr_atlas_gray;
    bool ccnr_iib_identity;
    AifState *ccnr_receiver;
    AifState *ccnr_thumb;               /* F30A, or F30B for a Fine JPEG */
    AifState *ccnr_thumb_alt;
    AifState *ccnr_thumb_done;
    AifState *ccnr_crop;
    AifState *ccnr_source;
    unsigned ccnr_prefix, ccnr_atlas_prefix;
    MemoryRegion apl_start_mr, apl_irq_mr;
    qemu_irq apl_irq;
    uint32_t apl_start, apl_status, apl_mask, ccnr_wait;
    bool apl_pending, apl_spica_consumed;
    bool thumbnail_consumed;
    unsigned apl_bytes, apl_route, apl_rows;
    uint32_t apl_bus, apl_x, thumbnail_bus;
    uint8_t *iib_pixels;
    uint8_t *still_luma;        /* the frame the still encoder was fed */
    unsigned still_prefix, still_develop, ccnr_develop;

    int32_t lv_ch;
    int lv_mode;                    /* LV_* */
    uint8_t *lv_img;                /* packed scene samples, lv_w x lv_h */
    uint32_t lv_w, lv_h;
    unsigned scene_components;     /* 1 for PGM, 3 for PPM */
    uint32_t lv_frame;
    int lv_sweep_step;
    bool lv_sweep_vertical;
    bool vfx_primary_irq;
    bool lv_c_warned;
    bool movie_layer;               /* decoded movie picture to the layer */
    bool yc_codec;                  /* RC output = compressed YC 4:2:2 */
    uint32_t review_buffers[4];
    uint64_t rot_unit;              /* resize/rotate unit control base, 0 = none */
    uint32_t rot_wait;              /* delays waited for the channel pair */
    MemoryRegion ld_mr;             /* rot unit +0x9000 strip loader window */
    uint32_t ld[AIF_LD_WORDS];      /* parameter block being written */
    uint32_t ld_mask;               /* words of it written */
    uint32_t ld_queue[AIF_LD_QUEUE_DEPTH][AIF_LD_WORDS];
    unsigned ld_head;
    unsigned ld_count;
};

enum { LV_NONE, LV_BARS, LV_RAMP, LV_FILE, LV_SWEEP };

bool cxd_aif_still_scene(DeviceState *dev, CxdAifScene *scene)
{
    if (!dev) {
        return false;
    }
    AifState *s = CXD_AIF(dev);
    if (s->base != 0xf3002000 || !s->raw_source || !s->lv_img) {
        return false;
    }
    *scene = (CxdAifScene) {
        .pixels = s->lv_img,
        .width = s->lv_w,
        .height = s->lv_h,
        .components = s->scene_components,
    };
    return true;
}

bool cxd_aif_sweep_rgb(DeviceState *dev)
{
    if (!dev) {
        return false;
    }
    AifState *s = CXD_AIF(dev);
    return s->lv_mode == LV_SWEEP && s->lv_img && s->scene_components == 3;
}

#define R(o) (s->r[(o) / 4])

static void aif_update(AifState *s)
{
    bool primary = s->vfx_primary_irq &&
                   (s->base == 0xf3800000 || s->base == 0xf3900000);

    for (int k = 0; k < s->nch; k++) {
        bool pending = (R(0) & R(8) & (0xfu << (4 * k))) != 0;
        qemu_set_irq(s->irq[k], pending && (!primary || k == 3));
    }
}

/* luma of the 75 % colour bars (BT.601, full range, black 0x10) */
static const uint8_t lv_bars[8] = { 191, 170, 134, 112, 79, 57, 22, 16 };

static uint8_t lv_sweep_luma(uint32_t x, uint32_t y)
{
    /* Repeatable, nonuniform texture.  Motion comes from sampling it at x. */
    uint32_t hash = x * 0x9e3779b1u ^ y * 0x85ebca6bu;
    hash ^= hash >> 16;
    hash *= 0x7feb352du;
    hash ^= hash >> 15;
    return 32 + hash % 192;
}

static uint32_t sweep_wrap(int64_t value, uint32_t extent)
{
    int64_t position = value % extent;
    return position < 0 ? position + extent : position;
}

static const uint8_t *sweep_rgb_pixel(AifState *s, uint32_t x, uint32_t y,
                                      uint32_t width, uint32_t height)
{
    int64_t shift = (int64_t)s->lv_frame * s->lv_sweep_step;
    uint32_t column, row;

    if (s->lv_sweep_vertical) {
        column = (uint64_t)x * s->lv_w / width;
        row = sweep_wrap(y + shift, s->lv_h);
    } else {
        column = sweep_wrap(x + shift, s->lv_w);
        row = (uint64_t)y * s->lv_h / height;
    }
    return s->lv_img + ((size_t)row * s->lv_w + column) * 3;
}

static uint8_t sweep_rgb_yc(AifState *s, uint32_t x, uint32_t y,
                            uint32_t bytes, uint32_t height)
{
    uint32_t pair = (x / 4) * 2, width = bytes / 2;
    const uint8_t *p = sweep_rgb_pixel(s, x / 2, y, width, height);
    if (x & 1) {
        return (77 * p[0] + 150 * p[1] + 29 * p[2] + 128) >> 8;
    }

    const uint8_t *a = sweep_rgb_pixel(s, pair, y, width, height);
    const uint8_t *b = sweep_rgb_pixel(s, pair + 1, y, width, height);
    int r = a[0] + b[0], g = a[1] + b[1], blue = a[2] + b[2];
    /* Full-range BT.601 chroma averaged across a packed YC pair. */
    int value = (x & 2) ? 128 + ((128 * r - 107 * g - 21 * blue + 256) >> 9)
                        : 128 + ((-43 * r - 85 * g + 128 * blue + 256) >> 9);
    return CLAMP(value, 0, 255);
}

static uint8_t lv_sample(AifState *s, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h)
{
    switch (s->lv_mode) {
    case LV_BARS:
        return lv_bars[(uint64_t)x * 8 / w];
    case LV_RAMP:
        /* diagonal gradient that moves 4 levels per frame */
        return (uint8_t)(((uint64_t)x * 256 / w + (uint64_t)y * 64 / h +
                          s->lv_frame * 4) & 0xff);
    case LV_SWEEP:
        if (s->lv_img && s->scene_components == 3) {
            return sweep_rgb_yc(s, x, y, w, h);
        }
        if (!(x & 1)) {
            return 128;
        }
        if (s->lv_sweep_vertical) {
            int64_t position = y + (int64_t)s->lv_frame * s->lv_sweep_step;
            if (s->lv_img) {
                int64_t row = position % s->lv_h;
                if (row < 0) {
                    row += s->lv_h;
                }
                return s->lv_img[row * s->lv_w +
                                 (uint64_t)(x / 2) * s->lv_w / (w / 2)];
            }
            return lv_sweep_luma(x / 2, (uint32_t)position);
        }
        if (s->lv_img) {
            int64_t position = x / 2 + (int64_t)s->lv_frame * s->lv_sweep_step;
            int64_t column = position % s->lv_w;

            if (column < 0) {
                column += s->lv_w;
            }
            return s->lv_img[(uint64_t)y * s->lv_h / h * s->lv_w + column];
        }
        return lv_sweep_luma(x / 2 + s->lv_frame *
                            (uint32_t)s->lv_sweep_step, y);
    case LV_FILE:
        return s->lv_img[(uint64_t)y * s->lv_h / h * s->lv_w +
                         (uint64_t)x * s->lv_w / w];
    }
    return 0;
}

static uint32_t aif_bus_rd(uint64_t a);

/* The output codec at @unit compresses rows of @bytes (stored). */
static bool aif_ycc_output(AifState *s, uint64_t unit, uint32_t bytes)
{
    return s->yc_codec && !(bytes % CXD_YCC_BLOCK) &&
           !(aif_bus_rd(unit + CXD_YCC_BYPASS) & 1) &&
           aif_bus_rd(unit + CXD_YCC_BYTES) == bytes;
}

static bool aif_rc_ycc(AifState *s, uint32_t bytes)
{
    return aif_ycc_output(s, 0xf388e000, bytes);
}

/* Scene colour for the compressed YC output, same geometry as lv_sample. */
static void lv_sample_rgb(AifState *s, uint32_t x, uint32_t y,
                          uint32_t w, uint32_t h, uint8_t rgb[3])
{
    static const uint8_t bars[8] = { 7, 3, 6, 2, 5, 1, 4, 0 }; /* B G R */

    if (s->lv_mode == LV_FILE && s->scene_components == 3) {
        memcpy(rgb, s->lv_img + 3 * ((uint64_t)y * s->lv_h / h * s->lv_w +
                                     (uint64_t)x * s->lv_w / w), 3);
        return;
    }
    if (s->lv_mode == LV_BARS) {
        unsigned bar = bars[(uint64_t)x * 8 / w];

        for (int c = 0; c < 3; c++) {
            rgb[c] = bar & (1u << c) ? 191 : 16;
        }
        return;
    }
    memset(rgb, lv_sample(s, x, y, w, h), 3);
}

uint8_t cxd_aif_lv_luma(DeviceState *dev, unsigned x, unsigned y,
                        unsigned w, unsigned h)
{
    AifState *s = dev ? CXD_AIF(dev) : NULL;
    uint8_t p[3];

    if (!s || s->lv_mode == LV_NONE) {
        return 118;
    }
    if (s->lv_mode == LV_SWEEP) {           /* packed YC: luma is the odd byte */
        return lv_sample(s, 2 * x + 1, y, 2 * w, h);
    }
    lv_sample_rgb(s, x, y, w, h, p);
    return (77 * p[0] + 150 * p[1] + 29 * p[2] + 128) >> 8;
}

/* One compressed output row of @pixels from the live-view scene. */
static void lv_row_ycc(AifState *s, uint32_t y, uint32_t pixels,
                       uint32_t lines, uint8_t *out)
{
    for (uint32_t x = 0; x < pixels; x += CXD_YCC_PIXELS) {
        uint8_t px[2 * CXD_YCC_PIXELS];

        for (uint32_t i = 0; i < CXD_YCC_PIXELS; i += 2) {
            uint8_t a[3], b[3];

            lv_sample_rgb(s, MIN(x + i, pixels - 1), y, pixels, lines, a);
            lv_sample_rgb(s, MIN(x + i + 1, pixels - 1), y, pixels, lines, b);
            int r = a[0] + b[0], g = a[1] + b[1], bl = a[2] + b[2];

            /* full-range BT.601, the inverse of the panel model's matrix */
            px[2 * i] = CLAMP(128 + ((-43 * r - 85 * g + 128 * bl + 256) >> 9),
                              0, 255);
            px[2 * i + 1] = (77 * a[0] + 150 * a[1] + 29 * a[2] + 128) >> 8;
            px[2 * i + 2] = CLAMP(128 +
                                  ((128 * r - 107 * g - 21 * bl + 256) >> 9),
                                  0, 255);
            px[2 * i + 3] = (77 * b[0] + 150 * b[1] + 29 * b[2] + 128) >> 8;
        }
        cxd_ycc_pack(px, out + x);
    }
}

/*
 * Write one luma frame along channel k's address generator.  Address
 * generator (docs/RE/emulator/RE_LIVEVIEW_IMAGE.md §1.2): after each transfer of +0x24
 * bytes the address advances by +0x24 + ofs0, count0 + 1 times; level n
 * (1..3) repeats level n-1 countn + 1 times and adds ofsn after each
 * repetition.  hypothesis: the outer-loop rule (counts 1..3 are 0 in live
 * view, so only the inner loop is exercised).
 * Bus address A is seen by the CPU at 0x80000000 + A (the RC job gets
 * 0x8CF34000, ch26 is programmed 0x0CF34000; docs/RE/emulator/RE_LIVEVIEW_IMAGE.md
 * §2.2).  hypothesis: the bus -> CPU alias.
 */
static void aif_lv_inject(AifState *s, int k)
{
    uint32_t ctrl = R(CH(k)), a = R(CH(k) + 0x20), sz = R(CH(k) + 0x24);
    int32_t ofs[4];
    uint32_t cnt[4];

    for (int n = 0; n < 4; n++) {
        ofs[n] = (int32_t)R(CH(k) + 0x28 + 8 * n);
        cnt[n] = R(CH(k) + 0x2C + 8 * n) + 1;
    }
    /* IIB mode (ctrl bit11) or non-DRAM bus address: not a memory frame */
    if ((ctrl & 0x800) || a >= 0x20000000 || !sz || sz > 16384) {
        return;
    }
    uint64_t lines = (uint64_t)cnt[0] * cnt[1] * cnt[2] * cnt[3];
    if (lines > 16384) {
        return;
    }
    if (s->lv_mode == LV_SWEEP &&
        (sz != 0x6f0 || ofs[0] != 0x10 || lines != 0x250)) {
        return;
    }
    trace_cxd_aif_inject(s->base, k, a, sz, (uint32_t)lines);

    bool ycc = s->lv_mode != LV_SWEEP && aif_rc_ycc(s, sz);
    g_autofree uint8_t *row = g_malloc(sz);
    uint64_t addr = 0x80000000ull + a;
    uint32_t y = 0;
    for (uint32_t i3 = 0; i3 < cnt[3]; i3++) {
        for (uint32_t i2 = 0; i2 < cnt[2]; i2++) {
            for (uint32_t i1 = 0; i1 < cnt[1]; i1++) {
                for (uint32_t i0 = 0; i0 < cnt[0]; i0++, y++) {
                    if (ycc) {
                        lv_row_ycc(s, y, sz, (uint32_t)lines, row);
                    } else {
                        for (uint32_t x = 0; x < sz; x++) {
                            row[x] = lv_sample(s, x, y, sz, (uint32_t)lines);
                        }
                    }
                    address_space_write(&address_space_memory, addr,
                                        MEMTXATTRS_UNSPECIFIED, row, sz);
                    addr += sz + (int64_t)ofs[0];
                }
                addr += (int64_t)ofs[1];
            }
            addr += (int64_t)ofs[2];
        }
        addr += (int64_t)ofs[3];
    }
    s->lv_frame++;
}

/*
 * Resize / rotate unit data move [H], groups with rot-unit set (the board:
 * 0xF30A1000 / 0xF30B1000, GIC 46 / 47).  Seen in playback
 * (docs/RE/emulator/RE_SA_JPEG.md 7): the unit reads the decoded
 * 1920 x 1080 YC 4:2:2 image (packed Cb Y Cr Y, 2 bytes per pixel) through
 * channel 0 and writes the display buffer through channel 1, one vertical
 * strip per channel run (a 1920-pixel image takes two, see aif_ld_next):
 *   unit +0x2028  input  width << 16 | height (pixels / lines)
 *   unit +0x202C  output width << 16 | height
 *   unit +0x2018 / +0x201C  horizontal / vertical input step per output
 *                   pixel, 1/4096 units (0x1000 in the jobs seen)
 *   unit +0x2020 / +0x2024  horizontal / vertical input start, same units
 *                   (strip 1: 0x4000 = skips the 4 overlap pixels)
 *   unit +0x200C / +0x2010  0x01000100 in the jobs seen (not used)
 *   ch +0x00 bit 3  address decrements (180 degree rotation: the write
 *                   starts at the last pixel and the line skip is negative)
 *   ch +0x20 bus address, +0x24 bytes per line, +0x28 signed skip added
 *   after each line, +0x2C lines - 1
 * The step / start meaning is [H] (fits both strips: the output is the
 * decoded image rotated with no seam).  The model samples nearest-neighbour
 * at start + n * step, keeps chroma pairs (Cb on even, Cr on odd memory
 * pixels) and writes the pixels in the channel's address order.  No data
 * moved before this.  Unit registers are read from the bus (register file).
 * The move happens when both channels complete (aif_timer).
 * Not decoded: filter taps, steps other than 1.0, other pixel formats.
 */
static uint32_t aif_bus_rd(uint64_t a)
{
    uint32_t v = 0;
    address_space_read(&address_space_memory, a, MEMTXATTRS_UNSPECIFIED,
                       &v, 4);
    return le32_to_cpu(v);
}

static void aif_rot_move(AifState *s)
{
    uint32_t c0 = R(CH(0)), c1 = R(CH(1));
    uint32_t a0 = R(CH(0) + 0x20), lb0 = R(CH(0) + 0x24);
    int32_t sk0 = R(CH(0) + 0x28);
    uint32_t n0 = R(CH(0) + 0x2C) + 1;
    uint32_t a1 = R(CH(1) + 0x20), lb1 = R(CH(1) + 0x24);
    int32_t sk1 = R(CH(1) + 0x28);
    uint32_t n1 = R(CH(1) + 0x2C) + 1;
    uint32_t in = aif_bus_rd(s->rot_unit + 0x2028);
    uint32_t out = aif_bus_rd(s->rot_unit + 0x202C);
    uint32_t iw = in >> 16, ih = in & 0xffff, ow = out >> 16, oh = out & 0xffff;
    uint32_t hs = aif_bus_rd(s->rot_unit + 0x2018);
    uint32_t vs = aif_bus_rd(s->rot_unit + 0x201C);
    uint32_t ho = aif_bus_rd(s->rot_unit + 0x2020);
    uint32_t vo = aif_bus_rd(s->rot_unit + 0x2024);
    bool d0 = c0 & 8, d1 = c1 & 8;

    if ((c0 & 0x800) || (c1 & 0x800) || a0 >= 0x20000000 || a1 >= 0x20000000 ||
        !iw || !ih || !ow || !oh || iw * 2 > lb0 || ow * 2 > lb1 ||
        lb0 > 16384 || lb1 > 16384 || n0 < ih || n1 < oh || d0 || iw < 2 ||
        !hs || !vs) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-aif: 0x%08" PRIx64 " rotate unit "
                      "job not moved (in %ux%u out %ux%u ch0 0x%x/0x%x ch1 "
                      "0x%x/0x%x)\n", s->base, iw, ih, ow, oh, c0, lb0, c1,
                      lb1);
        return;
    }
    trace_cxd_aif_rot(s->base, iw, ih, ow, oh, a0, a1, d1);
    g_autofree uint8_t *src = g_malloc(lb0);
    g_autofree uint8_t *yv = g_malloc(ow), *cb = g_malloc(ow), *cr = g_malloc(ow);
    g_autofree uint8_t *line = g_malloc(ow * 2);
    int64_t da = 0x80000000ll + a1;
    int64_t sy_last = -1;

    for (uint32_t y = 0; y < oh; y++) {
        uint32_t sy = MIN((vo + (uint64_t)y * vs) >> 12, ih - 1);
        if (sy != sy_last) {
            int64_t la = 0x80000000ll + a0 + (int64_t)sy * ((int64_t)lb0 + sk0);
            address_space_read(&address_space_memory, la,
                               MEMTXATTRS_UNSPECIFIED, src, iw * 2);
            for (uint32_t x = 0; x < ow; x++) {
                uint32_t sx = MIN((ho + (uint64_t)x * hs) >> 12, iw - 1);
                uint32_t p = MIN(sx & ~1u, iw - 2);
                yv[x] = src[sx * 2 + 1];
                cb[x] = src[p * 2];
                cr[x] = src[p * 2 + 2];
            }
            sy_last = sy;
        }
        /* memory pixel m (from the low address of the line) = output
         * pixel m, or ow - 1 - m when the channel decrements */
        for (uint32_t m = 0; m < ow; m++) {
            uint32_t x = d1 ? ow - 1 - m : m;
            line[m * 2] = (m & 1) ? cr[x] : cb[x];
            line[m * 2 + 1] = yv[x];
        }
        int64_t lo = d1 ? da - (int64_t)ow * 2 + 2 : da;
        address_space_write(&address_space_memory, lo, MEMTXATTRS_UNSPECIFIED,
                            line, ow * 2);
        da += (d1 ? -(int64_t)lb1 : (int64_t)lb1) + sk1;
    }
}

/*
 * Strip loader [H] (docs/RE/emulator/RE_SA_JPEG.md 7.3).  av-cam keeps one
 * 30-word parameter block per strip (0x78 bytes; strip n at +0x1A80 +
 * n * 0x78 of its job memory).  It programs strip 0 through the registers
 * and hands the later blocks to a memory DMA linked list (mdma unit 1 ch 4,
 * items {src, dst, next, cfg}): one word to unit +0x044, then the 30 words
 * to unit +0x9000.  Its completion handler (438D3420) treats the first
 * channel 1 interrupt as the end of the whole job (job mode +0x114 = 1),
 * so the unit itself must run the queued strips before it interrupts.
 * Block layout [V: dump compared with the register writes of strip 0]:
 *   w0..4  ch0 ctrl, bus address, bytes per line, skip, lines - 1
 *   w5..9  ch1 the same
 *   w13..18  unit +0x2018 .. +0x202C (steps, starts, input / output size)
 *   w10..12, w19..29  other unit registers (+0x2004.., 0xF30BD024..), not
 *   applied
 * The later blocks' ctrl words carry bit 0 (start), and channel 1 of every
 * strip but the last has ctrl bit 13 set [V: run]; whether bit 13 is the
 * interrupt hold is not known.  MDMA can fill the window several times
 * before the first strip finishes. Queue complete blocks in arrival order,
 * apply one at each strip boundary, and raise status after the final strip.
 */
static bool aif_ld_next(AifState *s)
{
    if (!s->ld_count) {
        return false;
    }

    const uint32_t *w = s->ld_queue[s->ld_head];
    s->ld_head = (s->ld_head + 1) % AIF_LD_QUEUE_DEPTH;
    s->ld_count--;
    for (int k = 0; k < 2; k++) {
        R(CH(k)) &= ~1u;
        R(CH(k) + 4) &= ~0x80000000u;
    }
    s->busy = 0;
    for (int i = 13; i <= 18; i++) {
        uint32_t v = cpu_to_le32(w[i]);
        address_space_write(&address_space_memory,
                            s->rot_unit + 0x2018 + 4 * (i - 13),
                            MEMTXATTRS_UNSPECIFIED, &v, 4);
    }
    for (int k = 0; k < 2; k++) {
        const uint32_t *b = w + 5 * k;
        R(CH(k) + 0x20) = b[1];
        R(CH(k) + 0x24) = b[2];
        R(CH(k) + 0x28) = b[3];
        R(CH(k) + 0x2C) = b[4];
        R(CH(k)) = b[0];
        if (b[0] & 1) {
            trace_cxd_aif_start(s->base, k, b[0], b[1], b[2]);
            s->busy |= 1u << k;
            R(CH(k) + 4) |= 0x80000000u;
        }
    }
    if (s->busy) {
        timer_mod(s->done, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)s->delay_us * SCALE_US);
    }
    return true;
}

static uint64_t aif_ld_read(void *opaque, hwaddr off, unsigned size)
{
    AifState *s = opaque;
    return s->ld[off / 4];
}

static void aif_ld_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    AifState *s = opaque;
    s->ld[off / 4] = v;
    s->ld_mask |= 1u << (off / 4);
    if (!s->rot_unit || s->ld_mask != (1u << AIF_LD_WORDS) - 1) {
        return;
    }

    s->ld_mask = 0;
    if (s->ld_count == AIF_LD_QUEUE_DEPTH) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "cxd90014-aif: rotate strip queue full\n");
        return;
    }

    unsigned tail = (s->ld_head + s->ld_count) % AIF_LD_QUEUE_DEPTH;
    memcpy(s->ld_queue[tail], s->ld, sizeof(s->ld));
    s->ld_count++;
}

static const MemoryRegionOps aif_ld_ops = {
    .read = aif_ld_read, .write = aif_ld_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

/*
 * The photo line resizer describes its output in bytes. Consume the
 * programmed strips and preserve the packed YC pairs for HDMI scanout.
 */
static bool aif_rc_photo_fits(const uint32_t *input, const uint32_t *output,
                              uint32_t in, uint32_t out)
{
    uint32_t iw = in >> 16, ih = in & 0xffff;
    uint32_t ow = out >> 16, oh = out & 0xffff;
    uint64_t ip = (uint64_t)input[2] + input[3];
    uint64_t op = (uint64_t)output[2] + output[3];

    return (input[0] & ~0x2002u) == 1 && (output[0] & ~0x2002u) == 1 &&
           ih == 1080 && oh == 2160 &&
           input[4] == ih - 1 && output[4] == oh - 1 &&
           iw >= 2 && !(iw & 1) && 2 * iw == input[2] &&
           ow && !(ow & 1) && ow <= output[2] &&
           ip <= 8192 && op <= 8192 &&
           input[1] + ip * (ih - 1) + input[2] <= 0x20000000 &&
           output[1] + op * (oh - 1) + output[2] <= 0x20000000;
}

static void aif_rc_photo_strip(uint32_t a0, uint32_t a3, uint32_t lb0,
                               uint32_t pitch0, uint32_t pitch3, uint32_t in,
                               uint32_t out,
                               uint32_t hs, uint32_t vs, int32_t ho, int32_t vo)
{
    uint32_t iw = in >> 16, ih = in & 0xffff;
    uint32_t ow = out >> 16, oh = out & 0xffff;
    g_autofree uint8_t *input = g_malloc(lb0);
    g_autofree uint8_t *output = g_malloc(ow);
    int previous_y = -1;
    for (uint32_t y = 0; y < oh; y++) {
        int sy = CLAMP(((int64_t)vo + (int64_t)y * vs) >> 12, 0, ih - 1);
        if (sy != previous_y) {
            address_space_read(&address_space_memory,
                               0x80000000ull + a0 + (uint64_t)sy * pitch0,
                               MEMTXATTRS_UNSPECIFIED, input, lb0);
            previous_y = sy;
        }
        for (uint32_t x = 0; x < ow; x++) {
            int sx = CLAMP(((int64_t)ho + (int64_t)x * hs) >> 12, 0, iw - 1);
            if (x & 1) {
                output[x] = input[2 * sx + 1];
            } else {
                unsigned pair = (unsigned)sx & ~1u;
                output[x] = input[2 * pair + (x & 2)];
            }
        }
        address_space_write(&address_space_memory,
                            0x80000000ull + a3 + (uint64_t)y * pitch3,
                            MEMTXATTRS_UNSPECIFIED, output, ow);
    }
}

static void aif_rc_photo_move(AifState *s)
{
    uint32_t input[] = {
        R(CH(0)), R(CH(0) + 0x20), R(CH(0) + 0x24),
        R(CH(0) + 0x28), R(CH(0) + 0x2c),
    };
    uint32_t output[] = {
        R(CH(3)), R(CH(3) + 0x20), R(CH(3) + 0x24),
        R(CH(3) + 0x28), R(CH(3) + 0x2c),
    };
    uint32_t *next = s->ld;

    /* RC jobs load 0x70 bytes. The rotate loader uses 0x78 bytes. */
    uint32_t required = (1u << AIF_RC_PHOTO_WORDS) - 1;
    if ((s->ld_mask & required) != required || !input[1] || !output[1]) {
        return;
    }
    s->ld_mask = 0;
    uint32_t unit = 0xf3880000;
    uint32_t in = aif_bus_rd(unit + 0x2028);
    uint32_t out = aif_bus_rd(unit + 0x202c);
    uint32_t hs = aif_bus_rd(unit + 0x2018);
    uint32_t vs = aif_bus_rd(unit + 0x201c);
    if (!hs || !vs || !next[13] || !next[14] ||
        !aif_rc_photo_fits(input, output, in, out) ||
        !aif_rc_photo_fits(next, next + 5, next[17], next[18])) {
        return;
    }

    uint32_t ip = input[2] + input[3], op = output[2] + output[3];
    if (next[1] < input[1] || next[1] - input[1] >= input[2] ||
        ((next[1] - input[1]) & 3) ||
        next[1] - input[1] + next[2] > ip ||
        next[6] != output[1] + (out >> 16) ||
        (out >> 16) + (next[18] >> 16) > op ||
        next[2] + next[3] != ip || next[7] + next[8] != op) {
        return;
    }

    aif_rc_photo_strip(input[1], output[1], input[2], ip, op, in, out,
                       hs, vs, aif_bus_rd(unit + 0x2020),
                       aif_bus_rd(unit + 0x2024));
    aif_rc_photo_strip(next[1], next[6], next[2], ip, op, next[17], next[18],
                       next[13], next[14], next[15], next[16]);
}
/*
 * In default synthetic mode SA produces a still preview without an RC
 * input surface. Supply its luma to the measured one-shot RC output and
 * clear the same destination when ordinary live view reuses it.
 */
static void aif_review_output(AifState *s)
{
    const uint32_t output = CH(3);
    const uint32_t bus = R(output + 0x20);
    const uint32_t rows = R(output + 0x2c) + 1;
    const uint32_t pitch = 1024 + R(output + 0x28);
    unsigned preview_width = 0;
    uint32_t *slot = NULL;

    if (s->lv_mode != LV_NONE || R(CH(0)) != 0x2803 ||
        R(CH(0) + 0x20) != 0x60000000 || R(output + 0x24) != 1024 ||
        pitch < 1024 || pitch > 4096 || !rows || rows > 684 ||
        !bus || bus + (uint64_t)(rows - 1) * pitch + 1024 > 0x20000000 ||
        R(output + 0x34) || R(output + 0x3c) || R(output + 0x44)) {
        return;
    }

    if (R(output) == 0x10003 && R(CH(0) + 0x24) == 0xaa8) {
        switch (rows) {
        case 576:
            preview_width = 1920;
            break;
        case 684:
            preview_width = 1616;
            break;
        default:
            return;
        }
    } else if (R(output) != 3 || R(CH(0) + 0x24) != 0xd80) {
        return;
    }

    for (size_t i = 0; i < ARRAY_SIZE(s->review_buffers); i++) {
        uint32_t *buffer = &s->review_buffers[i];

        if (*buffer == bus) {
            slot = buffer;
            break;
        }
        if (!slot && !*buffer) {
            slot = buffer;
        }
    }
    if (!slot || (!preview_width && !*slot)) {
        return;
    }

    uint8_t row[1024] = { 0 };
    bool ycc = aif_rc_ycc(s, sizeof(row));
    trace_cxd_aif_inject(s->base, 3, bus, sizeof(row), rows);
    for (uint32_t y = 0; y < rows; y++) {
        if (preview_width) {
            const unsigned mcu_y = y * 1080 / rows / 8;

            for (uint32_t x = 0; x < sizeof(row); x++) {
                const unsigned mcu_x = x * preview_width / sizeof(row) / 16;

                row[x] = 128 + a5k_capture_luma_offset(mcu_x, mcu_y,
                                                      preview_width / 16);
            }
        }
        if (ycc && preview_width) {
            for (uint32_t x = 0; x < sizeof(row); x += CXD_YCC_PIXELS) {
                uint8_t px[2 * CXD_YCC_PIXELS];

                for (uint32_t i = 0; i < CXD_YCC_PIXELS; i++) {
                    px[2 * i] = 128;
                    px[2 * i + 1] = row[x + i];
                }
                cxd_ycc_pack(px, row + x);
            }
        }
        address_space_write(&address_space_memory,
                            0x80000000ull + bus + (uint64_t)y * pitch,
                            MEMTXATTRS_UNSPECIFIED, row, sizeof(row));
    }
    *slot = preview_width ? bus : 0;
}

/* One ARW2 block encodes sixteen samples of the same CFA parity. */
static void aif_pack_arw2(uint8_t *packet, const uint16_t samples[16])
{
    unsigned hi = 0, lo = 0;

    for (unsigned i = 1; i < 16; i++) {
        if (samples[i] > samples[hi]) {
            hi = i;
        }
        if (samples[i] < samples[lo]) {
            lo = i;
        }
    }
    if (hi == lo) {
        lo = 1;
    }
    uint32_t max = samples[hi];
    uint32_t min = samples[lo];
    unsigned shift = 0;
    while (shift < 4 && max - min >= (128u << shift)) {
        shift++;
    }
    stl_le_p(packet, max | (min << 11) | (hi << 22) | (lo << 26));
    unsigned bit = 30;
    for (unsigned i = 0; i < 16; i++) {
        if (i == hi || i == lo) {
            continue;
        }
        const uint32_t delta = (samples[i] - min) >> shift;
        packet[bit / 8] |= delta << (bit % 8);
        if (bit % 8 > 1) {
            packet[bit / 8 + 1] |= delta >> (8 - bit % 8);
        }
        bit += 7;
    }
}

static void aif_raw_still_frame(AifState *s)
{
    enum { channel = 3, width = 5504, height = 3656 };
    const unsigned ch = CH(channel);
    const uint64_t dst = R(ch + 0x20);
    const size_t size = width * height;

    if (s->base != 0xf3002000 || !s->raw_source || !s->lv_img ||
        !(s->busy & (1u << channel)) || R(ch) != 3 ||
        R(ch + 0x24) != width || R(ch + 0x28) ||
        R(ch + 0x2c) != height - 1 ||
        R(ch + 0x30) || R(ch + 0x34) || R(ch + 0x38) || R(ch + 0x3c) ||
        R(ch + 0x40) || R(ch + 0x44) ||
        dst < 0x80000000 || dst + size > 0xa0000000) {
        return;
    }

    g_autofree uint8_t *image = g_malloc0(size);
    const unsigned components = s->scene_components;
    for (unsigned y = 0; y < height; y++) {
        const uint8_t *source = s->lv_img +
            (y * s->lv_h / height) * s->lv_w * components;
        uint8_t *row = image + y * width;
        for (unsigned x = 0; x < width; x += 32) {
            for (unsigned parity = 0; parity < 2; parity++) {
                /* Even Bayer rows are R/G, odd rows are G/B. */
                const unsigned color = components == 3 ? (y & 1) + parity : 0;
                uint16_t samples[16];
                for (unsigned i = 0; i < 16; i++) {
                    const unsigned sx = (x + 2 * i + parity) * s->lv_w / width;
                    samples[i] = 128 + 6 * source[components * sx + color];
                }
                aif_pack_arw2(row + x + 16 * parity, samples);
            }
        }
    }
    MemTxResult rc = address_space_write(&address_space_memory, dst,
                                         MEMTXATTRS_UNSPECIFIED, image, size);
    qemu_log_mask(LOG_GUEST_ERROR, "cxd90014-aif: still scene DMA to 0x%08" PRIx64
                  " size %zu returned %d\n", dst, size, rc);
}

/*
 * The S76 UHD still path starts a packed Cb Y Cr Y VFX transfer from
 * channel 0 to channel 3. Its HDMI line uses 1920 pixels per source row
 * at the original 2160-row height. Use nearest horizontal sampling for
 * the observed 2:1 geometry. The VFX filter coefficients are unknown.
 */
static void aif_vfx_photo_move(AifState *s)
{
    uint32_t src = R(CH(0) + 0x20), dst = R(CH(3) + 0x20);
    uint32_t src_bytes = R(CH(0) + 0x24), dst_bytes = R(CH(3) + 0x24);
    uint64_t src_pitch = (uint64_t)src_bytes + R(CH(0) + 0x28);
    uint64_t dst_pitch = (uint64_t)dst_bytes + R(CH(3) + 0x28);
    const uint32_t rows = 2160;
    uint64_t src_end = src + src_pitch * (rows - 1) + src_bytes;
    uint64_t dst_end = dst + dst_pitch * (rows - 1) + dst_bytes;

    if (R(CH(0)) != 1 || R(CH(3)) != 1 ||
        src_bytes != 3840 * 2 || dst_bytes != 1920 * 2 ||
        R(CH(0) + 0x2C) != rows - 1 || R(CH(3) + 0x2C) != rows - 1 ||
        R(CH(0) + 0x34) || R(CH(0) + 0x3C) || R(CH(0) + 0x44) ||
        R(CH(3) + 0x34) || R(CH(3) + 0x3C) || R(CH(3) + 0x44) ||
        src_pitch > 8192 || dst_pitch > 8192 ||
        ((src | dst) & 3) || src < 0x80000000 || dst < 0x80000000 ||
        src_end > 0xA0000000 || dst_end > 0xA0000000 ||
        (src < dst_end && dst < src_end)) {
        return;
    }

    trace_cxd_aif_vfx_photo(s->base, src, dst);
    g_autofree uint8_t *input = g_malloc(src_bytes);
    g_autofree uint8_t *output = g_malloc(dst_bytes);
    for (uint32_t y = 0; y < rows; y++) {
        if (address_space_read(&address_space_memory, src + y * src_pitch,
                               MEMTXATTRS_UNSPECIFIED, input,
                               src_bytes) != MEMTX_OK) {
            return;
        }
        for (uint32_t x = 0; x < dst_bytes; x += 4) {
            const uint8_t *pair = input + 2 * x;

            output[x] = pair[0];     /* Cb for the output pair */
            output[x + 1] = pair[1]; /* left luma, source pixel 0 */
            output[x + 2] = pair[2]; /* Cr for the output pair */
            output[x + 3] = pair[5]; /* right luma, source pixel 2 */
        }
        if (address_space_write(&address_space_memory, dst + y * dst_pitch,
                                MEMTXATTRS_UNSPECIFIED, output,
                                dst_bytes) != MEMTX_OK) {
            return;
        }
    }
}

/* The observed CCNR preparation uses fixed-point unity steps and crops
 * 284 rows from each end. The active AIF pair already specifies the
 * horizontal slice and both memory layouts.
 */
enum { CCNR_ATLAS_BYTES = 10912 };

static void aif_ccnr_rc_crop(AifState *s)
{
    enum {
        source = CH(2), destination = CH(3), max_row_bytes = 144,
        source_pitch = 10912, destination_pitch = 480,
    };
    const unsigned source_rows = R(source + 0x2c) + 1;
    const unsigned destination_rows = R(destination + 0x2c) + 1;
    const uint32_t row_bytes = R(source + 0x24);
    const uint32_t src_bus = R(source + 0x20);
    const uint32_t dst_bus = R(destination + 0x20);
    const uint32_t strip_offset = dst_bus - 0x401d8000;
    const bool atlas_strip = strip_offset < CCNR_ATLAS_BYTES &&
        strip_offset + row_bytes <= CCNR_ATLAS_BYTES &&
        /* the developed atlas, or a finished frame that a resize unit made */
        (source_rows == 3064 ||
         (src_bus == 0x14800000 + strip_offset &&
          strip_offset + row_bytes <= s->ccnr_atlas_prefix));
    const uint64_t src_limit = (uint64_t)src_bus +
        (source_rows - 1) * source_pitch + row_bytes;
    const uint64_t dst_limit = (uint64_t)dst_bus +
        (destination_rows - 1) * destination_pitch + row_bytes;

    if (!s->ccnr_rc_crop || s->base != 0xf3891000 || s->busy != 0xc ||
        R(source) != 0x2001 || R(destination) != 1 ||
        (row_bytes != 136 && row_bytes != max_row_bytes &&
         !(atlas_strip && row_bytes && row_bytes < max_row_bytes)) ||
        R(destination + 0x24) != row_bytes ||
        R(source + 0x28) != source_pitch - row_bytes ||
        R(destination + 0x28) != destination_pitch - row_bytes ||
        (source_rows != 3632 && source_rows != 3064) ||
        destination_rows > source_rows ||
        (destination_rows != 3064 && destination_rows != source_rows) ||
        src_limit > 0x20000000 || dst_bus < 0x40000000 ||
        dst_limit > 0x41000000) {
        return;
    }

    const uint64_t first = 0x80000000ull + src_bus +
        ((source_rows - destination_rows) / 2) * source_pitch;
    const uint64_t output = 0x80000000ull + dst_bus;
    uint8_t row[max_row_bytes];

    if (atlas_strip && !strip_offset) {
        s->ccnr_prefix = 0;
    }

    for (unsigned y = 0; y < destination_rows; y++) {
        if (address_space_read(&address_space_memory, first + y * source_pitch,
                               MEMTXATTRS_UNSPECIFIED, row, row_bytes) ||
            address_space_write(&address_space_memory,
                                output + y * destination_pitch,
                                MEMTXATTRS_UNSPECIFIED, row, row_bytes)) {
            return;
        }
    }

    if (atlas_strip && strip_offset == s->ccnr_prefix) {
        s->ccnr_prefix += row_bytes;
    }

    qemu_log_mask(LOG_GUEST_ERROR,
                  "cxd90014-aif: CCNR RC copied %u rows of %u bytes from 0x%08" PRIx64
                  " to 0x%08" PRIx64 "\n", destination_rows, row_bytes, first, output);
}

/* Decode the grayscale scene packets emitted by aif_raw_still_frame.
 * The two parity packets each store a 30-bit header and fourteen deltas.
 */
static unsigned aif_gray_scene_sample(const uint8_t *row, unsigned x)
{
    const uint8_t *p = row + (x & ~31u) + (x & 1u) * 16;
    const uint32_t header = ldl_le_p(p);
    const unsigned high = header & 0x7ff;
    const unsigned low = (header >> 11) & 0x7ff;
    const unsigned high_at = (header >> 22) & 15;
    const unsigned low_at = (header >> 26) & 15;
    const unsigned at = (x >> 1) & 15;
    unsigned sample;

    if (at == low_at) {
        sample = low;
    } else if (at == high_at) {
        sample = high;
    } else {
        const unsigned slot = at - (at > low_at) - (at > high_at);
        const unsigned bit = 30 + 7 * slot;
        const unsigned byte = bit / 8;
        unsigned word = p[byte];
        if (bit % 8 > 1) {
            word |= p[byte + 1] << 8;
        }
        const unsigned delta = (word >> (bit % 8)) & 127;
        unsigned shift = 0;
        while (shift < 4 && high > low && high - low >= (128u << shift)) {
            shift++;
        }
        sample = low + (delta << shift);
    }

    return sample > 128 ? MIN((sample - 128) / 6, 255u) : 0;
}

/* Diagnostic for the three measured CamCore/RC still strips. Produce a
 * neutral packed 4:2:2 atlas from the opt-in grayscale RAW scene, with
 * a centered crop of the visible RAW image. This substitutes for the
 * unresolved native color development and packed sample order.
 */
static void aif_ccnr_gray_atlas(AifState *s)
{
    enum { raw_pitch = 5504, raw_rows = 3656, atlas_rows = 3632,
           atlas_pitch = 10912, raw_visible = 5472, atlas_width = 5456 };
    static const struct {
        unsigned out_x, raw_x, raw_bytes, iib_bytes, output_bytes;
    } strips[] = {
        { 0,      0,      0x8a0, 0x10a0, 0x1098 },
        { 0x1098, 0x800,  0x8e0, 0x10a0, 0x1090 },
        { 0x2128, 0x1060, 0x500, 0x980,  0x978 },
    };
    const uint32_t input = R(CH(0));
    const uint32_t dst_bus = R(CH(1) + 0x20);
    const unsigned out_x = dst_bus & 0x3fff;
    const uint32_t output_bytes = R(CH(1) + 0x24);

    if (!s->ccnr_atlas_gray || !s->raw_source || !*s->raw_source ||
        s->base != 0xf3891000 || s->busy != 3 ||
        (input & ~0xF0000u) != 0x2801 || R(CH(1)) != 1 ||
        R(CH(0) + 0x20) != 0x60000000 ||
        R(CH(0) + 0x2c) != atlas_rows - 1 ||
        R(CH(1) + 0x2c) != atlas_rows - 1 ||
        output_bytes + R(CH(1) + 0x28) != atlas_pitch ||
        (uint64_t)dst_bus + atlas_rows * atlas_pitch > 0x20000000) {
        return;
    }

    /* CamCore's producer has started the corresponding IIB burst.
     * Its group IRQ follows the RC's, so do the data move before RC done.
     */
    const uint64_t raw_ch = 0xf3102200;
    const uint64_t iib_ch = 0xf3102400;
    const uint32_t raw_addr = aif_bus_rd(raw_ch + 0x20);
    const uint32_t iib_bytes = aif_bus_rd(iib_ch + 0x24);
    if (aif_bus_rd(raw_ch) != 3 ||
        /* both ends carry the stream slot in bits 19:16 */
        aif_bus_rd(iib_ch) != ((input & 0xF0000) | 0x803) ||
        aif_bus_rd(iib_ch + 0x20) != 0x60000000 ||
        aif_bus_rd(iib_ch + 0x2c) != atlas_rows - 1 ||
        aif_bus_rd(raw_ch + 0x2c) != raw_rows - 1 ||
        R(CH(0) + 0x24) != iib_bytes) {
        return;
    }

    unsigned strip;
    for (strip = 0; strip < ARRAY_SIZE(strips); strip++) {
        if (strips[strip].out_x == out_x) {
            break;
        }
    }
    if (strip == ARRAY_SIZE(strips) || strips[strip].iib_bytes != iib_bytes ||
        strips[strip].output_bytes != output_bytes ||
        strips[strip].raw_bytes != aif_bus_rd(raw_ch + 0x24) ||
        strips[strip].raw_bytes + aif_bus_rd(raw_ch + 0x28) != raw_pitch ||
        raw_addr < 0x80000000 + strips[strip].raw_x) {
        return;
    }

    const uint64_t raw_base = raw_addr - strips[strip].raw_x;
    if (raw_base + raw_pitch * raw_rows > 0xa0000000) {
        return;
    }

    if (!out_x) {
        s->ccnr_develop++;
        s->ccnr_atlas_prefix = 0;
    }

    uint8_t raw[raw_pitch];
    uint8_t yc[0x1098];
    const unsigned left = (raw_visible - atlas_width) / 2 + out_x / 2;
    const uint64_t top = raw_base + ((raw_rows - atlas_rows) / 2) * raw_pitch;
    const uint64_t dest = 0x80000000ull + dst_bus;
    for (unsigned y = 0; y < atlas_rows; y++) {
        if (address_space_read(&address_space_memory, top + y * raw_pitch,
                               MEMTXATTRS_UNSPECIFIED, raw, sizeof(raw))) {
            return;
        }
        for (unsigned x = 0; x < output_bytes / 2; x++) {
            const unsigned gray = aif_gray_scene_sample(raw, left + x);
            yc[2 * x] = 128;
            yc[2 * x + 1] = 16 + (219 * gray + 127) / 255;
        }
        if (address_space_write(&address_space_memory, dest + y * atlas_pitch,
                                MEMTXATTRS_UNSPECIFIED, yc, output_bytes)) {
            return;
        }
    }

    if (out_x == s->ccnr_atlas_prefix) {
        s->ccnr_atlas_prefix += output_bytes;
    }

    qemu_log_mask(LOG_GUEST_ERROR,
                  "cxd90014-aif: CCNR atlas strip %u, %u bytes x %u rows, "
                  "RAW 0x%08x to DDR 0x%08" PRIx64 "\n",
                  strip, output_bytes, atlas_rows, raw_addr, dest);
}

enum {
    APL_ROWS = 3064, APL_FULL_ROWS = 3632, APL_STILL_WIDTH = 5456,
    APL_ROW_BYTES = 48, APL_SOURCE_PITCH = 480,
    APL_IRQ_DONE = 1, /* Diagnostic status bit, not measured on hardware. */
};

static void apl_irq_update(AifState *s)
{
    qemu_set_irq(s->apl_irq, (s->apl_status & s->apl_mask) != 0);
}

static uint64_t apl_start_read(void *opaque, hwaddr off, unsigned size)
{
    AifState *s = opaque;
    return s->apl_start;
}

static void ccnr_vfx_on_ready(AifState *owner);

static void apl_start_write(void *opaque, hwaddr off, uint64_t value,
                            unsigned size)
{
    AifState *s = opaque;
    const unsigned width = aif_bus_rd(0xf3850024);
    const unsigned left = aif_bus_rd(0xf3851818);
    const unsigned right = aif_bus_rd(0xf385181c);
    const unsigned x = aif_bus_rd(0xf38500f4);
    const uint32_t output = aif_bus_rd(0xf38504a4);
    const unsigned rows = aif_bus_rd(0xf3850028);
    if (!value) {
        s->apl_pending = false;
        s->apl_spica_consumed = false;
        g_clear_pointer(&s->iib_pixels, g_free);
        if (s->ccnr_thumb_done) {
            s->ccnr_thumb_done->thumbnail_consumed = false;
            s->ccnr_thumb_done = NULL;
        }
    } else if (value == 1 && s->apl_start == 0 &&
               (output == 0x61000020 || output == 0x60000020) &&
               (rows == APL_ROWS || rows == APL_FULL_ROWS) &&
               aif_bus_rd(0xf3851828) == APL_SOURCE_PITCH / 2 &&
               ((rows == APL_FULL_ROWS && width && width <= 72) ||
                (width && width <= 72 && (!left || left == 44) &&
                 right <= 44))) {
        s->apl_bytes = 2 * width;
        s->apl_rows = rows;
        s->apl_route = (output >> 24) & 0xf;
        s->apl_bus = aif_bus_rd(0xf38504a0);
        s->apl_x = x;
        s->apl_pending = true;
    }
    if (value == 1 && (width == 72 || x > 5100)) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "CCNR edge start: source %08x width %u x %u trim %u/%u pending %u\n",
                      aif_bus_rd(0xf38504a0), width, x, left, right, s->apl_pending);
    }
    s->apl_start = value;
    if (value == 1 && s->apl_pending) {
        ccnr_vfx_on_ready(s);
    }
}

static uint64_t apl_irq_read(void *opaque, hwaddr off, unsigned size)
{
    AifState *s = opaque;
    return off ? s->apl_mask : s->apl_status;
}

static void apl_irq_write(void *opaque, hwaddr off, uint64_t value,
                          unsigned size)
{
    AifState *s = opaque;
    if (off) {
        s->apl_mask = value;
    } else {
        s->apl_status &= ~value;
    }
    apl_irq_update(s);
}

static const MemoryRegionOps apl_start_ops = {
    .read = apl_start_read, .write = apl_start_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4, .valid.max_access_size = 4,
};

static const MemoryRegionOps apl_irq_ops = {
    .read = apl_irq_read, .write = apl_irq_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid.min_access_size = 4, .valid.max_access_size = 4,
};

static bool ccnr_vfx_match(AifState *s)
{
    const unsigned bytes = R(CH(0) + 0x24);
    const uint32_t input = R(CH(0));
    if (s->base != 0xf3800000 || !s->ccnr_receiver ||
        !s->ccnr_receiver->ccnr_iib_identity ||
        (input != 0x10801 && input != 0x801) ||
        R(CH(3)) != 0x20801 ||
        R(CH(0) + 0x20) != 0x60000000 || R(CH(3) + 0x20) != 0x60000000 ||
        R(CH(3) + 0x24) != bytes || R(CH(0) + 0x2c) != APL_ROWS - 1 ||
        R(CH(3) + 0x2c) != APL_ROWS - 1) {
        return false;
    }
    return (bytes == 48 && s->busy == 9) ||
        ((bytes == 144 || bytes == 128) && s->busy == 0x19 && R(CH(4)) == 0x40801 &&
         R(CH(4) + 0x20) == 0x60000000 &&
         R(CH(4) + 0x24) == bytes && R(CH(4) + 0x2c) == APL_ROWS - 1);
}

/*
 * A RAW-only still has no main JPEG: APL -> VFX channel 3 -> resize unit makes
 * the 1920 x 1080 preview, and neither channel 4 nor SPICA is started.
 */
static bool ccnr_preview_vfx(const AifState *s)
{
    const unsigned bytes = s->r[(CH(0) + 0x24) / 4];

    return s->base == 0xf3800000 && s->ccnr_receiver &&
        s->ccnr_receiver->ccnr_iib_identity && s->busy == 9 &&
        bytes && bytes <= 144 &&
        (s->r[CH(0) / 4] & ~0xf0000u) == 0x801 && s->r[CH(3) / 4] == 0x20801 &&
        s->r[(CH(0) + 0x20) / 4] == 0x60000000 &&
        s->r[(CH(3) + 0x20) / 4] == 0x60000000 &&
        s->r[(CH(3) + 0x24) / 4] == bytes &&
        s->r[(CH(0) + 0x2c) / 4] == APL_ROWS - 1 &&
        s->r[(CH(3) + 0x2c) / 4] == APL_ROWS - 1;
}

/* The downstream channels can arm before the APL start. Validate the
 * producer route only when checking whether those channels can consume it. */
static bool ccnr_vfx_source_ready(const AifState *vfx, const AifState *owner)
{
    return owner->apl_pending && owner->apl_rows == APL_ROWS &&
        owner->apl_bytes == vfx->r[(CH(0) + 0x24) / 4] &&
        owner->apl_route == ((vfx->r[CH(0) / 4] >> 16) & 0xf);
}

/*
 * Framing capture (docs/RE/imaging/0017): the develop pass does not feed the
 * encoder.  APL -> VFX -> resize unit at scale 1 stores all 3632 rows in DRAM,
 * and the two JPEGs are made from that frame.
 */
static bool ccnr_store_vfx(AifState *s)
{
    return s->base == 0xf3800000 && s->ccnr_receiver &&
        s->ccnr_receiver->ccnr_iib_identity && s->busy == 9 &&
        (R(CH(0)) & ~0xf0000u) == 0x801 &&
        (R(CH(3)) & ~0xf0000u) == 0x801 &&
        R(CH(0) + 0x20) == 0x60000000 && R(CH(3) + 0x20) == 0x60000000 &&
        R(CH(0) + 0x24) == R(CH(3) + 0x24) &&
        R(CH(0) + 0x2c) == APL_FULL_ROWS - 1 &&
        R(CH(3) + 0x2c) == APL_FULL_ROWS - 1;
}

static bool ccnr_store_unit(AifState *s)
{
    const unsigned in = R(CH(0) + 0x24), out = R(CH(1) + 0x24);

    return (s->base == 0xf30a1000 || s->base == 0xf30b1000) &&
        s->ccnr_iib_identity && s->busy == 3 &&
        (R(CH(0)) & ~0xf0000u) == 0x2801 && R(CH(1)) == 1 &&
        R(CH(0) + 0x20) == 0x60000000 && in && in <= 144 &&
        R(CH(0) + 0x2c) == APL_FULL_ROWS - 1 &&
        R(CH(1) + 0x2c) == APL_FULL_ROWS - 1 &&
        aif_bus_rd(s->base + 0x1018) == 0x1000 &&
        aif_bus_rd(s->base + 0x101c) == 0x1000 &&
        !aif_bus_rd(s->base + 0x1024) &&
        out && (aif_bus_rd(s->base + 0x1020) >> 12) * 2 + out <= in &&
        R(CH(1) + 0x20) + (uint64_t)(APL_FULL_ROWS - 1) *
            (out + R(CH(1) + 0x28)) + out <= 0x20000000;
}

static bool ccnr_spica_match(AifState *s)
{
    const unsigned in = R(CH(0) + 0x24);
    const unsigned out = R(CH(1) + 0x24);
    return s->base == 0xf3811000 && s->ccnr_iib_identity &&
        s->busy == 3 && R(CH(0)) == 0x20803 && R(CH(1)) == 0x30803 &&
        R(CH(0) + 0x20) == 0x60000000 && R(CH(1) + 0x20) == 0x60000000 &&
        ((in == 48 * APL_ROWS && out == 0x17f00) ||
         (in == 144 * APL_ROWS && out == 0x5fc00) ||
         (in == 128 * APL_ROWS && out == 0x47d00));
}

static bool ccnr_thumb_match(AifState *s)
{
    return s && (s->base == 0xf30a1000 || s->base == 0xf30b1000) &&
        s->ccnr_iib_identity &&
        s->busy == 3 && R(CH(1)) == 1 &&
        /* fed by VFX channel 4, or by channel 3 for a RAW-only still */
        (R(CH(0)) == 0x42801 || R(CH(0)) == 0x22801) &&
        R(CH(0) + 0x20) == 0x60000000 &&
        R(CH(0) + 0x2c) == APL_ROWS - 1 && R(CH(1) + 0x2c) == 1079 &&
        R(CH(0) + 0x24) && R(CH(0) + 0x24) <= 144 &&
        R(CH(1) + 0x24) && R(CH(1) + 0x24) <= 48;
}

static bool ccnr_thumb_geometry(AifState *s, const AifState *owner)
{
    if (!ccnr_thumb_match(s) ||
        R(CH(0) + 0x24) != owner->apl_bytes) {
        return false;
    }

    const uint32_t dst = R(CH(1) + 0x20) - 0x1dc00000;
    const uint32_t bytes = R(CH(1) + 0x24);
    const uint32_t pitch = R(CH(1) + 0x28) + bytes;
    const uint32_t crop_left = aif_bus_rd(0xf3851818);
    const uint32_t start = owner->apl_bus - 0x401d8000;
    if (!owner->ccnr_crop || dst >= 3840 || (dst & 3) ||
        pitch != 3840 || dst + bytes > pitch || start >= CCNR_ATLAS_BYTES ||
        start + 2 * crop_left != owner->apl_x * 2 ||
        start + 2 * crop_left + owner->apl_bytes > owner->ccnr_crop->ccnr_prefix) {
        return false;
    }

    const int64_t phase = 0x107c + (dst / 2) * 0x2d77 -
        (int64_t)owner->apl_x * 4096;
    return phase >= 0 && phase == aif_bus_rd(s->base + 0x1020);
}

/* The resize unit that is armed for this strip, or NULL. */
static AifState *ccnr_thumb_active(const AifState *owner)
{
    return ccnr_thumb_geometry(owner->ccnr_thumb, owner) ? owner->ccnr_thumb :
           ccnr_thumb_geometry(owner->ccnr_thumb_alt, owner) ?
           owner->ccnr_thumb_alt : NULL;
}

/* Apply the matched thumbnail window with nearest-neighbor luma sampling.
 * The grayscale diagnostic has neutral chroma.
 */
static bool ccnr_thumb_write(AifState *s, const AifState *owner,
                             const uint8_t *pixels)
{
    if (!ccnr_thumb_geometry(s, owner)) {
        return false;
    }

    const uint64_t dst = R(CH(1) + 0x20);
    const unsigned in_bytes = R(CH(0) + 0x24);
    const unsigned out_bytes = R(CH(1) + 0x24);
    const uint64_t pitch = R(CH(1) + 0x28) + (uint64_t)out_bytes;
    const uint32_t x_step = aif_bus_rd(s->base + 0x1018);
    const uint32_t y_step = aif_bus_rd(s->base + 0x101c);
    const uint32_t x_start = aif_bus_rd(s->base + 0x1020);
    const uint32_t y_start = aif_bus_rd(s->base + 0x1024);
    if (x_step != 0x2d77 || y_step != 0x2d64 ||
        y_start != 0xfc2 ||
        ((y_start + y_step * 1079) >> 12) >= APL_ROWS ||
        ((x_start + x_step * (out_bytes / 2 - 1)) >> 12) >= in_bytes / 2 ||
        pitch != 3840 || dst + 1079 * pitch + out_bytes > 0x20000000) {
        return false;
    }

    uint8_t row[48];
    for (unsigned y = 0; y < 1080; y++) {
        const unsigned source_row = (y_start + y_step * y) >> 12;
        for (unsigned x = 0; x < out_bytes / 2; x++) {
            const unsigned source_x = (x_start + x_step * x) >> 12;
            row[x * 2] = 128;
            row[x * 2 + 1] = pixels[source_row * in_bytes + source_x * 2 + 1];
        }
        if (address_space_write(&address_space_memory,
                                0x80000000ull + dst + y * pitch,
                                MEMTXATTRS_UNSPECIFIED, row, out_bytes)) {
            return false;
        }
    }
    s->thumbnail_bus = owner->apl_bus;
    s->thumbnail_consumed = true;
    qemu_log_mask(LOG_GUEST_ERROR,
                  "CCNR route 4 wrote 1080 rows at 0x%08" PRIx64
                  " with pitch %" PRIu64 "\n", (uint64_t)(0x80000000ull + dst), pitch);
    return true;
}

/* Scoped diagnostic: carry actual right-edge pixels through the matched
 * VFX pair to the SPICA input. F385/F380 pixel processing is replaced by
 * identity and SPICA output remains outside this model.
 */
static void aif_complete(AifState *s);

/* The resize unit armed for the strip in progress, once its source is there. */
static AifState *ccnr_store_ready(AifState *vfx)
{
    AifState *owner = vfx->ccnr_receiver;
    AifState *units[] = { owner->ccnr_thumb, owner->ccnr_thumb_alt };
    const unsigned left = 2 * aif_bus_rd(0xf3851818);

    if (!owner->apl_pending || owner->apl_rows != APL_FULL_ROWS ||
        owner->apl_bytes != vfx->r[(CH(0) + 0x24) / 4] ||
        owner->apl_route != ((vfx->r[CH(0) / 4] >> 16) & 0xf) ||
        !owner->ccnr_crop || owner->apl_bus < 0x401d8000 ||
        owner->apl_bus - 0x401d8000 + left + owner->apl_bytes >
            owner->ccnr_crop->ccnr_prefix) {
        return NULL;
    }
    for (int i = 0; i < ARRAY_SIZE(units); i++) {
        AifState *unit = units[i];

        if (unit && ccnr_store_unit(unit) &&
            unit->r[(CH(0) + 0x24) / 4] == owner->apl_bytes &&
            ((unit->r[CH(0) / 4] ^ vfx->r[CH(3) / 4]) & 0xf0000) == 0) {
            return unit;
        }
    }
    return NULL;
}

static void ccnr_store_strip(AifState *vfx)
{
    AifState *owner = vfx->ccnr_receiver, *unit = ccnr_store_ready(vfx);
    uint8_t row[144];

    if (!unit) {
        return;
    }

    const uint64_t from = 0x80000000ull + owner->apl_bus +
        2 * aif_bus_rd(0xf3851818) +
        (aif_bus_rd(unit->base + 0x1020) >> 12) * 2;
    const uint64_t to = 0x80000000ull + unit->r[(CH(1) + 0x20) / 4];
    const unsigned out = unit->r[(CH(1) + 0x24) / 4];
    const unsigned pitch = out + unit->r[(CH(1) + 0x28) / 4];
    for (unsigned y = 0; y < APL_FULL_ROWS; y++) {
        address_space_read(&address_space_memory, from + y * APL_SOURCE_PITCH,
                           MEMTXATTRS_UNSPECIFIED, row, out);
        address_space_write(&address_space_memory, to + y * pitch,
                            MEMTXATTRS_UNSPECIFIED, row, out);
    }
    qemu_log_mask(LOG_GUEST_ERROR, "CCNR store x %u: %u bytes x %u rows to "
                  "0x%08" PRIx64 " pitch %u\n", owner->apl_x, out,
                  APL_FULL_ROWS, to, pitch);
    timer_del(unit->done);
    unit->ccnr_wait = 0;
    aif_complete(unit);
    owner->apl_pending = false;
    owner->apl_status |= APL_IRQ_DONE;
    apl_irq_update(owner);
}

/*
 * Keep the luma of one still as it goes to the encoder.  Each frame starts with
 * its 24-pixel right edge, then comes left to right with overlapping strips.
 */
static void ccnr_still_collect(AifState *s, uint32_t bus, unsigned bytes,
                               const uint8_t *pixels)
{
    const unsigned x = (bus - 0x401d8000) / 2, width = bytes / 2;

    if (bus < 0x401d8000 || x + width > APL_STILL_WIDTH || !s->ccnr_crop) {
        return;
    }
    if (bytes == 48) {
        s->still_prefix = 0;
        s->still_develop = s->ccnr_crop->ccnr_develop;
    } else if (x <= s->still_prefix) {
        s->still_prefix = MAX(s->still_prefix, x + width);
    }
    if (!s->still_luma) {
        s->still_luma = g_malloc0(APL_STILL_WIDTH * APL_ROWS);
    }
    for (unsigned y = 0; y < APL_ROWS; y++) {
        for (unsigned i = 0; i < width; i++) {
            /* undo the 16..235 coding of aif_ccnr_gray_atlas() */
            const int luma = pixels[y * bytes + 2 * i + 1] - 16;
            s->still_luma[y * APL_STILL_WIDTH + x + i] =
                MIN(MAX(luma, 0) * 255 / 219, 255);
        }
    }
}

bool cxd_aif_pipeline_still(DeviceState *dev, CxdAifScene *scene)
{
    AifState *s = dev ? CXD_AIF(dev) : NULL;

    if (!s || !s->still_luma || s->still_prefix != APL_STILL_WIDTH ||
        s->still_develop != s->ccnr_crop->ccnr_develop) {
        return false;
    }
    *scene = (CxdAifScene) {
        .pixels = s->still_luma, .width = APL_STILL_WIDTH,
        .height = APL_ROWS, .components = 1,
    };
    return true;
}

/* One strip of a RAW-only still: the resize unit is the only consumer. */
static bool ccnr_preview_strip(AifState *vfx)
{
    AifState *owner = vfx->ccnr_receiver;
    AifState *thumb = ccnr_thumb_active(owner);
    const unsigned bytes = owner->apl_bytes;
    const uint64_t from = 0x80000000ull + owner->apl_bus +
        2 * aif_bus_rd(0xf3851818);

    if (!thumb || !ccnr_vfx_source_ready(vfx, owner) ||
        thumb->r[CH(0) / 4] != 0x22801) {
        return false;
    }
    g_autofree uint8_t *pixels = g_malloc(APL_ROWS * bytes);
    for (unsigned y = 0; y < APL_ROWS; y++) {
        address_space_read(&address_space_memory, from + y * APL_SOURCE_PITCH,
                           MEMTXATTRS_UNSPECIFIED, pixels + y * bytes, bytes);
    }
    if (!ccnr_thumb_write(thumb, owner, pixels)) {
        return false;
    }
    timer_del(thumb->done);
    thumb->ccnr_wait = 0;
    aif_complete(thumb);
    thumb->thumbnail_consumed = false;
    owner->apl_pending = false;
    owner->apl_status |= APL_IRQ_DONE;
    apl_irq_update(owner);
    return true;
}

static void ccnr_iib_transport(AifState *s)
{
    if (ccnr_store_vfx(s)) {
        ccnr_store_strip(s);
        return;
    }
    if (ccnr_preview_vfx(s) && ccnr_preview_strip(s)) {
        return;
    }
    if (ccnr_vfx_match(s) && ccnr_vfx_source_ready(s, s->ccnr_receiver) &&
        ccnr_spica_match(s->ccnr_receiver)) {
        AifState *receiver = s->ccnr_receiver;
        const unsigned bytes = receiver->apl_bytes;
        const unsigned left = 2 * aif_bus_rd(0xf3851818);
        const uint32_t bus = receiver->apl_bus;
        AifState *thumb = bytes == 48 ? NULL : ccnr_thumb_active(receiver);
        const uint64_t end = (uint64_t)bus + left +
            (APL_ROWS - 1) * APL_SOURCE_PITCH + bytes;

        if (bus < 0x40000000 || end > 0x41000000 || receiver->iib_pixels ||
            R(CH(0) + 0x24) != bytes ||
            receiver->r[(CH(0) + 0x24)/4] != APL_ROWS * bytes ||
            (bytes != 48 && !thumb)) {
            return;
        }
        g_autofree uint8_t *pixels = g_malloc(APL_ROWS * bytes);
        const uint64_t source = 0x80000000ull + bus + left;
        for (unsigned y = 0; y < APL_ROWS; y++) {
            if (address_space_read(&address_space_memory,
                                   source + y * APL_SOURCE_PITCH,
                                   MEMTXATTRS_UNSPECIFIED,
                                   pixels + y * bytes, bytes)) {
                return;
            }
        }
        if (thumb && !ccnr_thumb_write(thumb, receiver, pixels)) {
            return;
        }
        ccnr_still_collect(receiver, bus + left, bytes, pixels);
        receiver->iib_pixels = g_steal_pointer(&pixels);
        if (thumb) {
            /* The route-4 sink consumed this stream and stored every row.
             * Retire its active DMA pair before descriptors are reused. */
            receiver->ccnr_thumb_done = thumb;
            timer_del(thumb->done);
            thumb->ccnr_wait = 0;
            aif_complete(thumb);
        }
        qemu_log_mask(LOG_GUEST_ERROR,
                      "CCNR identity: VFX forwarded %u bytes from %08" PRIx64
                      " to SPICA\n", APL_ROWS * bytes, source);
    }

    if (!s->apl_pending) {
        return;
    }
    if (ccnr_spica_match(s) && s->iib_pixels) {
        const unsigned length = APL_ROWS * s->apl_bytes;
        g_autofree char *sum = g_compute_checksum_for_data(
            G_CHECKSUM_SHA256, s->iib_pixels, length);
        qemu_log_mask(LOG_GUEST_ERROR,
                      "CCNR identity: SPICA consumed %u bytes, sha256 %s\n",
                      length, sum);
        g_clear_pointer(&s->iib_pixels, g_free);
        s->apl_spica_consumed = true;
    }
    if (s->apl_spica_consumed &&
        (s->apl_bytes == 48 ||
         (s->ccnr_thumb_done && s->ccnr_thumb_done->thumbnail_consumed &&
          s->ccnr_thumb_done->thumbnail_bus == s->apl_bus))) {
        s->apl_pending = false;
        s->apl_status |= APL_IRQ_DONE;
        apl_irq_update(s);
    }
}

/*
 * Schedule the existing transport outside the MMIO callback once the
 * preceding width-change source is armed. Its timer checks the native
 * mate descriptors and only completes after the actual transport.
 */
static void ccnr_vfx_on_ready(AifState *owner)
{
    AifState *vfx = owner->ccnr_source;
    if (owner->apl_x != 5336 || !owner->apl_pending ||
        !vfx || owner->iib_pixels || !ccnr_vfx_match(vfx) ||
        !ccnr_vfx_source_ready(vfx, owner)) {
        return;
    }
    timer_mod(vfx->done, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    qemu_log_mask(LOG_GUEST_ERROR,
                  "CCNR source-ready timer at x %u\n", owner->apl_x);
}

/* Diagnostic marker for the observed single-block movie output transfer. */
static void aif_mark_spica_output(AifState *s)
{
    uint32_t ch = CH(2);
    uint32_t addr = R(ch + 0x20);
    uint32_t size = R(ch + 0x24);

    if (R(ch) != 3 || size != 0x157c0 ||
        addr < 0x1d400000 || addr > 0x1e200000 || (addr & 0x1fffff) ||
        R(ch + 0x28) || R(ch + 0x2c) || R(ch + 0x30) || R(ch + 0x34) ||
        R(ch + 0x38) || R(ch + 0x3c) || R(ch + 0x40) || R(ch + 0x44)) {
        return;
    }
    g_autofree uint8_t *marker = g_malloc(size);
    memset(marker, 0x5a, size);
    cpu_physical_memory_write(0x80000000ull + addr, marker, size);
}

/*
 * Movie playback: PCP unit 0 (0xF3480000) reads a decoded picture and the
 * AIF group's channel 3 stores it as the layer surface.  Registers used:
 * PCP +0x44 size, +0x50 bytes per row and rows, +0x110 luma, +0x118 chroma,
 * +0x158/+0x160 luma window.  The source is 4:2:0 with separate fields, each
 * half of a 1920x1088 allocation (the SA0 decoder's layout).  For 60i the
 * firmware moves each field on its own: 540 lines from the address of that
 * field.  No register was found that tells a field from a frame, so the
 * model goes by the line count: the camera records no 540-line frames [H].
 */
static void aif_movie_move(AifState *s)
{
    enum { pcp = 0xf3480000, writer = 0xf3802000, field = 1920 * 1088 / 2 };
    uint32_t size = aif_bus_rd(pcp + 0x44);
    uint32_t width = size >> 16, lines = size & 0xffff;
    uint32_t bytes = R(CH(3) + 0x24), to = R(CH(3) + 0x20);
    uint32_t luma = aif_bus_rd(pcp + 0x110);
    uint32_t chroma = aif_bus_rd(pcp + 0x118);
    uint32_t pitch = ROUND_UP(width, 16);
    uint32_t end = aif_bus_rd(pcp + 0x160);
    unsigned fields = lines == 540 ? 1 : 2;
    uint8_t row[1920] = { 0 }, uv[1920], out[1920];

    if (!s->movie_layer || s->base != 0xf3800000 ||
        R(CH(0)) != 0x803 || R(CH(3)) != 3 ||
        R(CH(0) + 0x20) != 0x60000000 || R(CH(0) + 0x24) != 2 * bytes ||
        R(CH(0) + 0x2c) != lines - 1 || R(CH(3) + 0x28) ||
        R(CH(3) + 0x2c) != lines - 1 ||
        aif_bus_rd(0xf3801100) != 0x10000009 ||
        !(aif_bus_rd(pcp + 0x10) & 1) ||
        aif_bus_rd(pcp + 0x50) != (bytes << 16 | lines)) {
        return;
    }
    if (!width || !lines || lines > 1088 || bytes > sizeof(row) ||
        bytes < width || bytes % CXD_YCC_PIXELS || pitch > sizeof(row) ||
        luma < 0x100000 || luma < aif_bus_rd(pcp + 0x158) ||
        end > 0x20000000 || end <= luma || end - luma < fields * field ||
        chroma < 0x100000 || chroma > 0x20000000 - field ||
        to < 0x80100000 || to > 0xa0000000 - lines * bytes) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-aif: movie layer %ux%u row %u "
                      "luma %08x chroma %08x not moved\n", width, lines,
                      bytes, luma, chroma);
        return;
    }

    bool ycc = aif_ycc_output(s, writer, bytes);
    for (uint32_t y = 0; y < lines; y++) {
        uint64_t from = 0x80000000ull + luma + (y % fields) * field +
                        (y / fields) * pitch;

        cpu_physical_memory_read(from, row, width);
        if (ycc) {
            uint32_t cy = y / 2;        /* one chroma row for two rows */

            memset(uv, 128, sizeof(uv));
            cpu_physical_memory_read(0x80000000ull + chroma +
                                     (cy % fields) * (field / 2) +
                                     (cy / fields) * pitch, uv, width);
            for (uint32_t x = 0; x < bytes; x += CXD_YCC_PIXELS) {
                uint8_t px[2 * CXD_YCC_PIXELS];

                for (uint32_t i = 0; i < CXD_YCC_PIXELS; i++) {
                    px[2 * i] = uv[x + i];
                    px[2 * i + 1] = row[x + i];
                }
                cxd_ycc_pack(px, out + x);
            }
        }
        cpu_physical_memory_write((uint64_t)to + y * bytes, ycc ? out : row,
                                  bytes);
    }
}

static void aif_complete(AifState *s)
{
    if (!s->busy) {
        return;
    }
    bool spica_pair = s->busy == 7 &&
        (s->base == 0xF3811000 || s->base == 0xF3911000);
    if (s->ccnr_iib_identity && s->rot_unit &&
        s->busy == 3 && R(CH(0)) == 0x42801 &&
        R(CH(0) + 0x20) == 0x60000000 && R(CH(1)) == 1) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "CCNR route 4: source %u bytes x %u rows, "
                      "destination %08x %u bytes x %u rows pitch %u, "
                      "resize steps %08x/%08x starts %08x/%08x, "
                      "sizes %08x/%08x\n",
                      R(CH(0) + 0x24), R(CH(0) + 0x2c) + 1,
                      R(CH(1) + 0x20), R(CH(1) + 0x24),
                      R(CH(1) + 0x2c) + 1,
                      R(CH(1) + 0x24) + R(CH(1) + 0x28),
                      aif_bus_rd(s->base + 0x1018), aif_bus_rd(s->base + 0x101c),
                      aif_bus_rd(s->base + 0x1020), aif_bus_rd(s->base + 0x1024),
                      aif_bus_rd(s->base + 0x1028), aif_bus_rd(s->base + 0x102c));
    }
    ccnr_iib_transport(s);
    trace_cxd_aif_done(s->base, s->busy);
    if (s->spica_output_marker && s->base == 0xF3811000 && (s->busy & 4)) {
        aif_mark_spica_output(s);
    }
    if (s->base == 0xf3881000 && (s->busy & 9) == 9) {
        aif_rc_photo_move(s);
        aif_review_output(s);
    }
    if ((s->base == 0xf3800000 || s->base == 0xf3900000) && s->busy == 9) {
        aif_vfx_photo_move(s);
        aif_movie_move(s);
    }
    aif_raw_still_frame(s);
    aif_ccnr_rc_crop(s);
    if (s->lv_mode != LV_NONE && s->lv_ch >= 0 && s->lv_ch < s->nch &&
        (s->busy & (1u << s->lv_ch))) {
        /* chroma is not invented: report a second write channel (ch25 =
         * nibble 1 of the RC group, never started in live view) once */
        if ((s->busy & 2) && !(R(CH(1)) & 0x800) && !s->lv_c_warned) {
            s->lv_c_warned = true;
            qemu_log_mask(LOG_UNIMP, "cxd90014-aif: 0x%08" PRIx64
                          " ch1 (C plane?) started with the live-view "
                          "channel, addr 0x%08x size 0x%x: not filled\n",
                          s->base, R(CH(1) + 0x20), R(CH(1) + 0x24));
        }
        aif_lv_inject(s, s->lv_ch);
    }
    if (s->rot_unit && (s->busy & 3) == 3) {
        aif_rot_move(s);
        if (aif_ld_next(s)) {
            return;
        }
    }
    for (int k = 0; k < s->nch; k++) {
        if (s->busy & (1u << k)) {
            R(CH(k)) &= ~1u;
            R(CH(k) + 4) &= ~0x80000000u;
            R(0) |= 1u << (4 * k);
        }
    }
    s->busy = 0;
    aif_update(s);
    if (spica_pair) {
        qemu_irq_pulse(s->spica_pair_done);
    }
    qemu_irq_pulse(s->done_out);
}

static bool ccnr_rc_half_pair(AifState *s)
{
    if (!s->ccnr_rc_crop || s->base != 0xf3891000 ||
        (s->busy != 4 && s->busy != 8)) {
        return false;
    }
    const bool source = s->busy == 4;
    const unsigned ch = CH(source ? 2 : 3);
    const uint32_t bus = R(ch + 0x20), bytes = R(ch + 0x24);
    const bool placed = source ?
        bus < 0x20000000 : bus - 0x401d8000 < CCNR_ATLAS_BYTES;

    /* Any strip of the atlas or of a working frame. */
    return placed && bytes && bytes <= 144 &&
        bytes + R(ch + 0x28) == (source ? 10912 : 480) &&
        (R(ch + 0x2c) == 3631 || R(ch + 0x2c) == 3063) &&
        R(ch) == (source ? 0x2001 : 1);
}

static void aif_timer(void *opaque)
{
    AifState *s = opaque;

    const unsigned width = R(CH(0) + 0x24);
    const bool vfx_wait = ccnr_store_vfx(s) ? !ccnr_store_ready(s) :
        (ccnr_vfx_match(s) || ccnr_preview_vfx(s)) &&
        (!ccnr_vfx_source_ready(s, s->ccnr_receiver) ||
         (width != 48 &&
          !ccnr_thumb_active(s->ccnr_receiver)));
    const bool spica_wait = ccnr_spica_match(s) &&
        (!s->iib_pixels || s->apl_bytes * APL_ROWS != width);
    const bool thumb_wait = ccnr_thumb_match(s) || ccnr_store_unit(s);
    const bool rc_wait = ccnr_rc_half_pair(s);
    if ((vfx_wait || spica_wait || thumb_wait || rc_wait) && s->ccnr_wait < 50) {
        s->ccnr_wait++;
        timer_mod(s->done, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)s->delay_us * SCALE_US);
        return;
    }
    if (vfx_wait || spica_wait || thumb_wait || rc_wait) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "CCNR wait expired for AIF 0x%08" PRIx64
                      " with incoming width %u\n", s->base, width);
        const AifState *o = s->ccnr_receiver ? s->ccnr_receiver : s;
        if (o->ccnr_crop) {
            qemu_log_mask(LOG_GUEST_ERROR, "CCNR wait state: channels 0x%x, "
                          "strip x %u bytes %u rows %u pending %d, buffer "
                          "filled to %u\n", s->busy, o->apl_x, o->apl_bytes,
                          o->apl_rows, o->apl_pending,
                          o->ccnr_crop->ccnr_prefix);
        }
    }
    s->ccnr_wait = 0;

    /*
     * A resize/rotate job needs its input and output channel: the driver
     * starts ch1, then ch0 (then writes the unit's +0x000 = 0x303, seen
     * after the completion IRQ too, so not a start).  Wait for the pair
     * [H] so that a vCPU switch between the two starts cannot complete
     * ch1 alone; at most 50 delays, then complete what is running.
     */
    if (s->rot_unit && s->busy && (s->busy & 3) != 3 && s->rot_wait < 50) {
        s->rot_wait++;
        timer_mod(s->done, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)s->delay_us * SCALE_US);
        return;
    }
    s->rot_wait = 0;
    aif_complete(s);
}

static void aif_frame(void *opaque, int n, int level)
{
    AifState *s = opaque;
    if (level && s->frame_sync) {
        aif_complete(s);
    }
}

static uint64_t aif_read(void *opaque, hwaddr off, unsigned size)
{
    AifState *s = opaque;

    if (off == 0x004) {
        return 0;
    }
    if (off == 0x000) {
        trace_cxd_aif_status(s->base, R(0));
    }
    if (off >= CH(s->nch) || (off >= 0x00C && off < CH(0))) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-aif: rd 0x%08" HWADDR_PRIx
                      " -> 0x%x\n", s->base + off, R(off));
    }
    return R(off);
}

static void aif_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    AifState *s = opaque;

    if (off == 0x000) {
        R(off) &= ~v;
        aif_update(s);
        return;
    }
    if (off >= CH(s->nch) || (off >= 0x00C && off < CH(0))) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-aif: wr 0x%08" HWADDR_PRIx
                      " = 0x%" PRIx64 "\n", s->base + off, v);
    }
    if (off >= CH(0) && off < CH(s->nch) && (off & 0x7f) == 0) {
        int k = (off - CH(0)) / 0x80;
        bool was = R(off) & 1;
        R(off) = v;
        if ((v & 1) && !was) {
            trace_cxd_aif_start(s->base, k, (uint32_t)v, R(off + 0x20),
                                R(off + 0x24));
            if (s->base == 0xF3811000 && k == 2) {
                trace_cxd_aif_spica_layout(R(off + 0x20), R(off + 0x24),
                    R(off + 0x28), R(off + 0x2c), R(off + 0x30),
                    R(off + 0x34), R(off + 0x38), R(off + 0x3c),
                    R(off + 0x40), R(off + 0x44));
            }
            s->busy |= 1u << k;
            R(off + 4) |= 0x80000000u;
            /* Capture matching RC and CamCore descriptors while both are
             * armed. CamCore can retire before the RC completion timer. */
            aif_ccnr_gray_atlas(s);
            if (!s->frame_sync) {
                timer_mod(s->done, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                          (int64_t)s->delay_us * SCALE_US);
            }
            AifState *owner = s->base == 0xf3811000 ? s : s->ccnr_receiver;
            if (owner) {
                ccnr_vfx_on_ready(owner);
            }
        } else if (!(v & 1) && was) {
            /* stopped by the driver (43896614) */
            s->busy &= ~(1u << k);
            R(off + 4) &= ~0x80000000u;
        }
        return;
    }
    if (off >= CH(0) && (off & 0x7f) == 4) {
        /* bit31 is the hardware "running" flag */
        R(off) = (v & ~0x80000000u) | (R(off) & 0x80000000u);
        return;
    }
    R(off) = v;
    if (off == 0x008) {
        aif_update(s);
    }
}

static const MemoryRegionOps aif_ops = {
    .read = aif_read, .write = aif_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void aif_reset(DeviceState *dev)
{
    AifState *s = CXD_AIF(dev);
    memset(s->r, 0, sizeof(s->r));
    memset(s->review_buffers, 0, sizeof(s->review_buffers));
    s->busy = 0;
    s->rot_wait = 0;
    s->ccnr_wait = s->apl_start = s->apl_status = s->apl_mask = 0;
    s->apl_pending = false;
    s->apl_spica_consumed = false;
    s->thumbnail_consumed = false;
    s->ccnr_prefix = s->ccnr_atlas_prefix = s->still_prefix = 0;
    g_clear_pointer(&s->iib_pixels, g_free);
    if (s->base == 0xf3811000) {
        apl_irq_update(s);
    }
    s->ld_mask = 0;
    s->ld_head = 0;
    s->ld_count = 0;
    timer_del(s->done);
    aif_update(s);
}

/* Binary Netpbm accepted by the configured scene producer. */
static bool aif_load_scene(AifState *s, const char *path, bool allow_rgb,
                           Error **errp)
{
    g_autofree char *buf = NULL;
    gsize len;
    g_autoptr(GError) gerr = NULL;
    unsigned long v[3];
    size_t p = 2;

    if (!g_file_get_contents(path, &buf, &len, &gerr)) {
        error_setg(errp, "cxd90014-aif: scene source: %s", gerr->message);
        return false;
    }
    if (len < 3 || buf[0] != 'P' ||
        (buf[1] != '5' && (!allow_rgb || buf[1] != '6')) ||
        !g_ascii_isspace(buf[2])) {
        error_setg(errp, "cxd90014-aif: '%s' must be %s", path,
                   allow_rgb ? "binary PGM (P5) or PPM (P6)" : "binary PGM (P5)");
        return false;
    }
    const unsigned components = buf[1] == '6' ? 3 : 1;
    for (int i = 0; i < 3; i++) {
        for (;;) {
            while (p < len && g_ascii_isspace(buf[p])) {
                p++;
            }
            if (p < len && buf[p] == '#') {
                while (p < len && buf[p] != '\n') {
                    p++;
                }
                continue;
            }
            break;
        }
        if (p >= len || !g_ascii_isdigit(buf[p])) {
            error_setg(errp, "cxd90014-aif: scene source: '%s': bad header", path);
            return false;
        }
        v[i] = 0;
        while (p < len && g_ascii_isdigit(buf[p]) && v[i] < 100000) {
            v[i] = v[i] * 10 + (buf[p++] - '0');
        }
    }
    if (p >= len || !g_ascii_isspace(buf[p])) {
        error_setg(errp, "cxd90014-aif: scene source: '%s': bad header",
                   path);
        return false;
    }
    p++;
    if (!v[0] || !v[1] || v[0] > 16384 || v[1] > 16384) {
        error_setg(errp, "cxd90014-aif: scene source: '%s': bad size %lux%lu",
                   path, v[0], v[1]);
        return false;
    }
    if (!v[2] || v[2] > 255) {
        error_setg(errp, "cxd90014-aif: scene source: '%s': maxval %lu "
                   "(expected 1 to 255)", path, v[2]);
        return false;
    }
    const size_t bytes = (size_t)v[0] * v[1] * components;
    if (len - p < bytes) {
        error_setg(errp, "cxd90014-aif: scene source: '%s': truncated "
                   "(%zu of %zu data bytes)", path, len - p, bytes);
        return false;
    }
    s->lv_w = v[0];
    s->lv_h = v[1];
    s->scene_components = components;
    s->lv_img = g_malloc(bytes);
    for (size_t i = 0; i < bytes; i++) {
        s->lv_img[i] = MIN(255u, (uint8_t)buf[p + i] * 255u / v[2]);
    }
    return true;
}

static void aif_realize(DeviceState *dev, Error **errp)
{
    AifState *s = CXD_AIF(dev);
    if (s->base == 0xf3800000 && s->ccnr_receiver) {
        s->ccnr_receiver->ccnr_source = s;
    }

    if (s->nch < 1 || s->nch > AIF_MAXCH) {
        error_setg(errp, "cxd90014-aif: nch must be 1..%d", AIF_MAXCH);
        return;
    }
    s->lv_mode = LV_NONE;
    if (s->lv_source && *s->lv_source) {
        const char *path;
        if (!strcmp(s->lv_source, "bars")) {
            s->lv_mode = LV_BARS;
        } else if (!strcmp(s->lv_source, "ramp")) {
            s->lv_mode = LV_RAMP;
        } else if (strstart(s->lv_source, "sweep:", &path)) {
            if (qemu_strtoi(path, NULL, 10, &s->lv_sweep_step) ||
                s->lv_sweep_step < -48 || s->lv_sweep_step > 48) {
                error_setg(errp, "cxd90014-aif: sweep step must be -48..48");
                return;
            }
            s->lv_mode = LV_SWEEP;
        } else if (strstart(s->lv_source, "file:", &path) && *path) {
            s->lv_mode = LV_FILE;
            /* -global reaches every group: load only where it is used */
            if (s->lv_ch >= 0 &&
                !aif_load_scene(s, path, s->yc_codec, errp)) {
                return;
            }
        } else {
            error_setg(errp, "cxd90014-aif: lv-source must be empty, "
                       "'bars', 'ramp', 'file:PATH' or 'sweep:STEP' (got '%s')",
                       s->lv_source);
            return;
        }
    }
    if (s->lv_ch >= 0 && s->sweep_source && *s->sweep_source) {
        if (s->lv_mode != LV_SWEEP) {
            error_setg(errp, "cxd90014-aif: sweep-source requires lv-source=sweep:STEP");
            return;
        }
        if (!aif_load_scene(s, s->sweep_source, true, errp)) {
            return;
        }
    }
    if (s->base == 0xf3002000 && s->raw_source && *s->raw_source) {
        if (s->lv_img) {
            error_setg(errp, "cxd90014-aif: still and live sources share this instance");
            return;
        }
        if (!aif_load_scene(s, s->raw_source, true, errp)) {
            return;
        }
    }
    memory_region_init_io(&s->mr, OBJECT(dev), &aif_ops, s, "aif",
                          CH(s->nch));
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->mr);
    if (s->rot_unit || s->base == 0xf3881000) {
        memory_region_init_io(&s->ld_mr, OBJECT(dev), &aif_ld_ops, s,
                              "aif-rot-loader", AIF_LD_WORDS * 4);
        sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->ld_mr);
    }
    for (int k = 0; k < AIF_MAXCH; k++) {
        sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq[k]);
    }
    if (s->base == 0xf3811000) {
        memory_region_init_io(&s->apl_start_mr, OBJECT(dev), &apl_start_ops,
                              s, "f385-apl-diagnostic-start", 4);
        memory_region_init_io(&s->apl_irq_mr, OBJECT(dev), &apl_irq_ops,
                              s, "f385-apl-diagnostic-irq", 8);
        memory_region_set_enabled(&s->apl_start_mr, s->ccnr_iib_identity);
        memory_region_set_enabled(&s->apl_irq_mr, s->ccnr_iib_identity);
        sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->apl_start_mr);
        sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->apl_irq_mr);
        sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->apl_irq);
    }
}

static void aif_init(Object *obj)
{
    AifState *s = CXD_AIF(obj);
    qdev_init_gpio_in(DEVICE(obj), aif_frame, 1);
    qdev_init_gpio_out_named(DEVICE(obj), &s->done_out, "done", 1);
    qdev_init_gpio_out_named(DEVICE(obj), &s->spica_pair_done,
                            "spica-pair-done", 1);
    s->done = timer_new_ns(QEMU_CLOCK_VIRTUAL, aif_timer, s);
}

static const Property aif_props[] = {
    DEFINE_PROP_UINT64("base", AifState, base, 0),      /* log only */
    DEFINE_PROP_UINT32("nch", AifState, nch, AIF_MAXCH),
    DEFINE_PROP_UINT32("delay-us", AifState, delay_us, 2000),
    DEFINE_PROP_BOOL("frame-sync", AifState, frame_sync, false),
    DEFINE_PROP_BOOL("spica-output-marker", AifState, spica_output_marker, false),
    /* debug, not hardware: live-view frame source (see header) */
    DEFINE_PROP_BOOL("vfx-primary-irq", AifState, vfx_primary_irq, false),
    DEFINE_PROP_STRING("lv-source", AifState, lv_source),
    DEFINE_PROP_STRING("sweep-source", AifState, sweep_source),
    DEFINE_PROP_BOOL("sweep-vertical", AifState, lv_sweep_vertical, false),
    DEFINE_PROP_BOOL("ccnr-iib-identity", AifState, ccnr_iib_identity, false),
    DEFINE_PROP_LINK("ccnr-receiver", AifState, ccnr_receiver,
                     TYPE_CXD_AIF, AifState *),
    DEFINE_PROP_LINK("ccnr-thumb", AifState, ccnr_thumb,
                     TYPE_CXD_AIF, AifState *),
    DEFINE_PROP_LINK("ccnr-thumb-alt", AifState, ccnr_thumb_alt,
                     TYPE_CXD_AIF, AifState *),
    DEFINE_PROP_LINK("ccnr-crop", AifState, ccnr_crop,
                     TYPE_CXD_AIF, AifState *),
    DEFINE_PROP_BOOL("ccnr-atlas-gray", AifState, ccnr_atlas_gray, false),
    DEFINE_PROP_BOOL("ccnr-rc-crop", AifState, ccnr_rc_crop, false),
    DEFINE_PROP_STRING("raw-source", AifState, raw_source),
    DEFINE_PROP_BOOL("movie-layer", AifState, movie_layer, false), /* board */
    DEFINE_PROP_BOOL("yc-codec", AifState, yc_codec, false), /* board */
    DEFINE_PROP_INT32("lv-ch", AifState, lv_ch, -1),  /* set by the board */
    DEFINE_PROP_UINT64("rot-unit", AifState, rot_unit, 0), /* board */
};

static void aif_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    dc->realize = aif_realize;
    device_class_set_legacy_reset(dc, aif_reset);
    device_class_set_props(dc, aif_props);
}

static const TypeInfo aif_info = {
    .name = TYPE_CXD_AIF,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(AifState),
    .instance_init = aif_init,
    .class_init = aif_class_init,
};

static void aif_register(void)
{
    type_register_static(&aif_info);
}
type_init(aif_register)
