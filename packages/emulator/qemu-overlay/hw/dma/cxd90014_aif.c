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
 *
 * Clear Image Zoom live view (docs/RE/display/0016 s22): the RC writes its
 * pass through ch25 = nibble 1 instead (1024 x 516 at bus 0x1D400000 /
 * 0x1D800000, writer codec 0xF388C000), and av-cam then runs the RC memory
 * strip bank at 0xF388B000 (rc-strips, below) from that buffer to the
 * 1024 x 684 panel buffer.  With lv-source set the frame is written at the
 * ch25 completion when ch26 is not running.
 *
 * RC memory strip bank, 0xF388B000 (rc-strips=on, the default) [H]:
 *   +0x00 / +0x14  input / output control (bit 11 = IIB, as for a channel)
 *   +0x04 / +0x18  bus address
 *   +0x08 / +0x1C  bytes per row
 *   +0x0C / +0x20  skip after each row (signed)
 *   +0x10 / +0x24  rows - 1
 *   +0x44 / +0x48  input / output strip width << 16 | rows
 *   +0x6C          1 = start
 *   +0x34          horizontal source step per output column [V: docs 0016 s23]
 *   +0x58          horizontal source accumulator (rises by ib*step per strip)
 *   +0x38          vertical step; +0x34/+0x38 = 8.326 (H/V isotropic)
 *   +0x28..+0x30, +0x3C..+0x40, +0x4C..+0x54, +0x5C..+0x68  config / taps
 * Observed per CIZ frame: 16 strips of 0x40 bytes (+0x40 per strip),
 * 494 rows from row 11 of the RC pass -> 684 rows, the reader codec
 * 0xF388D000 and the writer codec 0xF388E000 set to 0x40-byte rows; the
 * firmware never reads the bank and starts the next strip at once.  Movie
 * uses the output half for its IIB strips (RE_MOVIE_STANDBY.md 6.17).  The
 * model moves DRAM -> DRAM strips at the start write: rows resampled
 * nearest-neighbour from the programmed row counts.  Horizontal scaling
 * (rc-hscale, default on): for a non-identity centred crop the strip is
 * resampled horizontally from +0x34 / +0x58, with the horizontal unit
 * U = step + acc0/512 recovered from the centred crop (docs 0016 s23); the
 * source column of output column m is (acc + m*step) / U.  A compressed YC
 * row is unpacked, resampled and repacked (8-pixel blocks).  The identity
 * crop (acc0 = 0: magnifier entry, non-zoom) and non-compressed strips keep
 * the verbatim row copy, so those frames stay byte-identical.
 */

#include "qemu/osdep.h"
#include <math.h>
#include "qemu/bswap.h"
#include "qemu/cutils.h"
#include "hw/dma/cxd90014_aif.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/misc/a5k_capture.h"
#include "hw/misc/cxd90014_ycc.h"
#include "hw/display/cxd90014_vph.h"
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
#define AIF_RAW_CH 3
#define AIF_RAW_WIDTH 5504
#define AIF_RAW_HEIGHT 3656

#define AIF_LD_WORDS 30
/* Up to one descriptor per pair of items in a 65-item MDMA chain. */
#define AIF_LD_QUEUE_DEPTH 32
#define AIF_RC_PHOTO_WORDS 28

typedef struct AifReviewBuffer {
    uint32_t bus;
    uint32_t pitch;
    uint32_t rows;
    bool panel_seen;
    bool live_ready;
} AifReviewBuffer;

typedef struct AifMovieGeometry {
    unsigned width, rows, pitch;
    bool fields;
} AifMovieGeometry;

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
    char *demosaic;                  /* colour develop demosaic: NULL/"bilinear"
                                      * (default) or "malvar" */
    uint16_t raw_exposure_reference;
    uint16_t raw_black_reference;    /* fixture black in the ARW2 packed domain
                                      * (0 = legacy 128; 256 = camera-calibrated,
                                      * puts true black at the SR2 BlackLevel of
                                      * 512, RE_RAW_DEVELOP calibration) */
    uint16_t raw_pending_tv;         /* CA exposure end, waiting for IIF */
    uint16_t raw_active_tv;          /* IIF frame in progress */
    double raw_pending_flash;        /* main flash of the CA exposure */
    double raw_active_flash;         /* ... of the IIF frame in progress */
    bool ccnr_rc_crop;
    bool ccnr_atlas_gray;
    bool ccnr_atlas_colour;             /* develop R/G/B from an RGB RAW */
    bool ccnr_atlas_tone;               /* + the programmed tone curve */
    bool demosaic_malvar;               /* colour: Malvar instead of bilinear */
    bool ccnr_iib_identity;
    AifState *ccnr_receiver;
    AifState *ccnr_thumb;               /* F30A, or F30B for a Fine JPEG */
    AifState *ccnr_thumb_alt;
    AifState *ccnr_crop;
    AifState *ccnr_source;
    AifState *ccnr_owner;               /* the SPICA group runs the strips */
    AifState *ccnr_camcore;             /* RC: CamCore group feeding the atlas */
    bool develop_latch;                 /* CamCore: keep the descriptor below */
    bool develop_latched;               /* CamCore: not yet taken by the RC */
    uint8_t develop_seen;               /* CamCore: ch0/ch4 started this strip */
    uint32_t develop[9];                /* CamCore: RAW ch0 and IIB ch4 */
    uint32_t atlas_bus, atlas_pitch, atlas_next, atlas_raw;
    uint32_t iram_lo, iram_hi;          /* RC: atlas bytes copied to on-chip RAM */
    QEMUTimer *strip_timer;
    MemoryRegion apl_start_mr, apl_irq_mr;
    qemu_irq apl_irq;
    uint32_t apl_start, apl_status, apl_mask, ccnr_wait;
    bool apl_pending;
    unsigned apl_bytes, apl_route, apl_rows;
    uint32_t apl_bus, apl_x;            /* bus address after the left trim */
    AifState *movie_rc;
    DeviceState *movie_panel;
    uint8_t *movie_yc;
    uint8_t *movie_packed;
    unsigned movie_strip_at;
    bool movie_source_ready;
    bool movie_source_cached;
    const AifMovieGeometry *movie_geometry;
    /* geometry of the last complete movie_yc frame, for the VGA exports */
    const AifMovieGeometry *movie_scene_geometry;
    unsigned movie_output_cached;
    unsigned movie_output_rows;
    unsigned movie_parity;
    uint32_t movie_destination;
    uint8_t *still_luma;        /* the frame the still encoder was fed */
    unsigned still_components;  /* 1 = luma, 3 = R G B (ccnr-atlas-colour) */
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
    bool rc_strips;                 /* model the RC memory strip bank */
    bool rc_hscale;                 /* resample the strip horizontally (CIZ) */
    MemoryRegion strip_mr;          /* RC memory strip bank 0xF388B000 */
    uint32_t strip[0x70 / 4];
    bool strip_frame_seen;          /* CIZ strip-bank horizontal frame tracking */
    uint32_t strip_last_oa;         /* previous strip's output bus address */
    uint32_t strip_in_base;         /* input bus address of the frame's strip 0 */
    uint32_t strip_acc0;            /* +0x58 horizontal accumulator at strip 0 */
    int64_t strip_hu;               /* horizontal scale unit U (centred crop) */
    bool movie_layer;               /* decoded movie picture to the layer */
    bool yc_codec;                  /* RC output = compressed YC 4:2:2 */
    AifReviewBuffer review_buffers[4];
    CxdAifScene review_scene;        /* direct synthetic still JPEG input */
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

void cxd_aif_set_review_scene(DeviceState *dev, const CxdAifScene *scene)
{
    CXD_AIF(dev)->review_scene = *scene;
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
#define R_OF(p, o) ((p)->r[(o) / 4])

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

static uint8_t aif_rgb_luma(const uint8_t p[3])
{
    return (77 * p[0] + 150 * p[1] + 29 * p[2] + 128) >> 8;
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
    return aif_rgb_luma(p);
}

static void aif_rgb_pair_yc(const uint8_t a[3], const uint8_t b[3],
                            uint8_t out[4])
{
    int r = a[0] + b[0], g = a[1] + b[1], bl = a[2] + b[2];

    /* Full-range BT.601, the inverse of the panel model's matrix. */
    out[0] = CLAMP(128 + ((-43 * r - 85 * g + 128 * bl + 256) >> 9), 0, 255);
    out[1] = aif_rgb_luma(a);
    out[2] = CLAMP(128 + ((128 * r - 107 * g - 21 * bl + 256) >> 9), 0, 255);
    out[3] = aif_rgb_luma(b);
}

enum {
    /* The 60i field allocations begin at these offsets in each native slot. */
    MOVIE_SLOT_SIZE = 0x200000,
    MOVIE_BOTTOM_OFFSET = 0xfd400,
    MOVIE_MAX_WIDTH = 1920,
    MOVIE_FRAME_ROWS = 1080,
    MOVIE_24P_PREVIEW_ROWS = 648,
};

static const AifMovieGeometry movie_mp4 = { 1440, MOVIE_FRAME_ROWS, 1472, false };
/* Stock AVCHD 24p FH programs a full 1920-byte YC row for 1080 rows. */
static const AifMovieGeometry movie_avchd_frame = {
    MOVIE_MAX_WIDTH, MOVIE_FRAME_ROWS, MOVIE_MAX_WIDTH, false,
};
static const AifMovieGeometry movie_60i = { MOVIE_MAX_WIDTH, 540, 1920, true };

static const AifMovieGeometry *aif_movie_geometry(unsigned width, unsigned rows)
{
    if (width == movie_mp4.width && rows == movie_mp4.rows) {
        return &movie_mp4;
    }
    if (width == movie_avchd_frame.width && rows == movie_avchd_frame.rows) {
        return &movie_avchd_frame;
    }
    if (width == movie_60i.width && rows == movie_60i.rows) {
        return &movie_60i;
    }
    return NULL;
}

/* The native RC output-2 strips cover selector 1 in Cb Y Cr Y pairs.
 * The scene is the modeled sensor source. RC optical processing and
 * SPICA filtering are represented by an identity transform here. */
void cxd_aif_movie_strip(DeviceState *dev, const uint8_t *desc)
{
    AifState *s = CXD_AIF(dev);
    uint32_t ctrl = ldl_le_p(desc + 0x14);
    uint32_t addr = ldl_le_p(desc + 0x18);
    uint32_t bytes = ldl_le_p(desc + 0x1c);
    uint32_t skip = ldl_le_p(desc + 0x20);
    uint32_t rows = ldl_le_p(desc + 0x24);
    unsigned offset = addr - 0x60000000;
    bool last = ctrl == 0x10803;

    const AifMovieGeometry *geometry = NULL;
    unsigned pitch = bytes + skip;

    if (bytes <= 2 * MOVIE_MAX_WIDTH && skip <= 2 * MOVIE_MAX_WIDTH &&
        !(pitch & 1) && rows < MOVIE_FRAME_ROWS) {
        geometry = aif_movie_geometry(pitch / 2, rows + 1);
    }
    if (!offset) {
        s->movie_strip_at = 0;
        s->movie_source_ready = false;
        if (s->movie_geometry != geometry) {
            s->movie_source_cached = false;
            s->movie_geometry = geometry;
        }
    }
    if (s->base != 0xf3881000 || s->lv_mode == LV_NONE ||
        s->lv_mode == LV_SWEEP || (!last && ctrl != 0x12803) ||
        !geometry || geometry != s->movie_geometry ||
        offset != s->movie_strip_at || offset >= pitch ||
        !bytes || ((offset | bytes) & 3) || bytes > pitch - offset ||
        last != (offset + bytes == pitch)) {
        s->movie_strip_at = UINT_MAX;
        s->movie_source_ready = false;
        return;
    }
    if (!s->movie_yc) {
        s->movie_yc = g_malloc(2 * MOVIE_MAX_WIDTH * MOVIE_FRAME_ROWS);
    }
    if (!s->movie_source_cached) {
        /* Keep both source parities so APL can publish either field. */
        for (unsigned y = 0; y < MOVIE_FRAME_ROWS; y++) {
            uint8_t *row = s->movie_yc + y * pitch;

            for (unsigned x = offset; x < offset + bytes; x += 4) {
                uint8_t a[3], b[3];

                lv_sample_rgb(s, x / 2, y, geometry->width,
                              MOVIE_FRAME_ROWS, a);
                lv_sample_rgb(s, x / 2 + 1, y, geometry->width,
                              MOVIE_FRAME_ROWS, b);
                aif_rgb_pair_yc(a, b, row + x);
            }
        }
    }
    s->movie_strip_at += bytes;
    if (last) {
        s->movie_source_ready = true;
        s->movie_scene_geometry = s->movie_geometry;
        s->movie_source_cached = s->lv_mode != LV_RAMP;
        s->lv_frame++;
    }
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
            aif_rgb_pair_yc(a, b, px + 2 * i);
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

    /* ch26 (nibble 3) has writer codec 0xF388E000, ch25 (nibble 1) 0xF388C000 */
    bool ycc = s->lv_mode != LV_SWEEP &&
               aif_ycc_output(s, k == 1 ? 0xf388c000 : 0xf388e000, sz);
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
 * Compressed input: the unit's YC reader at rot_unit + 0xD000 (the
 * 0xF30BD000 entry of the av-cam unit object, RE_SA_JPEG.md 7.1) is
 * programmed like the panel readers (cxd90014_ycc.h): +0x24 bypass 0 and
 * +0x28 = the channel's bytes per line mean 1 stored byte per pixel.  Seen
 * when Movie REC starts: the movie surface (1440 x 1080, 0x5C0 B per line)
 * is reduced to the 180 x 135 thumbnail source on unit 0xF30B0000
 * (docs/RE/movie/0009) [H: the reader's other registers are not decoded].
 * Not decoded: filter taps (sampling is nearest-neighbour), other pixel
 * formats.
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
    uint64_t reader = s->rot_unit + 0xD000;
    bool compressed = s->yc_codec && lb0 && !(lb0 % CXD_YCC_BLOCK) &&
                      !(aif_bus_rd(reader + CXD_YCC_BYPASS) & 1) &&
                      aif_bus_rd(reader + CXD_YCC_BYTES) == lb0;
    uint32_t in_bytes = compressed ? iw : iw * 2;

    if ((c0 & 0x800) || (c1 & 0x800) || a0 >= 0x20000000 || a1 >= 0x20000000 ||
        !iw || !ih || !ow || !oh || in_bytes > lb0 || ow * 2 > lb1 ||
        lb0 > 16384 || lb1 > 16384 || n0 < ih || n1 < oh || d0 || iw < 2 ||
        !hs || !vs) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-aif: 0x%08" PRIx64 " rotate unit "
                      "job not moved (in %ux%u out %ux%u ch0 0x%x/0x%x ch1 "
                      "0x%x/0x%x)\n", s->base, iw, ih, ow, oh, c0, lb0, c1,
                      lb1);
        return;
    }
    trace_cxd_aif_rot(s->base, iw, ih, ow, oh, a0, a1, d1);
    g_autofree uint8_t *src = g_malloc(2 * lb0);
    g_autofree uint8_t *code = compressed ? g_malloc(lb0) : NULL;
    g_autofree uint8_t *yv = g_malloc(ow), *cb = g_malloc(ow), *cr = g_malloc(ow);
    g_autofree uint8_t *line = g_malloc(ow * 2);
    int64_t da = 0x80000000ll + a1;
    int64_t sy_last = -1;

    for (uint32_t y = 0; y < oh; y++) {
        uint32_t sy = MIN((vo + (uint64_t)y * vs) >> 12, ih - 1);
        if (sy != sy_last) {
            int64_t la = 0x80000000ll + a0 + (int64_t)sy * ((int64_t)lb0 + sk0);
            if (compressed) {
                address_space_read(&address_space_memory, la,
                                   MEMTXATTRS_UNSPECIFIED, code, lb0);
                for (uint32_t x = 0; x < lb0; x += CXD_YCC_BLOCK) {
                    cxd_ycc_unpack(code + x, src + 2 * x);
                }
            } else {
                address_space_read(&address_space_memory, la,
                                   MEMTXATTRS_UNSPECIFIED, src, iw * 2);
            }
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

/* RC memory strip bank (see the header). */
static void aif_strip_move(AifState *s)
{
    const uint32_t *r = s->strip;
    uint32_t ic = r[0], ia = r[1], ib = r[2], in = r[4] + 1;
    uint32_t oc = r[5], oa = r[6], ob = r[7], on = r[9] + 1;
    int64_t ip = (int64_t)ib + (int32_t)r[3], op = (int64_t)ob + (int32_t)r[8];

    if (((ic | oc) & 0x800) || ia >= 0x20000000 || oa >= 0x20000000) {
        return;                         /* IIB side: Movie output 2 */
    }
    if (!ib || ib != ob || ib > 8192 || in > 4096 || on > 4096 ||
        ip < ib || op < ob) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-aif: RC strip not moved (in 0x%x "
                      "B x %u at 0x%08x, out 0x%x B x %u at 0x%08x)\n",
                      ib, in, ia, ob, on, oa);
        return;
    }
    trace_cxd_aif_strip(ia, oa, ib, in, on);

    /*
     * Horizontal scaler (docs/RE/display/0016 s23).  The 16 strips of one
     * Clear Image / focus-magnifier frame arrive with the output address
     * rising by one strip (ib) each; a break restarts the frame.  +0x34 is
     * the per-output-column source step and +0x58 the running source
     * accumulator (it rises by ib * step per strip).  The crop is centred,
     * so the horizontal unit is U = step + acc0 / 512 (from
     * 2*acc0 + 1024*step = 1024*U).  The source column of output column m of
     * this strip is (acc + m*step) / U, acc being the strip's own +0x58.
     */
    uint32_t step = s->strip[0x34 / 4];
    uint32_t acc = s->strip[0x58 / 4];

    if (!s->strip_frame_seen || oa != s->strip_last_oa + ib) {
        s->strip_in_base = ia;
        s->strip_acc0 = acc;
        s->strip_hu = (int64_t)step + acc / 512;
        s->strip_frame_seen = true;
    }
    s->strip_last_oa = oa;

    /*
     * Engage only for a non-identity centred crop (acc0 != 0) of a
     * compressed YC strip.  The identity case (acc0 == 0, e.g. the
     * magnifier entry and every non-zoom use) and non-compressed strips
     * fall through to the verbatim row copy, so those frames stay
     * byte-identical.
     */
    if (s->rc_hscale && s->strip_acc0 && step && s->strip_hu > (int64_t)step &&
        !(ib % CXD_YCC_BLOCK) &&
        aif_ycc_output(s, 0xf388d000, ib) && aif_rc_ycc(s, ob)) {
        uint32_t W = 16 * ib;           /* CIZ active width (16 strips) */
        g_autofree uint8_t *code = g_malloc(W);
        g_autofree uint8_t *px = g_malloc(2 * W);
        g_autofree uint8_t *outpx = g_malloc(2 * ob);
        g_autofree uint8_t *outcode = g_malloc(ob);
        int64_t sy_last = -1;

        for (uint32_t y = 0; y < on; y++) {
            uint32_t sy = ((uint64_t)2 * y + 1) * in / (2 * (uint64_t)on);

            if ((int64_t)sy != sy_last) {
                address_space_read(&address_space_memory,
                                   0x80000000ull + s->strip_in_base +
                                   (uint64_t)sy * ip, MEMTXATTRS_UNSPECIFIED,
                                   code, W);
                for (uint32_t x = 0; x < W; x += CXD_YCC_BLOCK) {
                    cxd_ycc_unpack(code + x, px + 2 * x);
                }
                for (uint32_t m = 0; m < ob; m++) {
                    uint32_t sx = ((uint64_t)acc + (uint64_t)m * step) /
                                  s->strip_hu;
                    uint32_t p = MIN(sx & ~1u, W - 2);
                    sx = MIN(sx, W - 1);
                    outpx[2 * m] = (m & 1) ? px[p * 2 + 2] : px[p * 2];
                    outpx[2 * m + 1] = px[sx * 2 + 1];
                }
                for (uint32_t x = 0; x < ob; x += CXD_YCC_BLOCK) {
                    cxd_ycc_pack(outpx + 2 * x, outcode + x);
                }
                sy_last = sy;
            }
            address_space_write(&address_space_memory,
                                0x80000000ull + oa + (uint64_t)y * op,
                                MEMTXATTRS_UNSPECIFIED, outcode, ob);
        }
        return;
    }

    g_autofree uint8_t *row = g_malloc(ib);
    int64_t sy_last = -1;

    for (uint32_t y = 0; y < on; y++) {
        uint32_t sy = ((uint64_t)2 * y + 1) * in / (2 * (uint64_t)on);

        if (sy != sy_last) {
            address_space_read(&address_space_memory,
                               0x80000000ull + ia + sy * ip,
                               MEMTXATTRS_UNSPECIFIED, row, ib);
            sy_last = sy;
        }
        address_space_write(&address_space_memory, 0x80000000ull + oa + y * op,
                            MEMTXATTRS_UNSPECIFIED, row, ob);
    }
}

static uint64_t aif_strip_read(void *opaque, hwaddr off, unsigned size)
{
    AifState *s = opaque;
    return s->strip[off / 4];
}

static void aif_strip_write(void *opaque, hwaddr off, uint64_t v,
                            unsigned size)
{
    AifState *s = opaque;
    s->strip[off / 4] = v;
    if (off == 0x6c && (v & 1)) {
        const uint32_t *r = s->strip;
        trace_cxd_aif_strip_regs(r[0x28/4], r[0x2c/4], r[0x30/4], r[0x34/4],
                                 r[0x38/4], r[0x3c/4], r[0x40/4], r[0x44/4],
                                 r[0x48/4]);
        trace_cxd_aif_strip_regs2(r[0x4c/4], r[0x50/4], r[0x54/4], r[0x58/4],
                                  r[0x5c/4], r[0x60/4], r[0x64/4], r[0x68/4]);
        if (s->rc_strips) {
            aif_strip_move(s);
        }
    }
}

static const MemoryRegionOps aif_strip_ops = {
    .read = aif_strip_read, .write = aif_strip_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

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
    uint32_t loaded = s->ld_mask;

    /* Each completed RC job consumes its own staging, including partial loads. */
    s->ld_mask = 0;
    if ((loaded & required) != required || !input[1] || !output[1]) {
        return;
    }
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
static void aif_review_scene_row(const CxdAifScene *scene,
                                 unsigned preview_width, unsigned rows,
                                 unsigned y, bool ycc, uint8_t *out)
{
    const unsigned preview_height = 1080;
    const unsigned crop_w = MIN(AIF_RAW_WIDTH,
                                AIF_RAW_HEIGHT * preview_width /
                                preview_height);
    const unsigned crop_h = MIN(AIF_RAW_HEIGHT, AIF_RAW_WIDTH * preview_height /
                                preview_width);
    const unsigned sy = cxd_aif_scene_axis(y * preview_height / rows,
                                          preview_height, crop_h,
                                          AIF_RAW_HEIGHT, scene->height);
    uint8_t rgb[1024][3];
    const uint8_t *src = scene->pixels +
        (size_t)sy * scene->width * scene->components;

    for (unsigned x = 0; x < ARRAY_SIZE(rgb); x++) {
        unsigned sx = cxd_aif_scene_axis(x * preview_width / ARRAY_SIZE(rgb),
                                         preview_width, crop_w,
                                         AIF_RAW_WIDTH, scene->width);
        const uint8_t *p = src + sx * scene->components;

        if (scene->components == 3) {
            memcpy(rgb[x], p, sizeof(rgb[x]));
        } else {
            memset(rgb[x], *p, sizeof(rgb[x]));
        }
    }
    if (ycc) {
        for (unsigned x = 0; x < ARRAY_SIZE(rgb); x += CXD_YCC_PIXELS) {
            uint8_t px[2 * CXD_YCC_PIXELS];

            for (unsigned i = 0; i < CXD_YCC_PIXELS; i += 2) {
                aif_rgb_pair_yc(rgb[x + i], rgb[x + i + 1], px + 2 * i);
            }
            cxd_ycc_pack(px, out + x);
        }
    } else {
        for (unsigned x = 0; x < ARRAY_SIZE(rgb); x++) {
            out[x] = aif_rgb_luma(rgb[x]);
        }
    }
}

static AifReviewBuffer *aif_review_buffer(AifState *s, uint32_t bus,
                                         bool create)
{
    AifReviewBuffer *free_slot = NULL;

    for (size_t i = 0; i < ARRAY_SIZE(s->review_buffers); i++) {
        AifReviewBuffer *slot = &s->review_buffers[i];

        if (slot->bus == bus) {
            return slot;
        }
        if (create && !slot->bus && !free_slot) {
            free_slot = slot;
        }
    }
    return free_slot;
}

void cxd_aif_review_panel_stop(DeviceState *dev)
{
    AifState *s = CXD_AIF(dev);

    for (size_t i = 0; i < ARRAY_SIZE(s->review_buffers); i++) {
        s->review_buffers[i].live_ready = false;
    }
}

void cxd_aif_review_panel_start(DeviceState *dev, uint32_t pa, uint32_t rows)
{
    static const uint8_t row[1024];
    AifState *s = CXD_AIF(dev);
    const unsigned pitch = 1152;
    uint32_t bus = pa - 0x80000000u;
    AifReviewBuffer *slot;

    if (!bus || bus >= 0x20000000) {
        return;
    }
    slot = aif_review_buffer(s, bus, false);
    if (!slot) {
        return;
    }
    if (rows == 576 || rows == 684) {
        slot->panel_seen = rows == 576 && slot->rows == rows &&
                           slot->pitch == pitch;
        slot->live_ready = false;
        return;
    }
    if (rows != 516 || !slot->panel_seen || !slot->live_ready) {
        return;
    }

    /* A different review surface may still be owned by the panel. */
    for (size_t i = 0; i < ARRAY_SIZE(s->review_buffers); i++) {
        const AifReviewBuffer *other = &s->review_buffers[i];

        if (other != slot && other->bus &&
            bus < other->bus + (other->rows - 1) * other->pitch + sizeof(row) &&
            other->bus < bus + (rows - 1) * pitch + sizeof(row)) {
            return;
        }
    }

    /* The 516-row stock live source has no pixels modeled here. */
    trace_cxd_aif_inject(s->base, 3, bus, sizeof(row), rows);
    for (uint32_t y = 0; y < rows; y++) {
        address_space_write(&address_space_memory, pa + (uint64_t)y * pitch,
                            MEMTXATTRS_UNSPECIFIED, row, sizeof(row));
    }
    *slot = (AifReviewBuffer) { 0 };
}

/* Supply the scene or default pattern to the measured one-shot RC output. */
static void aif_review_output(AifState *s)
{
    const uint32_t input = CH(0);
    const uint32_t output = CH(3);
    const uint32_t input_ctrl = R(input);
    const uint32_t bus = R(output + 0x20);
    const uint32_t rows = R(output + 0x2c) + 1;
    const uint32_t pitch = 1024 + R(output + 0x28);
    unsigned preview_width = 0;
    AifReviewBuffer *slot;

    if (s->lv_mode != LV_NONE || R(input + 0x20) != 0x60000000 ||
        R(output + 0x24) != 1024 ||
        pitch < 1024 || pitch > 4096 || !rows || rows > 684 ||
        !bus || bus + (uint64_t)(rows - 1) * pitch + 1024 > 0x20000000 ||
        R(output + 0x34) || R(output + 0x3c) || R(output + 0x44)) {
        return;
    }

    if (input_ctrl == 0x52803) {
        if (s->busy != 9 || R(input + 0x28) || pitch != 1152 ||
            R(output + 0x30) || R(output + 0x38) || R(output + 0x40)) {
            return;
        }
        if (R(output) == 3 && rows == 516 && R(input + 0x24) == 0xd80 &&
            R(input + 0x2c) + 1 == 516) {
            /*
             * A same-bank live write can complete before or after VPH
             * returns to 516 rows. Retire at the next native panel start.
             * See RE_SA_JPEG.md, Auto Review RC completion and VPH ownership.
             */
            slot = aif_review_buffer(s, bus, false);
            if (slot && slot->panel_seen) {
                slot->live_ready = true;
            }
            return;
        }
        /* Stock Auto Review also uses IIB slot 5 for a 576-row one-shot. */
        if (R(input + 0x24) != 0xaa8 || R(input + 0x2c) + 1 != 1242 ||
            R(output) != 0x10003 || rows != 576) {
            return;
        }
        preview_width = 1920;
    } else if (input_ctrl != 0x2803) {
        return;
    } else if (R(output) == 0x10003 && R(input + 0x24) == 0xaa8) {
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
    } else if (R(output) != 3 || R(input + 0x24) != 0xd80) {
        return;
    }

    slot = aif_review_buffer(s, bus, preview_width != 0);
    if (!slot) {
        return;
    }

    uint8_t row[1024] = { 0 };
    bool ycc = aif_rc_ycc(s, sizeof(row));
    bool scene = preview_width && s->review_scene.pixels;
    trace_cxd_aif_inject(s->base, 3, bus, sizeof(row), rows);
    for (uint32_t y = 0; y < rows; y++) {
        if (scene) {
            aif_review_scene_row(&s->review_scene, preview_width, rows,
                                 y, ycc, row);
        } else if (preview_width) {
            const unsigned mcu_y = y * 1080 / rows / 8;

            for (uint32_t x = 0; x < sizeof(row); x++) {
                const unsigned mcu_x = x * preview_width / sizeof(row) / 16;

                row[x] = 128 + a5k_capture_luma_offset(mcu_x, mcu_y,
                                                      preview_width / 16);
            }
        }
        if (!scene && ycc && preview_width) {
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
    *slot = preview_width ? (AifReviewBuffer) {
        .bus = bus, .pitch = pitch, .rows = rows,
    } : (AifReviewBuffer) { 0 };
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

void cxd_aif_raw_exposure_end(DeviceState *dev, uint16_t code)
{
    AifState *s = CXD_AIF(dev);

    s->raw_pending_tv = code;
}

void cxd_aif_raw_flash(DeviceState *dev, double gain)
{
    AifState *s = CXD_AIF(dev);

    s->raw_pending_flash = gain;
}

static bool aif_raw_still_layout(AifState *s)
{
    const unsigned ch = CH(AIF_RAW_CH);
    const uint64_t dst = R(ch + 0x20);
    const size_t size = AIF_RAW_WIDTH * AIF_RAW_HEIGHT;

    return s->base == 0xf3002000 && s->raw_source && s->lv_img &&
        R(ch) == 3 && R(ch + 0x24) == AIF_RAW_WIDTH && !R(ch + 0x28) &&
        R(ch + 0x2c) == AIF_RAW_HEIGHT - 1 &&
        !R(ch + 0x30) && !R(ch + 0x34) && !R(ch + 0x38) && !R(ch + 0x3c) &&
        !R(ch + 0x40) && !R(ch + 0x44) &&
        dst >= 0x80000000 && dst + size <= 0xa0000000;
}

/*
 * Fixture black pedestal in the ARW2 packed (11-bit) domain.  LibRaw unpacks
 * the a5000 ARW2 stream at about 2x near black, so the legacy pedestal 128
 * decodes to ~256 - half of the firmware-written BlackLevel of 512 (SR2SubIFD,
 * the same value every real ILCE-5000 ARW reports).  raw-black-reference=256
 * places a true-black scene at the real black level (512 after LibRaw) and
 * matches the measured dark floor of three real captures (RE_RAW_DEVELOP
 * calibration section).  The JPEG develop output is unchanged: the develop
 * subtracts the same pedestal it was produced with.
 */
#define AIF_RAW_PEDESTAL_LEGACY 128

static void aif_raw_sample_table(uint16_t table[256], uint16_t reference,
                                 uint16_t tv, double flash, unsigned pedestal)
{
    /*
     * The PGM/PPM fixture models signal above the fixed black pedestal.
     * A main flash adds light in proportion to the scene value (its
     * reflectance), independent of the shutter time (cxd_aif_raw_flash).
     */
    const double gain = (reference && tv ? exp2((reference - tv) / 256.0)
                                         : 1.0) + flash;

    for (unsigned i = 0; i < 256; i++) {
        double sample = pedestal + (6 * i * gain + 0.5);

        table[i] = (uint16_t)MIN(sample, 2047.0);
    }
}

static void aif_raw_still_frame(AifState *s)
{
    const unsigned width = AIF_RAW_WIDTH, height = AIF_RAW_HEIGHT;
    const size_t size = width * height;
    const uint64_t dst = R(CH(AIF_RAW_CH) + 0x20);
    uint16_t samples_by_value[256];

    if (!(s->busy & (1u << AIF_RAW_CH)) || !aif_raw_still_layout(s)) {
        return;
    }

    aif_raw_sample_table(samples_by_value, s->raw_exposure_reference,
                         s->raw_active_tv, s->raw_active_flash,
                         s->raw_black_reference ? s->raw_black_reference
                                                : AIF_RAW_PEDESTAL_LEGACY);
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
                    samples[i] = samples_by_value[source[components * sx +
                                                         color]];
                }
                aif_pack_arw2(row + x + 16 * parity, samples);
            }
        }
    }
    MemTxResult rc = address_space_write(&address_space_memory, dst,
                                         MEMTXATTRS_UNSPECIFIED, image, size);
    if (s->raw_exposure_reference) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "cxd90014-aif: synthetic RAW done 0x%08" PRIx64
                      " Tv 0x%04x reference 0x%04x\n",
                      dst, s->raw_active_tv, s->raw_exposure_reference);
    }
    if (s->raw_active_flash) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "cxd90014-aif: synthetic RAW done 0x%08" PRIx64
                      " with main flash x%.4f\n", dst, s->raw_active_flash);
    }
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

/*
 * A stream between two groups goes through an on-chip buffer slot (bus address
 * 0x60000000, control bit 11).  Control bits 19:16 name the slot.  The firmware
 * takes the slots from an allocator, so the numbers differ from shot to shot;
 * only "the writer and the reader name the same slot" links two channels.
 */
static inline uint32_t iib_form(uint32_t ctrl)
{
    return ctrl & ~0xf0000u;
}

static inline unsigned iib_slot(uint32_t ctrl)
{
    return (ctrl >> 16) & 0xf;
}

/*
 * RC channel 2 -> channel 3 at scale 1: one narrow strip of the developed frame
 * goes from DRAM to on-chip RAM, where the APL reads it.  A 3064-row copy of a
 * 3632-row frame takes the centre rows (the job's vertical start is row 284).
 */
enum {
    CCNR_IRAM = 0x401d8000, CCNR_IRAM_ROW = 0x3000, CCNR_IRAM_PITCH = 480,
    APL_MAX_BYTES = 144,
};

static void ccnr_strip_kick(AifState *owner);

static void aif_ccnr_rc_crop(AifState *s)
{
    const unsigned from_rows = R(CH(2) + 0x2c) + 1;
    const unsigned rows = R(CH(3) + 0x2c) + 1;
    const uint32_t bytes = R(CH(2) + 0x24);
    const uint32_t pitch = bytes + R(CH(2) + 0x28);
    const uint32_t from = R(CH(2) + 0x20), to = R(CH(3) + 0x20);
    const uint32_t x = to - CCNR_IRAM;
    uint8_t row[APL_MAX_BYTES];

    if (!s->ccnr_rc_crop || s->base != 0xf3891000 || s->busy != 0xc ||
        R(CH(2)) != 0x2001 || R(CH(3)) != 1 || x >= CCNR_IRAM_ROW ||
        !bytes || bytes > sizeof(row) || R(CH(3) + 0x24) != bytes ||
        bytes + R(CH(3) + 0x28) != CCNR_IRAM_PITCH ||
        pitch < bytes || pitch > CCNR_IRAM_ROW ||
        !rows || rows > from_rows || from_rows > 4096 ||
        from + (uint64_t)from_rows * pitch > 0x20000000) {
        return;
    }

    const uint64_t first = 0x80000000ull + from + (from_rows - rows) / 2 * pitch;
    for (unsigned y = 0; y < rows; y++) {
        address_space_read(&address_space_memory, first + y * pitch,
                           MEMTXATTRS_UNSPECIFIED, row, bytes);
        address_space_write(&address_space_memory, 0x80000000ull + to +
                            y * CCNR_IRAM_PITCH, MEMTXATTRS_UNSPECIFIED,
                            row, bytes);
    }

    /* Copies follow each other from left to right; the frame may start with
     * its right edge.  Anything else starts a new range. */
    if (x < s->iram_lo || x > s->iram_hi) {
        s->iram_lo = x;
        s->iram_hi = x;
    }
    s->iram_hi = x ? MAX(s->iram_hi, x + bytes) : bytes;
    if (s->ccnr_owner) {
        ccnr_strip_kick(s->ccnr_owner);
    }
}

/* Decode one 11-bit sample of the ARW2 packets emitted by aif_raw_still_frame.
 * The two parity packets each store a 30-bit header and fourteen deltas.
 */
static unsigned aif_arw2_sample(const uint8_t *row, unsigned x)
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
    return sample;
}

/* Undo the fixture mapping of aif_raw_sample_table(): pedestal + 6 x value. */
static unsigned aif_gray_scene_sample(const uint8_t *row, unsigned x,
                                      unsigned pedestal)
{
    const unsigned sample = aif_arw2_sample(row, x);

    return sample > pedestal ? MIN((sample - pedestal) / 6, 255u) : 0;
}

/*
 * Still develop parameters that the firmware programs into the unit-1
 * CamCore bank before the develop strips start (observed with -d unimp
 * write traces of stock captures, docs/RE/emulator/RE_SA_JPEG.md section 12;
 * live view writes the same words in the unit-0 bank, 0xF30xxxxx):
 *   0xF3111900 +0/+4/+8  white balance gain R, G, B, unsigned Q8
 *                        (Daylight 0x2CF/0x100/0x195, Incandescent
 *                        0x1AD/0x100/0x2EE; others in the document); +0xC
 *                        reads 0.
 *   0xF311550C .. +0x2C  3 x 3 colour matrix, row-major, signed Q10; every
 *                        observed row sums to 0x400 (neutral preserved).
 *   0xF31156A4 .. +0x1C  eight words from one av-cam parameter block of
 *                        four signed and four unsigned bytes (setter
 *                        0x43AD2152): the unsigned ones (+0x08, +0x0C,
 *                        +0x18, +0x1C) scale with Creative Style saturation
 *                        (+3: x1.37) and are 0 for B/W; the signed ones do
 *                        not follow saturation.  Both sets change with the
 *                        WB preset and the style.  Modelled as one chroma
 *                        gain, the sum of the unsigned four relative to
 *                        Standard / Daylight (0x54 + 0x63 + 0x53 + 0x56)
 *                        [H: per-hue role of each word not decoded].
 *   0xF3115300 .. +0x17C  tone curve, 96 unsigned 10-bit outputs.  The
 *                        input is the 12-bit linear signal above black (the
 *                        black level words 0xF3111188.. and 0xF3114100.. read
 *                        0x80, the fixture pedestal): six segments of 16
 *                        entries with steps of 8, 8, 16, 32, 64 and 128
 *                        counts, i.e. 0..128, ..256, ..512, ..1024, ..2048,
 *                        ..4096, one octave per segment above 256.  Entry k
 *                        is the output at the end of its step; the curve
 *                        starts at 0.  Contrast and B/W reprogram only this
 *                        table; contrast pivots on output 0x1DA (8-bit 118,
 *                        the sRGB value of 18 % grey), at input ~300.
 *                        Applied only with ccnr-atlas-tone=on.
 */
enum {
    CAMCORE1_WB = 0xf3111900,
    CAMCORE1_MATRIX = 0xf311550c,
    /* The scene fixture is defined as balanced for the Daylight preset:
     * its R/G/B equal the developed output when the firmware programs the
     * Daylight gains below (observed, Q8) [H: fixture convention]. */
    WB_DAYLIGHT_R = 0x2cf, WB_DAYLIGHT_G = 0x100, WB_DAYLIGHT_B = 0x195,
    CAMCORE1_CHROMA = 0xf31156a4,
    CHROMA_STANDARD = 0x54 + 0x63 + 0x53 + 0x56,
};

enum {
    CAMCORE1_CURVE = 0xf3115300,
    CURVE_ENTRIES = 96, CURVE_FULL = 4096,
};

typedef struct AifDevelop {
    float gain[3];              /* relative to the Daylight preset */
    float matrix[3][3];
    unsigned pedestal;          /* fixture black, ARW2 packed domain */
    float chroma;               /* colour-difference gain, Standard = 1 */
    bool tone;                  /* curve[] valid and enabled */
    float curve[CURVE_FULL + 1];    /* 12-bit input -> 8-bit output */
    uint32_t wb[3], mx[9], cg[4];   /* the register words, for the log */
    uint32_t tc[CURVE_ENTRIES];
} AifDevelop;

/*
 * Expand the programmed 96-entry curve to one output per 12-bit input
 * (linear between entries).  An unprogrammed or non-monotonic table leaves
 * the linear model in place.
 */
static void aif_develop_curve(AifDevelop *dv)
{
    unsigned x0 = 0, prev = 0;
    float y0 = 0;

    for (int k = 0; k < CURVE_ENTRIES; k++) {
        dv->tc[k] = aif_bus_rd(CAMCORE1_CURVE + 4 * k);
        if (dv->tc[k] > 0x3ff || dv->tc[k] < prev) {
            dv->tone = false;
            return;
        }
        prev = dv->tc[k];
    }
    if (prev < 0x200) {
        dv->tone = false;
        return;
    }
    dv->curve[0] = 0;
    for (int k = 0; k < CURVE_ENTRIES; k++) {
        const unsigned step = k < 32 ? 8 : 16u << (k / 16 - 2);
        const float y1 = dv->tc[k] * (255.0f / 1023);

        for (unsigned i = 1; i <= step; i++) {
            dv->curve[x0 + i] = y0 + (y1 - y0) * i / step;
        }
        x0 += step;
        y0 = y1;
    }
    assert(x0 == CURVE_FULL);
}

static void aif_develop_params(AifDevelop *dv, bool tone)
{
    static const unsigned day[3] = {
        WB_DAYLIGHT_R, WB_DAYLIGHT_G, WB_DAYLIGHT_B,
    };
    bool matrix_ok = true;

    for (int c = 0; c < 3; c++) {
        dv->wb[c] = aif_bus_rd(CAMCORE1_WB + 4 * c) & 0xffff;
    }
    for (int c = 0; c < 3; c++) {
        /* An unprogrammed bank reads 0: keep the fixture neutral. */
        dv->gain[c] = dv->wb[c] && dv->wb[1] ?
            ((float)dv->wb[c] / dv->wb[1]) / ((float)day[c] / day[1]) : 1.0f;
    }
    for (int i = 0; i < 9; i++) {
        dv->mx[i] = aif_bus_rd(CAMCORE1_MATRIX + 4 * i);
    }
    for (int r = 0; r < 3; r++) {
        int32_t sum = 0;
        for (int c = 0; c < 3; c++) {
            sum += (int32_t)dv->mx[3 * r + c];
        }
        matrix_ok &= sum > 0x200 && sum < 0x800;
    }
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            dv->matrix[r][c] = !matrix_ok ? (r == c) :
                (int32_t)dv->mx[3 * r + c] / 1024.0f;
        }
    }
    int32_t chroma = 0;
    for (int i = 0; i < 4; i++) {
        static const unsigned at[4] = { 0x08, 0x0c, 0x18, 0x1c };
        dv->cg[i] = aif_bus_rd(CAMCORE1_CHROMA + at[i]);
        chroma += (int32_t)dv->cg[i];
    }
    /* Only a programmed develop pass (valid matrix) can turn chroma off. */
    dv->chroma = !matrix_ok ? 1.0f :
                 CLAMP((float)chroma / CHROMA_STANDARD, 0.0f, 4.0f);
    dv->tone = tone && matrix_ok;
    if (dv->tone) {
        aif_develop_curve(dv);
    }
}

/*
 * One Bayer sample in the value domain: the ARW2 count above the fixture black
 * pedestal, divided by the fixture's counts-per-step (6, or 1 when the tone
 * curve keeps 12-bit counts).  Below black reads 0.
 */
static float aif_sv(const uint8_t *row, unsigned c, unsigned pedestal,
                    float unit)
{
    const unsigned s = aif_arw2_sample(row, c);

    return s > pedestal ? (s - pedestal) / unit : 0.0f;
}

/*
 * Per-pixel bilinear demosaic of the RGGB Bayer field (even rows R/G, odd rows
 * G/B; absolute column/row parity, as the fixture encoder lays the samples down
 * in aif_raw_still_frame()).  Output pixel (row rr, column c) carries one Bayer
 * sample; the two missing colours are interpolated from the 3 x 3 neighbourhood
 * (above / mid / below rows), the borders mirrored.  This replaces the earlier
 * per-quad sampling (one R, one mean-G, one B per 2 x 2 block, flagged [H]),
 * so developed luma is now per output pixel, not per quad.  Returns R, G, B in
 * the value domain of aif_sv() (white balance, matrix and tone follow in
 * aif_develop_rgb()).  A flat neighbourhood gives exactly the per-quad result,
 * so neutral and interior-of-patch pixels are unchanged.
 */
static void aif_demosaic(const uint8_t *above, const uint8_t *mid,
                         const uint8_t *below, unsigned c, unsigned cmax,
                         bool row_odd, unsigned pedestal, float unit,
                         float cam[3])
{
    const unsigned cl = c > 0 ? c - 1 : 1;
    const unsigned cr = c < cmax ? c + 1 : cmax - 1;
    const bool col_odd = c & 1u;
    const float C  = aif_sv(mid, c, pedestal, unit);
    const float L  = aif_sv(mid, cl, pedestal, unit);
    const float Rr = aif_sv(mid, cr, pedestal, unit);
    const float U  = aif_sv(above, c, pedestal, unit);
    const float D  = aif_sv(below, c, pedestal, unit);
    const float UL = aif_sv(above, cl, pedestal, unit);
    const float UR = aif_sv(above, cr, pedestal, unit);
    const float DL = aif_sv(below, cl, pedestal, unit);
    const float DR = aif_sv(below, cr, pedestal, unit);

    if (!row_odd && !col_odd) {             /* R site */
        cam[0] = C;
        cam[1] = (U + D + L + Rr) / 4;
        cam[2] = (UL + UR + DL + DR) / 4;
    } else if (row_odd && col_odd) {        /* B site */
        cam[2] = C;
        cam[1] = (U + D + L + Rr) / 4;
        cam[0] = (UL + UR + DL + DR) / 4;
    } else if (!row_odd && col_odd) {       /* Gr site: R left/right, B up/down */
        cam[1] = C;
        cam[0] = (L + Rr) / 2;
        cam[2] = (U + D) / 2;
    } else {                                /* Gb site: B left/right, R up/down */
        cam[1] = C;
        cam[2] = (L + Rr) / 2;
        cam[0] = (U + D) / 2;
    }
}

/*
 * Mirror a Bayer column index into [0, cmax] with reflect-101 (the edge pixel
 * is not repeated: -1 -> 1, cmax + 1 -> cmax - 1), matching the distance-1
 * mirroring aif_demosaic() does with its cl/cr.
 */
static unsigned aif_mir_col(int c, unsigned cmax)
{
    if (c < 0) {
        c = -c;
    }
    if (c > (int)cmax) {
        c = 2 * (int)cmax - c;
    }
    return (unsigned)c;
}

/*
 * Malvar-He-Cutler (2004) gradient-corrected linear demosaic
 * ("High-Quality Linear Interpolation for Demosaicing of Bayer-Patterned
 * Color Images").  Each interpolated colour is the bilinear estimate corrected
 * by a fraction of the discrete Laplacian of the channel known at that site,
 * using the paper's four 5 x 5 filters (all normalised by 1/8):
 *
 *   G at R/B        opposite at R/B    chroma at G,         chroma at G,
 *   (plus)          (diagonal)         horizontal target    vertical target
 *       -1               -3/2                 1/2                -1
 *     2  4  2         2   6   2          -1   0  -1          -1  4  -1
 *       -1          -3/2  6 -3/2         -1   4   5   4  -1  1/2  0  5  0 1/2
 *       2  4  2         2   6   2          -1   0  -1          -1  4  -1
 *       -1               -3/2                 1/2                -1
 *
 * This corrects colour at luminance edges, reducing the chroma fringing the
 * bilinear aif_demosaic() leaves there.  The site is selected from absolute
 * row/column parity exactly as in aif_demosaic().  band[0..4] are five Bayer
 * rows (rr-2 .. rr+2, replicated at the frame's top/bottom by the caller);
 * columns are mirrored with reflect-101.  Every filter sums to 8, so on a flat
 * neighbourhood (all Laplacians zero) each colour equals the known value: flat
 * interiors and neutral regions reproduce the per-quad bytes exactly, like the
 * bilinear path.  A correction term can push an estimate below zero; the value
 * domain is non-negative (bilinear never was), so the result is clamped to 0.
 */
static void aif_demosaic_malvar(uint8_t *const band[5], unsigned c,
                                unsigned cmax, bool row_odd, unsigned pedestal,
                                float unit, float cam[3])
{
    const unsigned cl1 = aif_mir_col((int)c - 1, cmax);
    const unsigned cr1 = aif_mir_col((int)c + 1, cmax);
    const unsigned cl2 = aif_mir_col((int)c - 2, cmax);
    const unsigned cr2 = aif_mir_col((int)c + 2, cmax);
    const bool col_odd = c & 1u;

#define SV(ROW, COL) aif_sv(band[ROW], (COL), pedestal, unit)
    const float C  = SV(2, c);                       /* site value (mid row) */
    const float L1 = SV(2, cl1), R1 = SV(2, cr1);    /* horizontal distance 1 */
    const float L2 = SV(2, cl2), R2 = SV(2, cr2);    /* horizontal distance 2 */
    const float U1 = SV(1, c),   D1 = SV(3, c);      /* vertical distance 1 */
    const float U2 = SV(0, c),   D2 = SV(4, c);      /* vertical distance 2 */
    const float UL = SV(1, cl1), UR = SV(1, cr1);    /* diagonal distance 1 */
    const float DL = SV(3, cl1), DR = SV(3, cr1);
#undef SV
    const float cross = U2 + D2 + L2 + R2;    /* distance-2 plus arm */
    const float diag  = UL + UR + DL + DR;    /* distance-1 x arm */
    const float g_at_rb  = (4 * C + 2 * (U1 + D1 + L1 + R1) - cross) / 8;
    const float opp_diag = (6 * C + 2 * diag - 1.5f * cross) / 8;
    /* chroma at a green site: horizontal-neighbour (hpair) or vertical (vpair) */
    const float hpair = (5 * C + 4 * (L1 + R1) - (L2 + R2) - diag
                         + 0.5f * (U2 + D2)) / 8;
    const float vpair = (5 * C + 4 * (U1 + D1) - (U2 + D2) - diag
                         + 0.5f * (L2 + R2)) / 8;

    if (!row_odd && !col_odd) {             /* R site */
        cam[0] = C;
        cam[1] = g_at_rb;
        cam[2] = opp_diag;
    } else if (row_odd && col_odd) {        /* B site */
        cam[2] = C;
        cam[1] = g_at_rb;
        cam[0] = opp_diag;
    } else if (!row_odd && col_odd) {       /* Gr site: R left/right, B up/down */
        cam[1] = C;
        cam[0] = hpair;
        cam[2] = vpair;
    } else {                                /* Gb site: B left/right, R up/down */
        cam[1] = C;
        cam[2] = hpair;
        cam[0] = vpair;
    }
    cam[0] = MAX(cam[0], 0.0f);
    cam[1] = MAX(cam[1], 0.0f);
    cam[2] = MAX(cam[2], 0.0f);
}

/*
 * The develop chain of RE_SA_JPEG.md section 12/13, unchanged: white balance
 * gain, the 3 x 3 colour matrix, and (with ccnr-atlas-tone) the tone curve.
 * Input and output stay in the value domain / 8-bit (or 12-bit with the curve).
 */
static void aif_develop_rgb(const AifDevelop *dv, const float cam[3],
                            float rgb[3])
{
    const float top = dv->tone ? CURVE_FULL : 255.0f;
    const float c[3] = {
        cam[0] * dv->gain[0], cam[1] * dv->gain[1], cam[2] * dv->gain[2],
    };

    for (int r = 0; r < 3; r++) {
        rgb[r] = dv->matrix[r][0] * c[0] + dv->matrix[r][1] * c[1] +
                 dv->matrix[r][2] * c[2];
        rgb[r] = CLAMP(rgb[r], 0.0f, top);
        if (dv->tone) {
            const unsigned i = MIN((unsigned)rgb[r], CURVE_FULL - 1u);
            rgb[r] = dv->curve[i] + (dv->curve[i + 1] - dv->curve[i]) *
                     (rgb[r] - i);
        }
    }
}

/*
 * Pack one Cb Y Cr Y output pair: studio-range BT.601 with per-pixel luma (y0,
 * y1 from the two developed pixels) and 4:2:0-style shared chroma (from their
 * mean), scaled by the chroma gain.  A flat pair reproduces the per-quad bytes.
 */
static void aif_pack_ycbcr(const float rgb0[3], const float rgb1[3],
                           float chroma, uint8_t *yc)
{
    const float y0 = 16 + (65.481f * rgb0[0] + 128.553f * rgb0[1] +
                           24.966f * rgb0[2]) / 255;
    const float y1 = 16 + (65.481f * rgb1[0] + 128.553f * rgb1[1] +
                           24.966f * rgb1[2]) / 255;
    const float mr = (rgb0[0] + rgb1[0]) / 2;
    const float mg = (rgb0[1] + rgb1[1]) / 2;
    const float mb = (rgb0[2] + rgb1[2]) / 2;
    const float cb = 128 + chroma * (-37.797f * mr - 74.203f * mg +
                                     112.0f * mb) / 255;
    const float cr = 128 + chroma * (112.0f * mr - 93.786f * mg -
                                     18.214f * mb) / 255;
    yc[0] = lrintf(CLAMP(cb, 16.0f, 240.0f));
    yc[1] = lrintf(CLAMP(y0, 16.0f, 235.0f));
    yc[2] = lrintf(CLAMP(cr, 16.0f, 240.0f));
    yc[3] = lrintf(CLAMP(y1, 16.0f, 235.0f));
}

/*
 * CamCore develops the RAW in three overlapping strips (channel 0 reads, channel
 * 4 writes a buffer slot) and RC channels 0 -> 1 store them side by side as one
 * packed Cb Y Cr Y frame: 5456 x 3632, or 5504 x 3632 with padding for a
 * multi-frame scene mode.  This model takes the luma from the RAW samples and
 * leaves the chroma neutral; development, distortion and colour are not
 * modelled, and the columns and rows of the crop are centred [H].
 * ccnr-atlas-colour=on develops colour instead: a per-pixel demosaic of the
 * RGGB Bayer field (bilinear aif_demosaic by default; the Malvar
 * gradient-corrected aif_demosaic_malvar with demosaic=malvar), then white
 * balance and the colour matrix from the unit-1 registers (aif_develop_rgb);
 * luma is per output pixel.  ccnr-atlas-tone=on adds the programmed tone curve.
 */
static void aif_ccnr_gray_atlas(AifState *s)
{
    enum { raw_pitch = 5504, raw_visible = 5472 };
    const uint64_t raw_ch = 0xf3102200, iib_ch = 0xf3102400;
    const uint32_t to = R(CH(1) + 0x20), bytes = R(CH(1) + 0x24);
    const uint32_t pitch = bytes + R(CH(1) + 0x28);
    const unsigned rows = R(CH(1) + 0x2c) + 1;

    if (!s->ccnr_atlas_gray || s->base != 0xf3891000 || s->busy != 3 ||
        iib_form(R(CH(0))) != 0x2801 || R(CH(0) + 0x20) != 0x60000000 ||
        R(CH(1)) != 1 || R(CH(1) + 0x30) || R(CH(1) + 0x34) ||
        !bytes || (bytes & 3) || pitch < bytes || pitch > CCNR_IRAM_ROW ||
        rows > 4096 || to + (uint64_t)rows * pitch > 0x20000000) {
        return;
    }

    /*
     * CamCore's producer has started the corresponding IIB burst.  Its group
     * IRQ follows the RC's, so do the data move before RC done.  The CamCore
     * group completes on its free-running frame end, which can fall between
     * the CamCore start and this RC start; its channels then read as idle.
     * On the chip the IIB stream cannot finish before the RC drains it, so
     * use the descriptor that the CamCore group latched at its start
     * (docs/RE/imaging/0017 section 12).  Without that, the left strip was
     * skipped and the next strip was taken as the left one: the rest of the
     * frame moved right by that strip's RAW overlap (76 pixels).
     */
    AifState *cam = s->ccnr_camcore;
    uint32_t d[9];
    const bool latched = cam && cam->develop_latched;
    if (latched) {
        memcpy(d, cam->develop, sizeof(d));
    } else {
        const uint64_t at[9] = {
            raw_ch, raw_ch + 0x20, raw_ch + 0x24, raw_ch + 0x28, raw_ch + 0x2c,
            iib_ch, iib_ch + 0x20, iib_ch + 0x24, iib_ch + 0x2c,
        };
        for (int i = 0; i < ARRAY_SIZE(at); i++) {
            d[i] = aif_bus_rd(at[i]);
        }
    }
    const uint32_t raw_addr = d[1];
    const uint32_t raw_bytes = d[2];
    const unsigned raw_rows = d[4] + 1;
    const uint32_t out = d[5];
    if (d[0] != 3 || iib_form(out) != 0x803 ||
        iib_slot(out) != iib_slot(R(CH(0))) ||
        d[6] != 0x60000000 || d[7] != R(CH(0) + 0x24) ||
        d[8] != rows - 1 || raw_bytes + d[3] != raw_pitch ||
        raw_rows < rows || raw_rows > 4096 || raw_addr < 0x80000000) {
        return;
    }
    if (latched) {
        cam->develop_latched = false;
    }

    /* A strip that does not continue the previous one is the left one. */
    if (to != s->atlas_next || pitch != s->atlas_pitch) {
        s->ccnr_develop++;
        s->atlas_bus = to;
        s->atlas_pitch = pitch;
        s->atlas_raw = raw_addr;
    }
    s->atlas_next = to + bytes;

    const unsigned margin = pitch / 2 < raw_visible ?
                            (raw_visible - pitch / 2) / 2 : 0;
    const unsigned left = margin + (to - s->atlas_bus) / 2;
    const uint64_t top = s->atlas_raw +
                         (uint64_t)(raw_rows - rows) / 2 * raw_pitch;
    bool rows_done = false;
    g_autofree uint8_t *raw = g_malloc(raw_pitch * 2);
    g_autofree uint8_t *yc = g_malloc(bytes);
    /* The colour path also reads the second row of the last quad. */
    if (top + (uint64_t)(rows + s->ccnr_atlas_colour) * raw_pitch >
        0xa0000000) {
        return;
    }
    if (s->ccnr_atlas_colour) {
        /* Frame row of output row 0; the RAW read starts at frame row 0. */
        const unsigned first = (raw_rows - rows) / 2;
        const unsigned cmax = raw_visible - 1;   /* last Bayer column, mirrored */
        AifDevelop dv = { 0 };

        aif_develop_params(&dv, s->ccnr_atlas_tone);
        dv.pedestal = s->raw_black_reference ? s->raw_black_reference
                                             : AIF_RAW_PEDESTAL_LEGACY;
        const float unit = dv.tone ? 1.0f : 6.0f;

        if (s->demosaic_malvar) {
            /*
             * Malvar needs the 5 x 5 neighbourhood, so a rolling FIVE-row
             * window (rr-2 .. rr+2), the top/bottom two rows replicated.
             */
            g_autofree uint8_t *win = g_malloc((size_t)raw_pitch * 5);
            uint8_t *band[5] = {
                win, win + raw_pitch, win + 2 * raw_pitch,
                win + 3 * raw_pitch, win + 4 * raw_pitch,
            };
            for (unsigned y = 0; y < rows; y++) {
                const int rr = (int)first + (int)y;
                for (int b = 0; b < 5; b++) {
                    const int r = CLAMP(rr - 2 + b, 0, (int)raw_rows - 1);
                    address_space_read(&address_space_memory, s->atlas_raw +
                                       (uint64_t)r * raw_pitch,
                                       MEMTXATTRS_UNSPECIFIED, band[b],
                                       raw_pitch);
                }
                const bool row_odd = rr & 1;
                for (unsigned x = 0; x + 1 < bytes / 2; x += 2) {
                    float cam0[3], cam1[3], rgb0[3], rgb1[3];
                    aif_demosaic_malvar(band, MIN(left + x, cmax), cmax,
                                        row_odd, dv.pedestal, unit, cam0);
                    aif_demosaic_malvar(band, MIN(left + x + 1, cmax), cmax,
                                        row_odd, dv.pedestal, unit, cam1);
                    aif_develop_rgb(&dv, cam0, rgb0);
                    aif_develop_rgb(&dv, cam1, rgb1);
                    aif_pack_ycbcr(rgb0, rgb1, dv.chroma, yc + 2 * x);
                }
                address_space_write(&address_space_memory,
                                    0x80000000ull + to + (uint64_t)y * pitch,
                                    MEMTXATTRS_UNSPECIFIED, yc, bytes);
            }
        } else {
        /*
         * A rolling three-row window over the ARW2 Bayer field (above / mid /
         * below) feeds the per-pixel bilinear demosaic.  mid is the frame row
         * of this output row; above/below are its vertical neighbours, mirrored
         * at the top and bottom of the frame.
         */
        g_autofree uint8_t *win = g_malloc((size_t)raw_pitch * 3);
        uint8_t *band[3] = { win, win + raw_pitch, win + 2 * raw_pitch };
        for (unsigned y = 0; y < rows; y++) {
            const int rr = (int)first + (int)y;
            for (int b = 0; b < 3; b++) {
                const int r = CLAMP(rr - 1 + b, 0, (int)raw_rows - 1);
                address_space_read(&address_space_memory, s->atlas_raw +
                                   (uint64_t)r * raw_pitch,
                                   MEMTXATTRS_UNSPECIFIED, band[b], raw_pitch);
            }
            const bool row_odd = rr & 1;
            for (unsigned x = 0; x + 1 < bytes / 2; x += 2) {
                float cam0[3], cam1[3], rgb0[3], rgb1[3];
                aif_demosaic(band[0], band[1], band[2],
                             MIN(left + x, cmax), cmax, row_odd,
                             dv.pedestal, unit, cam0);
                aif_demosaic(band[0], band[1], band[2],
                             MIN(left + x + 1, cmax), cmax, row_odd,
                             dv.pedestal, unit, cam1);
                aif_develop_rgb(&dv, cam0, rgb0);
                aif_develop_rgb(&dv, cam1, rgb1);
                aif_pack_ycbcr(rgb0, rgb1, dv.chroma, yc + 2 * x);
            }
            address_space_write(&address_space_memory,
                                0x80000000ull + to + (uint64_t)y * pitch,
                                MEMTXATTRS_UNSPECIFIED, yc, bytes);
        }
        }
        qemu_log_mask(LOG_GUEST_ERROR, "cxd90014-aif: CCNR colour develop%s, WB "
                      "0x%x/0x%x/0x%x, chroma %d %d %d %d, "
                      "matrix %d %d %d / %d %d %d / %d %d %d\n",
                      s->demosaic_malvar ? " (Malvar)" : " (bilinear)",
                      dv.wb[0], dv.wb[1], dv.wb[2],
                      (int32_t)dv.cg[0], (int32_t)dv.cg[1],
                      (int32_t)dv.cg[2], (int32_t)dv.cg[3],
                      (int32_t)dv.mx[0], (int32_t)dv.mx[1], (int32_t)dv.mx[2],
                      (int32_t)dv.mx[3], (int32_t)dv.mx[4], (int32_t)dv.mx[5],
                      (int32_t)dv.mx[6], (int32_t)dv.mx[7], (int32_t)dv.mx[8]);
        if (s->ccnr_atlas_tone) {
            GString *t = g_string_new(NULL);
            for (int k = 0; k < CURVE_ENTRIES; k++) {
                g_string_append_printf(t, " %x", dv.tc[k]);
            }
            qemu_log_mask(LOG_GUEST_ERROR, "cxd90014-aif: CCNR tone curve %s:"
                          "%s\n", dv.tone ? "applied" : "not applied", t->str);
            g_string_free(t, true);
        }
        rows_done = true;
    }
    for (unsigned y = 0; y < rows && !rows_done; y++) {
        address_space_read(&address_space_memory, top + y * raw_pitch,
                           MEMTXATTRS_UNSPECIFIED, raw, raw_pitch);
        for (unsigned x = 0; x < bytes / 2; x++) {
            const unsigned gray = aif_gray_scene_sample(raw,
                MIN(left + x, raw_pitch - 1),
                s->raw_black_reference ? s->raw_black_reference
                                       : AIF_RAW_PEDESTAL_LEGACY);
            yc[2 * x] = 128;
            yc[2 * x + 1] = 16 + (219 * gray + 127) / 255;
        }
        address_space_write(&address_space_memory,
                            0x80000000ull + to + (uint64_t)y * pitch,
                            MEMTXATTRS_UNSPECIFIED, yc, bytes);
    }

    qemu_log_mask(LOG_GUEST_ERROR, "cxd90014-aif: CCNR frame strip, %u bytes x "
                  "%u rows, RAW 0x%08x to bus 0x%08x%s\n", bytes, rows, raw_addr,
                  to, latched && aif_bus_rd(raw_ch) != 3 ?
                  " (CamCore already retired, latched descriptor)" : "");
}

enum {
    APL_ROWS = 3064, APL_STILL_WIDTH = 5456,
    APL_STRIP_US = 50, /* [H] time of one strip */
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

static void apl_start_write(void *opaque, hwaddr off, uint64_t value,
                            unsigned size)
{
    AifState *s = opaque;

    if (!value) {
        s->apl_pending = false;
        s->movie_destination = 0;
    } else if (value == 1 && s->apl_start == 0) {
        const unsigned width = aif_bus_rd(0xf3850024);
        const uint32_t output = aif_bus_rd(0xf38504a4);

        s->apl_rows = aif_bus_rd(0xf3850028);
        const AifMovieGeometry *geometry = aif_movie_geometry(width,
                                                             s->apl_rows);
        unsigned offset = output & (MOVIE_SLOT_SIZE - 1);
        unsigned output_rows = aif_bus_rd(0xf385202c);

        if (geometry && s->movie_rc && aif_bus_rd(0xf3850400) == 0x62000000 &&
            output >= 0x100000 &&
            output_rows <= geometry->rows &&
            output <= 0x20000000 - geometry->pitch * output_rows &&
            (!offset || (geometry->fields && offset == MOVIE_BOTTOM_OFFSET)) &&
            aif_ycc_output(s, 0xf3852000, geometry->pitch) &&
            (output_rows == geometry->rows ||
             (geometry == &movie_avchd_frame &&
              output_rows == MOVIE_24P_PREVIEW_ROWS &&
              aif_bus_rd(0xf385002c) == width))) {
            if (s->movie_geometry != geometry ||
                s->movie_output_rows != output_rows) {
                s->movie_output_cached = 0;
                s->movie_geometry = geometry;
                s->movie_output_rows = output_rows;
            }
            s->movie_destination = output;
            s->movie_parity = offset != 0;
            s->apl_start = value;
            return;
        }
        if (!s->ccnr_iib_identity) {
            s->apl_start = value;
            return;
        }
        s->apl_bytes = 2 * width;
        s->apl_route = (output >> 24) & 0xf;
        s->apl_bus = aif_bus_rd(0xf38504a0) + 2 * aif_bus_rd(0xf3851818);
        s->apl_x = aif_bus_rd(0xf38500f4);
        s->apl_pending = (output & ~0x0f000000u) == 0x60000020 && width &&
            s->apl_bytes <= APL_MAX_BYTES && s->apl_rows &&
            s->apl_rows <= 4096 && s->apl_bus >= CCNR_IRAM &&
            s->apl_bus < CCNR_IRAM + CCNR_IRAM_ROW &&
            aif_bus_rd(0xf3851828) == CCNR_IRAM_PITCH / 2;
        if (!s->apl_pending) {
            qemu_log_mask(LOG_UNIMP, "cxd90014-aif: APL strip %u x %u from "
                          "0x%08x to 0x%08x not run\n", width, s->apl_rows,
                          s->apl_bus, output);
        }
    }
    s->apl_start = value;
    ccnr_strip_kick(s);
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

/*
 * One APL strip runs as a stream: the APL reads it from on-chip RAM and writes
 * a buffer slot, VFX channel 0 reads that slot, and VFX channels 3 and 4 write
 * one slot each.  Every reader of those slots has to be armed before the strip
 * can move:
 *   SPICA    main JPEG
 *   F30A/B   resize to the 1920x1080 preview, or (scale 1, all rows) a frame in
 *            DRAM for a framing capture (docs/RE/imaging/0017)
 * A RAW-only still has no SPICA reader.  APL and VFX do not change the pixels
 * here [H]; the SPICA output is not modelled, the SA encoder has its own source.
 */
static void aif_complete(AifState *s);

static bool iib_stream(const AifState *s, unsigned k, uint32_t form)
{
    return (s->busy & (1u << k)) && iib_form(s->r[CH(k) / 4]) == form &&
        s->r[(CH(k) + 0x20) / 4] == 0x60000000;
}

/* VFX input that only the APL can fill: one narrow strip, not sent by the RC. */
static bool ccnr_vfx_armed(const AifState *vfx)
{
    const AifState *rc = vfx->ccnr_receiver ? vfx->ccnr_receiver->ccnr_crop
                                            : NULL;

    /* Panorama JPEG strips also use this input shape. Their VFX job
     * starts channel 1 to read its LUT (RE_INTERMITTENT_FAULTS.md). */
    return rc && !(vfx->busy & (1u << 1)) && iib_stream(vfx, 0, 0x801) &&
        vfx->r[(CH(0) + 0x24) / 4] <= APL_MAX_BYTES &&
        /* continuous drive: RC channel 3 streams into the VFX */
        !(iib_stream(rc, 3, 0x801) &&
          iib_slot(rc->r[CH(3) / 4]) == iib_slot(vfx->r[CH(0) / 4]));
}

static bool ccnr_resize_armed(const AifState *s)
{
    return s->rot_unit && s->ccnr_iib_identity && s->busy == 3 &&
        iib_stream(s, 0, 0x2801) && s->r[CH(1) / 4] == 1 &&
        s->r[(CH(0) + 0x24) / 4] <= APL_MAX_BYTES;
}

static bool ccnr_spica_armed(const AifState *s)
{
    const AifState *vfx = s->ccnr_source;

    return vfx && s->busy == 3 &&
        iib_stream(s, 0, 0x803) && iib_stream(s, 1, 0x803) &&
        ccnr_vfx_armed(vfx) && iib_stream(vfx, 3, 0x801) &&
        iib_slot(vfx->r[CH(3) / 4]) == iib_slot(s->r[CH(0) / 4]);
}

/* The group that is armed to read this strip from @slot, or NULL. */
static AifState *ccnr_reader(AifState *owner, unsigned slot)
{
    AifState *units[] = { owner->ccnr_thumb, owner->ccnr_thumb_alt };

    if (ccnr_spica_armed(owner) && iib_slot(R_OF(owner, CH(0))) == slot &&
        R_OF(owner, CH(0) + 0x24) == owner->apl_bytes * owner->apl_rows) {
        return owner;
    }
    for (int i = 0; i < ARRAY_SIZE(units); i++) {
        AifState *u = units[i];

        if (u && ccnr_resize_armed(u) && iib_slot(R_OF(u, CH(0))) == slot &&
            R_OF(u, CH(0) + 0x24) == owner->apl_bytes &&
            R_OF(u, CH(0) + 0x2c) == owner->apl_rows - 1) {
            return u;
        }
    }
    return NULL;
}

/* Fills @reader (channels 3 and 4) when every part of the strip is there. */
static bool ccnr_strip_ready(AifState *owner, AifState *reader[2])
{
    AifState *vfx = owner->ccnr_source;
    const AifState *rc = owner->ccnr_crop;
    const uint32_t first = owner->apl_bus - CCNR_IRAM;

    reader[0] = reader[1] = NULL;
    if (!owner->apl_pending || !vfx || !rc || !ccnr_vfx_armed(vfx) ||
        !(vfx->busy & 0x18) ||
        iib_slot(R_OF(vfx, CH(0))) != owner->apl_route ||
        R_OF(vfx, CH(0) + 0x24) != owner->apl_bytes ||
        R_OF(vfx, CH(0) + 0x2c) != owner->apl_rows - 1 ||
        first < rc->iram_lo || first + owner->apl_bytes > rc->iram_hi) {
        return false;
    }
    for (int i = 0; i < 2; i++) {
        const unsigned k = 3 + i;

        if (!(vfx->busy & (1u << k))) {
            continue;
        }
        if (!iib_stream(vfx, k, 0x801) ||
            R_OF(vfx, CH(k) + 0x24) != owner->apl_bytes ||
            R_OF(vfx, CH(k) + 0x2c) != owner->apl_rows - 1) {
            return false;
        }
        reader[i] = ccnr_reader(owner, iib_slot(R_OF(vfx, CH(k))));
        if (!reader[i]) {
            return false;
        }
    }
    return true;
}

/*
 * Resize unit: +0x1018/+0x101C steps and +0x1020/+0x1024 start, Q12, relative
 * to the strip.  Nearest sample; the filter taps are not modelled.
 */
static void ccnr_resize_strip(AifState *u, const AifState *owner,
                              const uint8_t *pixels)
{
    const uint32_t xs = aif_bus_rd(u->base + 0x1018);
    const uint32_t ys = aif_bus_rd(u->base + 0x101c);
    const uint32_t x0 = aif_bus_rd(u->base + 0x1020);
    const uint32_t y0 = aif_bus_rd(u->base + 0x1024);
    const uint32_t out = R_OF(u, CH(1) + 0x24);
    const uint32_t rows = R_OF(u, CH(1) + 0x2c) + 1;
    const uint64_t pitch = (uint64_t)out + R_OF(u, CH(1) + 0x28);
    const uint64_t dst = R_OF(u, CH(1) + 0x20);
    uint8_t row[APL_MAX_BYTES];

    if (!out || (out & 3) || out > sizeof(row) || rows > owner->apl_rows ||
        dst + (rows - 1) * pitch + out > 0x20000000) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-aif: CCNR resize %u bytes x %u rows "
                      "to 0x%08" PRIx64 " not done\n", out, rows, dst);
        return;
    }
    for (uint32_t y = 0; y < rows; y++) {
        const uint64_t sy = MIN((y0 + (uint64_t)ys * y) >> 12,
                                owner->apl_rows - 1);
        const uint8_t *in = pixels + sy * owner->apl_bytes;

        for (uint32_t x = 0; x < out / 2; x++) {
            const uint32_t sx = MIN((x0 + (uint64_t)xs * x) >> 12,
                                    owner->apl_bytes / 2 - 1);

            row[2 * x] = in[2 * (sx & ~1u) + 2 * (x & 1)];
            row[2 * x + 1] = in[2 * sx + 1];
        }
        address_space_write(&address_space_memory,
                            0x80000000ull + dst + y * pitch,
                            MEMTXATTRS_UNSPECIFIED, row, out);
    }
}

/*
 * Keep the luma of one still as it goes to the encoder.  Each frame starts with
 * its 24-pixel right edge, then comes left to right with overlapping strips.
 */
static void ccnr_still_collect(AifState *s, const uint8_t *pixels)
{
    const unsigned bytes = s->apl_bytes, width = bytes / 2;
    const unsigned x = (s->apl_bus - CCNR_IRAM) / 2;

    if (s->apl_rows != APL_ROWS || x + width > APL_STILL_WIDTH) {
        return;
    }
    if (bytes == 48) {
        s->still_prefix = 0;
        s->still_develop = s->ccnr_crop->ccnr_develop;
    } else if (x <= s->still_prefix) {
        s->still_prefix = MAX(s->still_prefix, x + width);
    }
    if (s->ccnr_atlas_colour) {
        /* Packed Cb Y Cr Y from aif_pack_ycbcr(), studio-range BT.601 with
         * per-pixel luma; the strips start on a pixel pair. */
        if (!s->still_luma || s->still_components != 3) {
            g_free(s->still_luma);
            s->still_luma = g_malloc0(APL_STILL_WIDTH * APL_ROWS * 3);
            s->still_components = 3;
        }
        for (unsigned y = 0; y < APL_ROWS; y++) {
            const uint8_t *in = pixels + y * bytes;
            uint8_t *out = s->still_luma + (y * APL_STILL_WIDTH + x) * 3;
            for (unsigned i = 0; i < width; i++) {
                const float l = 1.164383f * (in[2 * i + 1] - 16);
                const float cb = in[4 * (i / 2)] - 128;
                const float cr = in[4 * (i / 2) + 2] - 128;
                out[3 * i] = lrintf(CLAMP(l + 1.596027f * cr, 0.0f, 255.0f));
                out[3 * i + 1] = lrintf(CLAMP(l - 0.391762f * cb -
                                              0.812968f * cr, 0.0f, 255.0f));
                out[3 * i + 2] = lrintf(CLAMP(l + 2.017232f * cb,
                                              0.0f, 255.0f));
            }
        }
        return;
    }
    if (!s->still_luma || s->still_components != 1) {
        g_free(s->still_luma);
        s->still_luma = g_malloc0(APL_STILL_WIDTH * APL_ROWS);
        s->still_components = 1;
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
        .height = APL_ROWS, .components = s->still_components,
    };
    return true;
}

/* End a group that this strip completed, before its own timer does. */
static void ccnr_retire(AifState *s)
{
    timer_del(s->done);
    s->ccnr_wait = 0;
    aif_complete(s);
}

static void ccnr_strip_run(void *opaque)
{
    AifState *owner = opaque, *reader[2];

    if (!ccnr_strip_ready(owner, reader)) {
        return;
    }

    const unsigned bytes = owner->apl_bytes;
    g_autofree uint8_t *pixels = g_malloc(owner->apl_rows * bytes);
    for (unsigned y = 0; y < owner->apl_rows; y++) {
        address_space_read(&address_space_memory, 0x80000000ull +
                           owner->apl_bus + y * CCNR_IRAM_PITCH,
                           MEMTXATTRS_UNSPECIFIED, pixels + y * bytes, bytes);
    }
    qemu_log_mask(LOG_GUEST_ERROR, "cxd90014-aif: CCNR strip x %u, %u bytes x "
                  "%u rows to 0x%08" PRIx64 " 0x%08" PRIx64 "\n", owner->apl_x,
                  bytes, owner->apl_rows, reader[0] ? reader[0]->base : 0,
                  reader[1] ? reader[1]->base : 0);
    for (int i = 0; i < 2; i++) {
        if (reader[i] == owner) {
            ccnr_still_collect(owner, pixels);
        } else if (reader[i]) {
            ccnr_resize_strip(reader[i], owner, pixels);
            ccnr_retire(reader[i]);
        }
    }
    ccnr_retire(owner->ccnr_source);
    if (reader[0] == owner || reader[1] == owner) {
        ccnr_retire(owner);
    }
    owner->apl_pending = false;
    owner->apl_status |= APL_IRQ_DONE;
    apl_irq_update(owner);
}

/*
 * Called when a part of the strip was armed.  The groups and the APL are armed
 * one by one, so the strip starts a moment after the last of them.  It has to
 * end well before the next strip is set up: the firmware programs the last,
 * wider strip only while the VFX channels are idle.
 */
static void ccnr_strip_kick(AifState *owner)
{
    AifState *reader[2];

    if (ccnr_strip_ready(owner, reader)) {
        timer_mod(owner->strip_timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  APL_STRIP_US * SCALE_US);
    }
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
    if (s->movie_panel) {
        cxd_vph_set_movie_preview_rows(s->movie_panel, to, 0);
    }
}

void cxd_aif_set_movie_panel(DeviceState *dev, DeviceState *vph)
{
    CXD_AIF(dev)->movie_panel = vph;
}

/*
 * Downscale the current progressive Movie scene (movie_yc, packed YC 4:2:2
 * Cb Y Cr Y, row stride 2 * geometry width) to w x h planar YUV 4:2:0.  The
 * stock VGA movie reduces the 1440 x 1080 recorded frame to 640 x 480 on
 * resize unit 0xF30A1000, whose output goes over the IIB and is not modelled
 * (docs/RE/movie/0010 section 3, 0011); this reuses the scene the Movie
 * preview already reconstructed to stand in for that transfer.  @out needs
 * w*h + 2*(w/2)*(h/2) bytes.  Returns false when no progressive Movie scene
 * is ready.
 */
bool cxd_aif_movie_scene_planar(DeviceState *dev, unsigned w, unsigned h,
                                uint8_t *out)
{
    AifState *s = dev ? CXD_AIF(dev) : NULL;
    const AifMovieGeometry *geo = s ? s->movie_scene_geometry : NULL;

    /*
     * Any complete frame in the current geometry will do: the SA0 request
     * can land while the next frame's strips are being written
     * (movie_source_ready false), which must not fail the recording.
     */
    if (!s || !s->movie_yc || !geo || geo != s->movie_geometry || geo->fields ||
        !w || !h || (w & 1) || (h & 1)) {
        return false;
    }

    unsigned sw = geo->width, sh = geo->rows, stride = 2 * sw;
    uint8_t *yp = out, *up = out + (size_t)w * h;
    uint8_t *vp = up + (size_t)(w / 2) * (h / 2);

    for (unsigned oy = 0; oy < h; oy++) {
        unsigned sy = MIN(oy * sh / h, sh - 1);
        const uint8_t *src = s->movie_yc + (size_t)sy * stride;

        for (unsigned ox = 0; ox < w; ox++) {
            unsigned sx = MIN(ox * sw / w, sw - 1);

            yp[(size_t)oy * w + ox] = src[2 * sx + 1];
        }
    }
    for (unsigned cy = 0; cy < h / 2; cy++) {
        unsigned sy = MIN(2 * cy * sh / h, sh - 1);
        const uint8_t *src = s->movie_yc + (size_t)sy * stride;

        for (unsigned cx = 0; cx < w / 2; cx++) {
            unsigned sx = MIN(2 * cx * sw / w, sw - 2) & ~1u;

            up[(size_t)cy * (w / 2) + cx] = src[2 * sx];
            vp[(size_t)cy * (w / 2) + cx] = src[2 * sx + 2];
        }
    }
    return true;
}

/*
 * Downscale the current progressive Movie scene to w x h interleaved YCbCr
 * 4:4:4 (one byte each, in Y Cb Cr order), the format the JPEG thumbnail
 * encoder reads.  Stands in for the unmodelled IIB resize that fills the VGA
 * movie THM picture (docs/RE/movie/0009, 0011).  @out needs w*h*3 bytes.
 * Returns false when no progressive Movie scene is ready.
 */
bool cxd_aif_movie_scene_ycc(DeviceState *dev, unsigned w, unsigned h,
                             uint8_t *out)
{
    AifState *s = dev ? CXD_AIF(dev) : NULL;
    const AifMovieGeometry *geo = s ? s->movie_scene_geometry : NULL;

    /*
     * Any complete frame in the current geometry will do: the SA0 request
     * can land while the next frame's strips are being written
     * (movie_source_ready false), which must not fail the recording.
     */
    if (!s || !s->movie_yc || !geo || geo != s->movie_geometry || geo->fields ||
        !w || !h) {
        return false;
    }

    unsigned sw = geo->width, sh = geo->rows, stride = 2 * sw;

    for (unsigned oy = 0; oy < h; oy++) {
        unsigned sy = MIN(oy * sh / h, sh - 1);
        const uint8_t *src = s->movie_yc + (size_t)sy * stride;

        for (unsigned ox = 0; ox < w; ox++) {
            unsigned sx = MIN(ox * sw / w, sw - 1);
            unsigned pair = (sx & ~1u) * 2;
            uint8_t *p = out + ((size_t)oy * w + ox) * 3;

            p[0] = src[2 * sx + 1];
            p[1] = src[pair];
            p[2] = src[pair + 2];
        }
    }
    return true;
}

/* The movie APL is armed before SPICA ends. Publish only after the
 * matching selector-1 read and selector-2 write have both completed.
 * The RC buffer stays valid for another SPICA pass until RC starts
 * replacing the frame. */
static void aif_movie_apl_complete(AifState *s)
{
    AifState *rc = s->movie_rc;
    const AifMovieGeometry *geometry = s->movie_geometry;

    if (!s->movie_destination) {
        return;
    }
    if (!geometry || !rc || !rc->movie_source_ready ||
        geometry != rc->movie_geometry || R(CH(0)) != 0x10803 ||
        R(CH(1)) != 0x20803 || R(CH(0) + 0x20) != 0x60000000 ||
        R(CH(1) + 0x20) != 0x60000000 ||
        R(CH(0) + 0x24) != 2 * geometry->width * geometry->rows ||
        R(CH(1) + 0x24) != 2 * geometry->width * geometry->rows) {
        s->movie_destination = 0;
        return;
    }
    if (!s->movie_packed) {
        s->movie_packed = g_malloc0(MOVIE_MAX_WIDTH * MOVIE_FRAME_ROWS);
    }

    unsigned rows = s->movie_output_rows;
    unsigned bytes = geometry->pitch * rows;
    unsigned parity = s->movie_parity;
    uint8_t *packed = s->movie_packed + parity * bytes;

    if (!(s->movie_output_cached & (1u << parity))) {
        for (unsigned y = 0; y < rows; y++) {
            unsigned row = geometry->fields ? 2 * y + parity :
                           y * geometry->rows / rows;
            const uint8_t *in = rc->movie_yc + row * 2 * geometry->width;
            uint8_t *out = packed + y * geometry->pitch;

            for (unsigned x = 0; x < geometry->width; x += CXD_YCC_BLOCK) {
                cxd_ycc_pack(in + 2 * x, out + x);
            }
            memset(out + geometry->width, 0, geometry->pitch - geometry->width);
        }
        if (rc->movie_source_cached) {
            s->movie_output_cached |= 1u << parity;
        }
    }
    cpu_physical_memory_write(0x80000000ull + s->movie_destination,
                              packed, bytes);
    if (s->movie_panel) {
        cxd_vph_set_movie_preview_rows(s->movie_panel,
                                      0x80000000u + s->movie_destination,
                                      rows < geometry->rows ? rows : 0);
    }
    trace_cxd_aif_inject(s->base, 1, s->movie_destination, geometry->pitch,
                         rows);
    s->movie_destination = 0;
}

static void aif_complete(AifState *s)
{
    if (!s->busy) {
        return;
    }
    bool spica_pair = s->busy == 7 &&
        (s->base == 0xF3811000 || s->base == 0xF3911000);
    trace_cxd_aif_done(s->base, s->busy);
    if (spica_pair) {
        aif_movie_apl_complete(s);
    }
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
    if (s->busy & (1u << AIF_RAW_CH)) {
        s->raw_active_tv = 0;
    }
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
    } else if (s->lv_mode != LV_NONE && s->lv_ch == 3 && (s->busy & 2)) {
        /* Clear Image Zoom: the RC pass goes out through ch25 alone */
        aif_lv_inject(s, 1);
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

/* Half of the copy in aif_ccnr_rc_crop(). */
static bool ccnr_rc_half_pair(AifState *s)
{
    if (!s->ccnr_rc_crop || s->base != 0xf3891000 ||
        (s->busy != 4 && s->busy != 8)) {
        return false;
    }
    const bool source = s->busy == 4;
    const unsigned ch = CH(source ? 2 : 3);
    const uint32_t bus = R(ch + 0x20), bytes = R(ch + 0x24);

    return bytes && bytes <= APL_MAX_BYTES && R(ch + 0x2c) >= 1079 &&
        (source ? R(ch) == 0x2001 && bus < 0x20000000 :
         R(ch) == 1 && bus - CCNR_IRAM < CCNR_IRAM_ROW &&
         bytes + R(ch + 0x28) == CCNR_IRAM_PITCH);
}

static void aif_timer(void *opaque)
{
    AifState *s = opaque;

    /* A part of an APL strip ends with the strip; a lone half of an RC copy
     * waits for the other half.  The limit only keeps a wrong guess alive. */
    if (ccnr_vfx_armed(s) || ccnr_spica_armed(s) || ccnr_resize_armed(s) ||
        ccnr_rc_half_pair(s)) {
        if (s->ccnr_wait < 50) {
            s->ccnr_wait++;
            timer_mod(s->done, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      (int64_t)s->delay_us * SCALE_US);
            return;
        }
        qemu_log_mask(LOG_GUEST_ERROR, "cxd90014-aif: 0x%08" PRIx64 " channels "
                      "0x%x: still strip never came (input 0x%08x, %u bytes)\n",
                      s->base, s->busy, R(CH(0)), R(CH(0) + 0x24));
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
            if (s->develop_latch && (k == 0 || k == 4)) {
                /*
                 * Copy each channel's descriptor at its own start.  The
                 * RAW read (ch0) can retire on the frame end before the
                 * IIB channel (ch4) is started, so the two channels need
                 * not be busy at the same time.  A new RAW read starts a
                 * new develop strip.
                 */
                if (k == 0) {
                    s->develop_latched = false;
                    s->develop_seen = 0;
                    const unsigned at[5] = {
                        CH(0), CH(0) + 0x20, CH(0) + 0x24, CH(0) + 0x28,
                        CH(0) + 0x2c,
                    };
                    for (int i = 0; i < ARRAY_SIZE(at); i++) {
                        s->develop[i] = R(at[i]);
                    }
                } else {
                    const unsigned at[4] = {
                        CH(4), CH(4) + 0x20, CH(4) + 0x24, CH(4) + 0x2c,
                    };
                    for (int i = 0; i < ARRAY_SIZE(at); i++) {
                        s->develop[5 + i] = R(at[i]);
                    }
                }
                s->develop_seen |= 1u << k;
                if (s->develop_seen == 0x11) {
                    s->develop_latched = true;
                }
            }
            if (k == AIF_RAW_CH && s->raw_exposure_reference &&
                aif_raw_still_layout(s)) {
                s->raw_active_tv = s->raw_pending_tv;
                s->raw_pending_tv = 0;
                qemu_log_mask(LOG_GUEST_ERROR,
                              "cxd90014-aif: synthetic RAW start 0x%08x"
                              " Tv 0x%04x reference 0x%04x\n",
                              R(off + 0x20), s->raw_active_tv,
                              s->raw_exposure_reference);
            }
            if (k == AIF_RAW_CH && (s->raw_pending_flash ||
                                    s->raw_active_flash) &&
                aif_raw_still_layout(s)) {
                s->raw_active_flash = s->raw_pending_flash;
                s->raw_pending_flash = 0;
            }
            /* Capture matching RC and CamCore descriptors while both are
             * armed. CamCore can retire before the RC completion timer. */
            aif_ccnr_gray_atlas(s);
            if (!s->frame_sync) {
                timer_mod(s->done, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                          (int64_t)s->delay_us * SCALE_US);
            }
            if (s->ccnr_owner) {
                ccnr_strip_kick(s->ccnr_owner);
            }
        } else if (!(v & 1) && was) {
            /* stopped by the driver (43896614) */
            s->busy &= ~(1u << k);
            R(off + 4) &= ~0x80000000u;
            if (k == AIF_RAW_CH) {
                s->raw_active_tv = 0;
                s->raw_active_flash = 0;
            }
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

    s->movie_strip_at = UINT_MAX;
    s->strip_frame_seen = false;
    s->movie_source_ready = false;
    s->movie_source_cached = false;
    s->movie_output_cached = 0;
    s->movie_output_rows = 0;
    s->movie_geometry = NULL;
    s->movie_scene_geometry = NULL;
    s->movie_destination = 0;
    memset(s->r, 0, sizeof(s->r));
    memset(s->review_buffers, 0, sizeof(s->review_buffers));
    s->busy = 0;
    s->raw_pending_tv = 0;
    s->raw_active_tv = 0;
    s->rot_wait = 0;
    s->ccnr_wait = s->apl_start = s->apl_status = s->apl_mask = 0;
    s->apl_pending = false;
    s->iram_lo = s->iram_hi = 0;
    s->atlas_next = s->still_prefix = 0;
    s->develop_latched = false;
    s->develop_seen = 0;
    timer_del(s->strip_timer);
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
    if (s->ccnr_camcore) {
        s->ccnr_camcore->develop_latch = true;
    }
    if (s->ccnr_receiver) {
        s->ccnr_owner = s->ccnr_receiver;
    } else if (s->base == 0xf3811000 && s->ccnr_crop) {
        /* Arming any part may be the last step before the strip can run. */
        s->ccnr_owner = s->ccnr_crop->ccnr_owner = s;
        s->ccnr_thumb->ccnr_owner = s->ccnr_thumb_alt->ccnr_owner = s;
    }

    if (s->nch < 1 || s->nch > AIF_MAXCH) {
        error_setg(errp, "cxd90014-aif: nch must be 1..%d", AIF_MAXCH);
        return;
    }
    if (s->demosaic && *s->demosaic) {
        if (!strcmp(s->demosaic, "malvar")) {
            s->demosaic_malvar = true;
        } else if (strcmp(s->demosaic, "bilinear")) {
            error_setg(errp, "cxd90014-aif: demosaic must be 'bilinear' "
                       "(default) or 'malvar' (got '%s')", s->demosaic);
            return;
        }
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
    if (s->base == 0xf3881000) {
        /* region 2: RC memory strip bank, mapped at 0xF388B000 */
        memory_region_init_io(&s->strip_mr, OBJECT(dev), &aif_strip_ops, s,
                              "rc-strip-bank", sizeof(s->strip));
        sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->strip_mr);
    }
    for (int k = 0; k < AIF_MAXCH; k++) {
        sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq[k]);
    }
    if (s->base == 0xf3811000) {
        memory_region_init_io(&s->apl_start_mr, OBJECT(dev), &apl_start_ops,
                              s, "f385-apl-diagnostic-start", 4);
        memory_region_init_io(&s->apl_irq_mr, OBJECT(dev), &apl_irq_ops,
                              s, "f385-apl-diagnostic-irq", 8);
        memory_region_set_enabled(&s->apl_start_mr,
                                  s->ccnr_iib_identity || s->movie_rc);
        memory_region_set_enabled(&s->apl_irq_mr,
                                  s->ccnr_iib_identity || s->movie_rc);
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
    s->strip_timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, ccnr_strip_run, s);
}

static void aif_finalize(Object *obj)
{
    AifState *s = CXD_AIF(obj);

    g_free(s->movie_yc);
    g_free(s->movie_packed);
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
    DEFINE_PROP_LINK("movie-rc", AifState, movie_rc, TYPE_CXD_AIF, AifState *),
    DEFINE_PROP_BOOL("ccnr-iib-identity", AifState, ccnr_iib_identity, false),
    DEFINE_PROP_LINK("ccnr-receiver", AifState, ccnr_receiver,
                     TYPE_CXD_AIF, AifState *),
    DEFINE_PROP_LINK("ccnr-thumb", AifState, ccnr_thumb,
                     TYPE_CXD_AIF, AifState *),
    DEFINE_PROP_LINK("ccnr-thumb-alt", AifState, ccnr_thumb_alt,
                     TYPE_CXD_AIF, AifState *),
    DEFINE_PROP_LINK("ccnr-crop", AifState, ccnr_crop,
                     TYPE_CXD_AIF, AifState *),
    DEFINE_PROP_LINK("ccnr-camcore", AifState, ccnr_camcore,
                     TYPE_CXD_AIF, AifState *),
    DEFINE_PROP_BOOL("ccnr-atlas-gray", AifState, ccnr_atlas_gray, false),
    /* with ccnr-atlas-gray: develop colour from an RGB raw-source (PPM) */
    DEFINE_PROP_BOOL("ccnr-atlas-colour", AifState, ccnr_atlas_colour, false),
    /* with ccnr-atlas-colour: apply the programmed tone curve */
    DEFINE_PROP_BOOL("ccnr-atlas-tone", AifState, ccnr_atlas_tone, false),
    /* with ccnr-atlas-colour: "bilinear" (default) or "malvar" */
    DEFINE_PROP_STRING("demosaic", AifState, demosaic),
    DEFINE_PROP_BOOL("ccnr-rc-crop", AifState, ccnr_rc_crop, false),
    DEFINE_PROP_STRING("raw-source", AifState, raw_source),
    DEFINE_PROP_UINT16("raw-exposure-reference", AifState,
                       raw_exposure_reference, 0),
    /* fixture black in the ARW2 packed domain; 0 keeps the legacy 128, 256 is
     * camera-calibrated so true black lands on BlackLevel 512 (RE_RAW_DEVELOP) */
    DEFINE_PROP_UINT16("raw-black-reference", AifState,
                       raw_black_reference, 0),
    DEFINE_PROP_BOOL("movie-layer", AifState, movie_layer, false), /* board */
    DEFINE_PROP_BOOL("yc-codec", AifState, yc_codec, false), /* board */
    DEFINE_PROP_INT32("lv-ch", AifState, lv_ch, -1),  /* set by the board */
    DEFINE_PROP_UINT64("rot-unit", AifState, rot_unit, 0), /* board */
    /* RC group only: move the memory strips of 0xF388B000 (see header) */
    DEFINE_PROP_BOOL("rc-strips", AifState, rc_strips, true),
    DEFINE_PROP_BOOL("rc-hscale", AifState, rc_hscale, true),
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
    .instance_finalize = aif_finalize,
    .class_init = aif_class_init,
};

static void aif_register(void)
{
    type_register_static(&aif_info);
}
type_init(aif_register)
