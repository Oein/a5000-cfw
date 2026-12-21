/*
 * CXD90014 video output: VPH display controller + SYSV frame timer (a5000).
 *
 *   VPH  PA 0xF3440000..0xF3446FFF  (docs/RE/emulator/RE_DISPLAY_SCANOUT.md)
 *        0x028 = 0x111 clock enable (we start vsync once it is non-zero)
 *        0x144 bit0 panel YUV layer on, bit1 OSD [?]; 0x404 bit0 OSD 4 B/px
 *        AIF DMA ch51..58 @ 0xF3441200 + 0x80*k: +0x00 bit0 start/busy
 *        (cleared by hardware at end of frame), +0x04 bit31 running,
 *        +0x20 start address, +0x24 bytes per line, +0x2C lines-1,
 *        +0x48 signed pitch.  ch51 = panel YUV (live view), ch53 = panel OSD.
 *        IRQ 101 / 102 = output vsync (both pulsed; which one is the panel is
 *        unknown), IRQ 79 = status at +0xA0 (not raised).
 *   SYSV PA 0xF3402000 (docs/RE/emulator/RE_AVCAM_IRQ_BOOT.md): +0x98 V counter,
 *        +0x28 bit0 V phase, +0x3C period (av-cam writes 64800); IRQ 98
 *        every V (33367 us, master clock, drives the evsel engine frame).
 *
 * Every 1/60 s: SYSV counter++ and IRQ 98 pulse; if VPH is clocked, IRQ
 * 101/102 pulses, AIF ch51..58 start bits cleared, and the panel is composed
 * (live-view luma plane under the OSD) into QEMU graphic console 0.
 * OSD at 16 bpp = RGBA4444 (A low nibble); ch51 = 8-bit luma plane.
 *
 * HDMI = the VPH line output (docs/RE/emulator/RE_HDMI.md §2): while the HDMI TX model
 * reports TMDS active (GPIO in "hdmi-tmds"), the line layers ch52 (YUV,
 * enable +0x184 bit0) and ch54 (OSD, 4 B/px when +0x414 bit0) are composed
 * into QEMU graphic console 1, sized from +0x454 ([11:0] width, [27:16]
 * lines per field; doubled for the interlaced formats of +0x410 [18:16]).
 * Without a signal console 1 shows a dark "no signal" surface.
 *
 * yc-codec=on (board: -M yc-codec=on): a 1 B/px YUV layer holds 2:1
 * compressed YC 4:2:2 (hw/misc/cxd90014_ycc.h).  Codec units: panel
 * 0xF3442000, line 0xF3443000; the layer is expanded while the unit is not
 * bypassed (+0x24 = 0) and is set up for the channel's row (+0x28).
 * Without the option the bytes are shown as grey luma, as before.
 *
 * Frame boxes (0x5600 panel, 0x6600 line [?]): the engine's face frames.
 *   +0x00       line widths, four fields: 0x00220033 on the panel
 *   +0x04       enable mask, bit n = box n (12 boxes)
 *   +0x08 + 8n  [30:28] palette entry, [26:16] y, [10:0] height
 *   +0x0C + 8n  [26:16] x, [10:0] width
 *   +0x68 + 4i  palette, 8 entries: [23:16] Y, [15:8] Cb, [7:0] Cr, both signed
 * Read back for known faces (docs/RE/emulator/RE_DISPLAY_SCANOUT.md).  That the
 * boxes cover the OSD, and that the line runs inside the box, are assumptions.
 *
 * Test images go through guest memory: -global cxd90014-aif.lv-source=...
 * fills the buffer at the resize output (hw/dma/cxd90014_aif.c).
 */

#include "qemu/osdep.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/misc/cxd90014_ycc.h"
#include "hw/qdev-properties.h"
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "ui/console.h"
#include "system/address-spaces.h"
#include "qom/object.h"
#include "hw/dma/cxd90014_aif.h"
#include "hw/display/cxd90014_vph.h"

#define TYPE_CXD_VPH "cxd90014-vph"
OBJECT_DECLARE_SIMPLE_TYPE(VphState, CXD_VPH)

#define VPH_SIZE  0x7000
#define AIF(k)    (0x1200 + 0x80 * (k))     /* k = 0 (ch51) .. 7 (ch58) */

struct VphState {
    SysBusDevice parent_obj;
    MemoryRegion vph_mr, sysv_mr;
    uint32_t vph[VPH_SIZE / 4];
    uint32_t sysv[0x1000 / 4];
    uint32_t frame;
    int64_t frame_started_ns;
    QEMUTimer *tick, *lower, *vtick, *vlower;
    qemu_irq irq_sysv, irq_v101, irq_v102;
    qemu_irq irq_syshs;
    qemu_irq vd_out;                /* -> evsel engine frame (source 29) */
    QemuConsole *con;
    DeviceState *review_aif;
    struct {
        uint32_t base;
        unsigned rows;
    } movie_preview[8];
    uint32_t w, h;
    QemuConsole *hdmi_con;          /* line output (HDMI) */
    bool hdmi_tmds;
    bool syshs_frame_pulse;
    bool sysv_subcount;
    bool v60;                       /* V = 16.68 ms instead of 33.37 ms */
    bool zebra_preview;
    bool yc_codec;
    bool field_bit;                 /* +0x28 bit1 toggles with every V */
};

#define R(o) (s->vph[(o) / 4])

/*
 * SYSV is the master V clock of the camera engine: one V per engine frame
 * (33367 us, av-cam constant 0x8257).  Per V, in this order: counter +0x98
 * increments (so +0x28 bit0, its parity, toggles), IRQ 98 pulses, then the
 * engine frame event (evsel source 29) fires.  av-cam's 2V mode checks the
 * phase bit against its own V counter every frame (VD_Pre 4376D904) and
 * VDF hands a YC pin to VPH only while +0x98 equals the pin's frame
 * (4367EC50); a 60 Hz SYSV drifted against the engine frame and both
 * failed every frame (docs/RE/emulator/RE_LIVEVIEW_PIPELINE.md §5).  The panel vsync
 * (IRQ 101/102) keeps its own 60 Hz timer [?].
 */
#define V_TICKS 33367

/* one tick is 0.5 us on the camera; see cxd90014_evsel.c, +0xE0 */
static int64_t sysv_v_ns(VphState *s)
{
    return V_TICKS * (s->v60 ? 500LL : 1000LL);
}

static void vph_vlower(void *opaque)
{
    VphState *s = opaque;
    qemu_set_irq(s->irq_sysv, 0);
    qemu_set_irq(s->irq_syshs, 0);
    qemu_set_irq(s->vd_out, 0);
}

static void vph_vtick(void *opaque)
{
    VphState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    s->frame++;
    s->frame_started_ns = now;
    qemu_set_irq(s->irq_sysv, 1);
    qemu_set_irq(s->vd_out, 1);
    if (s->syshs_frame_pulse && (s->sysv[0x4c / 4] & 1)) {
        /* Diagnostic cadence. The HS compare phase is still unknown. */
        qemu_set_irq(s->irq_syshs, 1);
    }
    timer_mod(s->vlower, now + 200 * SCALE_US);
    timer_mod(s->vtick, now + sysv_v_ns(s));
}

static void vph_lower(void *opaque)
{
    VphState *s = opaque;
    qemu_set_irq(s->irq_v101, 0);
    qemu_set_irq(s->irq_v102, 0);
}

static void vph_tick(void *opaque)
{
    VphState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    /* output vsync runs whether or not VPH is configured yet: the VDF task
     * waits for IRQ 101/102 before it programs anything */
    for (int k = 0; k < 8; k++) {
        R(AIF(k)) &= ~1u;
    }
    qemu_set_irq(s->irq_v101, 1);
    qemu_set_irq(s->irq_v102, 1);
    timer_mod(s->lower, now + 200 * SCALE_US);  /* no ack register: pulse */
    timer_mod(s->tick, now + NANOSECONDS_PER_SECOND / 60);
}

static unsigned vph_movie_slot(uint32_t base)
{
    /* Native Movie buffers are in 2 MiB slots. */
    return (base >> 21) & 7;
}

void cxd_vph_set_movie_preview_rows(DeviceState *dev, uint32_t base, unsigned rows)
{
    VphState *s = CXD_VPH(dev);
    unsigned slot = vph_movie_slot(base);

    s->movie_preview[slot].base = base;
    s->movie_preview[slot].rows = rows;
}

/*
 * Compose one output: YUV layer from AIF channel ky (when yuv_on), OSD from
 * channel ko at bpp bytes per pixel.  The panel OSD is drawn 1:1; the line
 * OSD is scaled to the line size (osd_scale) [? the line resizer at +0x6500
 * is not decoded, nearest-neighbour full-frame here].
 */
static void vph_compose(VphState *s, uint32_t *dst, uint32_t W, uint32_t H,
                        bool yuv_on, int ky, int ko, unsigned bpp,
                        bool osd_scale)
{
    memset(dst, 0, (size_t)W * H * 4);

    /* YUV layer (ch51 panel / ch52 line) */
    if (yuv_on) {
        /*
         * ch51 as programmed for live view: one 8-bit luma plane, +0x24
         * bytes per line, +0x28 bytes skipped after each line, +0x2C
         * lines - 1 (1024 x 516, pitch 0x480); no C plane in the layer
         * descriptor (438F6CF4), shown as grey.  The YUV-layer scaler at
         * +0x300 maps it to the panel size; here nearest-neighbour
         * (docs/RE/emulator/RE_LIVEVIEW_IMAGE.md).  hypothesis: full-range luma.
         */
        uint32_t base = R(AIF(ky) + 0x20), lb = R(AIF(ky) + 0x24);
        uint32_t pitch = lb + R(AIF(ky) + 0x28);
        uint32_t lines = R(AIF(ky) + 0x2C) + 1;
        /*
         * Playback: the layer is 2 bytes per pixel.  +0x420 = input
         * height << 16 | width (live view 516 x 1024 with 1024 B per line,
         * playback 1080 x 1920 with 3840 B per line; +0x144 bits 31:24
         * read 1 resp. 2 then [V: run]).  Two bytes per pixel = YC 4:2:2,
         * Cb Y Cr Y (layer descriptor +32 fmt 0, RE_DISPLAY_SCANOUT.md 3),
         * converted with full-range BT.601 [H: range and matrix].
         */
        uint32_t yw = ky == 0 ? (R(0x420) & 0xfff) : 0;
        bool yc = yw && lb >= 2 * yw;
        /*
         * The panel width includes the trailing pad from the formatter.
         * In portrait playback the DMA reads 1472 pixels, while SA fills
         * only the 1440 active pixels. Exclude the programmed pad from
         * scaling and keep the DMA row length and pitch.
         */
        if (ky == 0 && yc) {
            uint32_t trailing_pad = (R(0x424) >> 16) & 0xff;
            if (trailing_pad < yw) {
                yw -= trailing_pad;
            }
        }
        uint32_t line_half = R(0x450) & 0xfff;
        uint32_t aux_base = R(0x15a0);
        uint32_t aux_bytes = R(0x15a4);
        uint32_t aux_pitch = aux_bytes + R(0x15a8);
        uint32_t aux_lines = R(0x15ac) + 1;
        uint32_t overlap_start = aux_base - base;
        bool split_line = ky == 1 && H == 2160 && line_half && !(line_half & 1) &&
                          overlap_start <= line_half &&
                          line_half <= lb && 2 * line_half <= pitch &&
                          2 * line_half - overlap_start <= aux_bytes &&
                          aux_pitch == pitch && aux_lines == lines;
        if (split_line || (ky == 1 && line_half && !(line_half & 1) &&
                           lb == 2 * line_half)) {
            /*
             * The line input width is at +0x450. The ordinary packed
             * playback row fits in channel 52. UHD uses byte spans
             * from two DMA channels.
             */
            yw = line_half;
            yc = true;
        }
        uint32_t row_bytes = split_line ? 2 * line_half : lb;

        /* Compressed layer: one stored byte per pixel (cxd90014_ycc.h). */
        uint32_t unit = ky == 0 ? 0x2000 : 0x3000;
        bool packed = s->yc_codec && !yc && !(lb % CXD_YCC_BLOCK) &&
                      !(R(unit + CXD_YCC_BYPASS) & 1) &&
                      R(unit + CXD_YCC_BYTES) == lb;
        if (packed) {
            uint32_t pad = ky == 0 ? (R(0x424) >> 16) & 0xff : 0;

            yw = pad < lb ? lb - pad : lb;
            yc = true;
        }

        /* The configured panel height can exceed the APL preview surface. */
        if (ky == 0 && packed) {
            unsigned slot = vph_movie_slot(base);

            if (s->movie_preview[slot].base == base &&
                s->movie_preview[slot].rows) {
                lines = MIN(lines, s->movie_preview[slot].rows);
            }
        }

        /* Stock LCD IRE window. The stripe geometry is a test pattern. */
        uint32_t zebra_ctrl = R(0x5120);
        bool zebra = s->zebra_preview && ky == 0 && (!yc || packed) &&
                     (R(0x144) >> 24) == 1 && (zebra_ctrl & BIT(20));
        uint8_t zebra_min = zebra_ctrl;
        uint8_t zebra_max = zebra_ctrl >> 8;

        if (base && lb && lb <= 8192 && lines < 4096) {
            g_autofree uint8_t *row = g_malloc(MAX(2 * lb, row_bytes));
            g_autofree uint8_t *code = packed ? g_malloc(lb) : NULL;
            for (uint32_t y = 0; y < H; y++) {
                uint32_t sy = (uint64_t)y * lines / H;
                address_space_read(&address_space_memory,
                                   base + (uint64_t)sy * pitch,
                                   MEMTXATTRS_UNSPECIFIED,
                                   packed ? code : row, lb);
                if (packed) {
                    for (uint32_t x = 0; x < lb; x += CXD_YCC_BLOCK) {
                        cxd_ycc_unpack(code + x, row + 2 * x);
                    }
                }
                if (split_line) {
                    address_space_read(&address_space_memory,
                                       aux_base + (uint64_t)sy * aux_pitch +
                                       line_half - overlap_start,
                                       MEMTXATTRS_UNSPECIFIED, row + line_half,
                                       line_half);
                }
                for (uint32_t x = 0; x < W; x++) {
                    if (yc) {
                        uint32_t px = (uint64_t)x * yw / W, p = px & ~1u;
                        int l = row[px * 2 + 1];
                        if (zebra && l >= zebra_min && l <= zebra_max &&
                            ((x + y) & 4)) {
                            l /= 4;
                        }
                        int cb = row[p * 2] - 128, cr = row[p * 2 + 2] - 128;
                        int r = l + (1402 * cr) / 1000;
                        int g = l - (344 * cb + 714 * cr) / 1000;
                        int b = l + (1772 * cb) / 1000;
                        r = r < 0 ? 0 : r > 255 ? 255 : r;
                        g = g < 0 ? 0 : g > 255 ? 255 : g;
                        b = b < 0 ? 0 : b > 255 ? 255 : b;
                        dst[y * W + x] = 0xff000000u | r << 16 | g << 8 | b;
                    } else {
                        uint8_t l = row[(uint64_t)x * lb / W];
                        if (zebra && l >= zebra_min && l <= zebra_max &&
                            ((x + y) & 4)) {
                            l /= 4;
                        }
                        dst[y * W + x] = 0xff000000u | l << 16 | l << 8 | l;
                    }
                }
            }
        }
    }
    /* OSD layer (ch53 panel / ch54 line) */
    uint32_t base = R(AIF(ko) + 0x20), lb = R(AIF(ko) + 0x24);
    uint32_t lines = R(AIF(ko) + 0x2C) + 1;
    int32_t pitch = (int16_t)R(AIF(ko) + 0x48);
    if (!pitch) {
        pitch = lb;
    }
    if (base && lb && lb <= 16384 && lines < 4096) {
        g_autofree uint8_t *row = g_malloc(lb);
        uint32_t ow = lb / bpp;
        uint32_t oh = osd_scale ? H : MIN(lines, H);
        uint32_t dw = osd_scale ? W : MIN(ow, W);
        int64_t last = -1;
        for (uint32_t y = 0; y < oh; y++) {
            uint32_t sy = osd_scale ? (uint64_t)y * lines / H : y;
            if (sy != last) {
                address_space_read(&address_space_memory,
                                   base + (int64_t)sy * pitch,
                                   MEMTXATTRS_UNSPECIFIED, row, lb);
                last = sy;
            }
            for (uint32_t dx = 0; dx < dw; dx++) {
                uint32_t x = osd_scale ? (uint64_t)dx * ow / W : dx;
                uint8_t r, g, b, a;
                if (bpp == 4) {
                    r = row[4 * x]; g = row[4 * x + 1]; b = row[4 * x + 2];
                    a = row[4 * x + 3];
                } else {
                    /* RGBA4444, A in the low nibble: the UI renders with
                     * P3D colour format 4 and PPF in/out format 4 into
                     * the panel buffers (docs/RE/emulator/RE_GPU_P3D_CMD.md) */
                    uint16_t v = row[2 * x] | row[2 * x + 1] << 8;
                    r = (v >> 12) * 17; g = ((v >> 8) & 15) * 17;
                    b = ((v >> 4) & 15) * 17; a = (v & 15) * 17;
                }
                uint32_t *d = &dst[y * W + dx];
                uint8_t dr = *d >> 16, dg = *d >> 8, db = *d;
                *d = 0xff000000u | ((r * a + dr * (255 - a)) / 255) << 16 |
                     ((g * a + dg * (255 - a)) / 255) << 8 |
                     ((b * a + db * (255 - a)) / 255);
            }
        }
    }
}

static void vph_boxes(VphState *s, uint32_t *dst, uint32_t W, uint32_t H,
                      hwaddr unit)
{
    uint32_t widths = R(unit), on = R(unit + 4);
    uint32_t vw = (widths >> 16) & 0xf, hw = widths & 0xf;

    for (int n = 0; n < 12; n++) {
        uint32_t ya = R(unit + 8 + 8 * n), xa = R(unit + 12 + 8 * n);
        uint32_t c = R(unit + 0x68 + 4 * ((ya >> 28) & 7));
        uint32_t x0 = (xa >> 16) & 0x7ff, w = xa & 0x7ff;
        uint32_t y0 = (ya >> 16) & 0x7ff, h = ya & 0x7ff;
        int l = (c >> 16) & 0xff, cb = (int8_t)(c >> 8), cr = (int8_t)c;
        int r = l + 1402 * cr / 1000, b = l + 1772 * cb / 1000;
        int g = l - (344 * cb + 714 * cr) / 1000;

        if (!(on & BIT(n))) {
            continue;
        }
        c = 0xff000000u | MIN(MAX(r, 0), 255) << 16 |
            MIN(MAX(g, 0), 255) << 8 | MIN(MAX(b, 0), 255);
        for (uint32_t y = y0; y < MIN(y0 + h, H); y++) {
            bool edge = y < y0 + hw || y + hw >= y0 + h;

            for (uint32_t x = x0; x < MIN(x0 + w, W); x++) {
                if (edge || x < x0 + vw || x + vw >= x0 + w) {
                    dst[y * W + x] = c;
                }
            }
        }
    }
}

static void vph_update(void *opaque)
{
    VphState *s = opaque;
    DisplaySurface *surf = qemu_console_surface(s->con);
    uint32_t W = s->w, H = s->h;
    if (!surf || surface_width(surf) != W || surface_height(surf) != H) {
        qemu_console_resize(s->con, W, H);
        surf = qemu_console_surface(s->con);
    }
    vph_compose(s, surface_data(surf), W, H, R(0x144) & 1, 0, 2,
                (R(0x404) & 1) ? 4 : 2, false);
    vph_boxes(s, surface_data(surf), W, H, 0x5600);
    dpy_gfx_update_full(s->con);
}

/* HDMI: line output, console 1 (docs/RE/emulator/RE_HDMI.md §2, §4.2) */
static void vph_hdmi_update(void *opaque)
{
    VphState *s = opaque;
    uint32_t W = R(0x454) & 0xfff, H = (R(0x454) >> 16) & 0xfff;
    unsigned fmt = (R(0x410) >> 16) & 7;
    bool sig = s->hdmi_tmds && W >= 64 && H >= 64;

    if (sig && (fmt == 0 || fmt == 2 || fmt == 3)) {
        H *= 2;                         /* interlaced: two fields */
    }
    if (!sig) {
        W = 640;
        H = 480;
    }
    DisplaySurface *surf = qemu_console_surface(s->hdmi_con);
    if (!surf || surface_width(surf) != W || surface_height(surf) != H) {
        qemu_console_resize(s->hdmi_con, W, H);
        surf = qemu_console_surface(s->hdmi_con);
    }
    uint32_t *dst = surface_data(surf);
    if (!sig) {
        /* no signal: dark blue with a grey frame, like a TV's idle screen */
        for (uint32_t y = 0; y < H; y++) {
            for (uint32_t x = 0; x < W; x++) {
                bool edge = x < 8 || y < 8 || x >= W - 8 || y >= H - 8;
                dst[y * W + x] = edge ? 0xff404040u : 0xff000020u;
            }
        }
    } else {
        vph_compose(s, dst, W, H, R(0x184) & 1, 1, 3,
                    (R(0x414) & 1) ? 4 : 2, true);
        vph_boxes(s, dst, W, H, 0x6600);
    }
    dpy_gfx_update_full(s->hdmi_con);
}

static void vph_hdmi_tmds(void *opaque, int n, int level)
{
    VphState *s = opaque;
    s->hdmi_tmds = level;
}

static void vph_invalidate(void *opaque)
{
}

static const GraphicHwOps vph_gfx_ops = {
    .invalidate = vph_invalidate,
    .gfx_update = vph_update,
};

static const GraphicHwOps vph_hdmi_ops = {
    .invalidate = vph_invalidate,
    .gfx_update = vph_hdmi_update,
};

static uint64_t vph_read(void *opaque, hwaddr off, unsigned size)
{
    VphState *s = opaque;
    if (off >= AIF(0) && off < AIF(8) && (off & 0x7f) == 0x04) {
        return R(off) & ~0x80000000u;          /* never "still running" */
    }
    if (off == 0x1004 || off == 0x2004 || off == 0x3004) {
        return 0;                              /* error status */
    }
    return R(off);
}

static void vph_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    VphState *s = opaque;
    uint32_t previous = R(off);

    R(off) = v;
    if (!s->review_aif) {
        return;
    }
    if (off == 0x144 && (previous & 1) && !(v & 1)) {
        cxd_aif_review_panel_stop(s->review_aif);
    }
    if (off == AIF(0) && v == 3 && (R(0x144) & 1) &&
        (R(0x144) >> 24) == 1 && R(AIF(0) + 0x24) == 1024 &&
        R(AIF(0) + 0x28) == 128 && !R(AIF(0) + 0x34) &&
        !R(AIF(0) + 0x3c) && !R(AIF(0) + 0x44)) {
        uint32_t rows = R(AIF(0) + 0x2c) + 1;

        /* 438965A0 asserts ch51 start after the descriptor writes. */
        if ((rows == 516 || rows == 576 || rows == 684) &&
            R(0x420) == ((rows << 16) | 1024)) {
            cxd_aif_review_panel_start(s->review_aif, R(AIF(0) + 0x20), rows);
        }
    }
}

void cxd_vph_set_review_aif(DeviceState *dev, DeviceState *rc)
{
    CXD_VPH(dev)->review_aif = rc;
}

static uint64_t sysv_read(void *opaque, hwaddr off, unsigned size)
{
    VphState *s = opaque;
    if (off == 0x94 && s->sysv_subcount) {
        /* AVC timing converts this count to microseconds at 180 kHz. */
        int64_t elapsed = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) -
                          s->frame_started_ns;
        return MIN(elapsed, sysv_v_ns(s)) * 180 / SCALE_MS;
    }
    if (off == 0x98) {
        return s->frame;
    }
    if (off == 0x28) {
        /*
         * bit0 = frame phase, follows the frame counter parity.  In its 2V
         * frame mode av-cam's VD_Pre (4376CFDC, phase read by 43AB5486)
         * only hands out module requests on frames with bit0 = 1; a
         * constant 0 stalled the mode sequencer at step 12 whenever the
         * first mode request came after the 2V switch
         * (docs/RE/emulator/RE_ENGINE_STABILITY.md §1).  hypothesis: polarity/phase
         * relative to the engine frame event.
         */
        uint32_t v = (s->sysv[off / 4] & ~1u) | (s->frame & 1);

        /*
         * bit1 = field.  The V service (43654D9C, IRQ 98) puts it into the V
         * message at 43D55E34+0x10 and the movie display aligns its start V to
         * it (439EA70C).  A begin request with the other field parity is
         * refused (435FCBD0, result 5 -> player error 0x1600F000, System
         * Error); with a constant bit fast forward failed in 8 of 9 runs.
         * Inferred: which frame parity is the first field; playback
         * works with either.
         */
        if (s->field_bit) {
            v = (v & ~2u) | (s->frame & 1 ? 0 : 2);
        }
        return v;
    }
    return s->sysv[off / 4];
}

static void sysv_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    VphState *s = opaque;
    s->sysv[off / 4] = v;
}

static const MemoryRegionOps vph_ops = {
    .read = vph_read, .write = vph_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};
static const MemoryRegionOps sysv_ops = {
    .read = sysv_read, .write = sysv_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void vph_reset(DeviceState *dev)
{
    VphState *s = CXD_VPH(dev);
    memset(s->vph, 0, sizeof(s->vph));
    memset(s->sysv, 0, sizeof(s->sysv));
    memset(s->movie_preview, 0, sizeof(s->movie_preview));
    s->frame = 0;
    s->frame_started_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    timer_mod(s->tick, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              NANOSECONDS_PER_SECOND / 60);
    timer_mod(s->vtick, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              sysv_v_ns(s));
}

static void vph_realize(DeviceState *dev, Error **errp)
{
    VphState *s = CXD_VPH(dev);
    s->w = 640;
    s->h = 480;
    s->con = graphic_console_init(dev, 0, &vph_gfx_ops, s);
    qemu_console_resize(s->con, s->w, s->h);
    s->hdmi_con = graphic_console_init(dev, 1, &vph_hdmi_ops, s);
    qemu_console_resize(s->hdmi_con, 640, 480);
}

static void vph_init(Object *obj)
{
    VphState *s = CXD_VPH(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);
    memory_region_init_io(&s->vph_mr, obj, &vph_ops, s, "vph", VPH_SIZE);
    memory_region_init_io(&s->sysv_mr, obj, &sysv_ops, s, "sysv", 0x1000);
    sysbus_init_mmio(sbd, &s->vph_mr);
    sysbus_init_mmio(sbd, &s->sysv_mr);
    sysbus_init_irq(sbd, &s->irq_sysv);
    sysbus_init_irq(sbd, &s->irq_v101);
    sysbus_init_irq(sbd, &s->irq_v102);
    s->tick = timer_new_ns(QEMU_CLOCK_VIRTUAL, vph_tick, s);
    s->lower = timer_new_ns(QEMU_CLOCK_VIRTUAL, vph_lower, s);
    s->vtick = timer_new_ns(QEMU_CLOCK_VIRTUAL, vph_vtick, s);
    s->vlower = timer_new_ns(QEMU_CLOCK_VIRTUAL, vph_vlower, s);
    qdev_init_gpio_out(DEVICE(obj), &s->vd_out, 1);
    qdev_init_gpio_out_named(DEVICE(obj), &s->irq_syshs, "sysv-hs", 1);
    qdev_init_gpio_in_named(DEVICE(obj), vph_hdmi_tmds, "hdmi-tmds", 1);
}

static const Property vph_properties[] = {
    DEFINE_PROP_BOOL("syshs-frame-pulse", VphState, syshs_frame_pulse, false),
    DEFINE_PROP_BOOL("sysv-subcount", VphState, sysv_subcount, false),
    DEFINE_PROP_BOOL("v60", VphState, v60, false),
    DEFINE_PROP_BOOL("x-zebra-preview", VphState, zebra_preview, false),
    DEFINE_PROP_BOOL("yc-codec", VphState, yc_codec, false),
    DEFINE_PROP_BOOL("field-bit", VphState, field_bit, false),
};

static void vph_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    dc->realize = vph_realize;
    device_class_set_legacy_reset(dc, vph_reset);
    device_class_set_props(dc, vph_properties);
}

static const TypeInfo vph_info = {
    .name = TYPE_CXD_VPH,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(VphState),
    .instance_init = vph_init,
    .class_init = vph_class_init,
};

static void vph_register(void)
{
    type_register_static(&vph_info);
}
type_init(vph_register)
