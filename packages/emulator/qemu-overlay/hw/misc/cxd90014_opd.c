/*
 * CXD90014 OPD block (a5000, fw 1.10).
 *
 * Spec: docs/RE/emulator/RE_RAW_DEVELOP.md §4 and §7.3.  Addresses below are av-cam.bin
 * VAs (load address 0x43541000, Thumb).
 *
 * PA 0xF3030000..0xF3031FFF.  Four interrupt units share one layout:
 *   unit 0  +0x100  IRQ 67  ISR 436AC9B4  handler 43ADF086 set_flg(29, st)
 *   unit 1  +0x140  IRQ 68  ISR 436AC9D0  handler 439836D4
 *   unit 2  +0x200  IRQ 69  ISR 436AC9EC  handler 43983750 (IDT sync pass)
 *   unit 3  +0x300  IRQ 70  ISR 436ACA08  handler 43983710
 * (av-cam IRQ records at 0x43E9510C; handlers installed by 43983668 after
 * IDT init 4397BB1C succeeds.)
 *   unit +0x04  status byte, write-1-to-clear (the ISRs write back what they
 *               read; 43A49198 writes 0xFF to all four at init)
 *   unit +0x08  source enable byte (0xFF armed, 0 idle; 43A49190)
 *   IRQ_k level = (status_k & enable_k) != 0.
 *   +0x00C      control.  A write with bit 1 going 0 -> 1 (436ADA9C, the
 *               "start" of the synchronous IDT pass 43973F50) completes
 *               after start-us by setting status bit 0 in every unit whose
 *               enable is non-zero, and clearing bit 1 again.
 *               hypothesis: which unit belongs to which job (only unit 2 /
 *               IRQ 69 is proven, for 43973F50), which status bit the
 *               hardware sets (the handlers do not test it), the self-clear
 *               of bit 1 and the delay.
 *   +0x000..+0x008, unit +0x00/+0x0C, 0xF3031000..0xF30317FF (OPD tables;
 *               436ADB7A clears 512 words at 0xF3031000) and +0x17C0..
 *               +0x17FC (FOPD output address 0x9EC00000 at +0x17C0,
 *               439739F0): read back as written.
 *   +0x1098     descriptor bus address (zone layout: column boundaries at
 *               +0x10, 12 bytes = 11 columns, row boundaries at +0x1C, 10
 *               bytes = 9 rows; firmware-built, double-buffered per frame).
 *   +0x109C     result block bus address (CPU address = bus | 0x80000000;
 *               the firmware keeps the same block in global 0x43E33058).
 *   +0x1084     pass mode: 0 in the live-view passes (439758B2), 0x1100 in
 *               the synchronous capture pass 43973F50.
 *
 * Result block (docs/RE/emulator/RE_EMULATOR_FIDELITY.md section 13; layout
 * inferred from the consumers 439AC010, 439ABE9C, 439AC0C8, 439AC034):
 *   +0x000  99 cells {u16 count, u16 pad, u32 sumA, u32 sumB} (copied whole
 *           into the capture record grid, 0x4A4 bytes; the RAW develop's
 *           marshaller 437904F8 divides sumA by count and asserts on 0)
 *   +0x4A8  0x90 bytes, +0x600 99 x u32: copied raw, meaning unknown (0)
 *   +0x538  99 x u16, +0x78C 99 x {u32, s32 a, u32 n, s32 b} (the firmware
 *           derives a*0x2000/n and b*0x2000/n per zone = colour ratios)
 *   +0xF48  u16 pass kind; 0x1000 = 99-zone result present (439AC010)
 * On a capture-mode completion (+0x1084 bit 12) the model writes a flat
 * mid-grey result: count = zone area from the descriptor, sumA = sumB =
 * count * 0x200, unity colour ratios.  hypothesis: real values come from
 * the sensor; the scale of count and of the sums is not known.  The
 * live-view passes are left without results unless live-metering is set.
 * Then a mode-0 pass closes the auto-exposure loop with the level
 *   scene luma / 118 * live-metering * iris * exposure sent to the sensor
 * (RE_EMULATOR_FIDELITY.md 20.12).  sumA is count * level, sumB is the level
 * itself in fixed units.  Center and Spot metering read eight window sums
 * instead (docs/RE/imaging/0015): the descriptor at +0x108C holds the windows
 * at +0x8A as u16 {x0, y0, x1, y1} with inclusive ends, and the address of the
 * result block at +0x160; the sums are u32 at result +0x10.
 *
 * Face detector (docs/RE/imaging/0017).  "faces" holds a fixed list of
 * rectangles x,y,w,h in the 640 x 360 luma plane, joined with ':'.  "none" is
 * a detector that finds nothing, an empty string (default) is no detector.
 * The tester places the faces; the picture is not analysed.
 *   +0x110  job, started by control bit 0: 0x40000 init, 0x40001 setup,
 *           0x50n03 monitor, 0x50n04 immediate, 0x60n07 attributes, 0x70009
 *           stop.  +0x150 = 0x50005 is the cyclic job, started by bit 16.
 *   IRQ 67  status = the flag bits the job's waiter needs (1, 2, 3, 4, 6, 7;
 *           cyclic 5).  +0x120 / +0x164 bits 7:4 are the error code (0).
 *   IRQ 68  status bit 0 monitor, 1 cyclic request, 2 immediate, 3
 *           attributes: returns the tokens at +0x13F0, +0x13F4, +0x13F8 [H],
 *           +0x13FC.
 *   Lists   count byte, then 16-byte records from +4 (four halfwords x, y,
 *           w, h); cyclic and immediate lists add the source index at
 *           +0x11 + 16 * n.  Attribute records are 40 bytes with 0x8000 at
 *           +0x1C, the firmware's own value for "not available".
 *           The firmware doubles the rectangles, so the lists hold half of
 *           the property values.
 *   Unit 3  command byte at +0x310, started by control bit 2: 6 (attributes
 *           of one face) answers status bit 3 and zero scores, 8 (second
 *           detector pass) status bit 2 and an empty list, 9 (stop) bit 6.
 *   With a detector the statistics pass reports on unit 2 only.
 */

#include "qemu/osdep.h"
#include <math.h>
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/dma/cxd90014_aif.h"
#include "hw/misc/cxd90014_lens.h"
#include "hw/misc/cxd90014_opd.h"
#include "hw/misc/cxd90014_p2s.h"
#include "hw/qdev-properties.h"
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "qom/object.h"
#include "system/address-spaces.h"
#include "trace.h"

#define TYPE_CXD_OPD "cxd90014-opd"
OBJECT_DECLARE_SIMPLE_TYPE(CxdOpdState, CXD_OPD)

#define OPD_SIZE    0x2000
#define OPD_CTRL    0x00C
#define OPD_START   0x2u
#define OPD_NUNIT   4
#define OPD_STAT_UNIT        2
#define OPD_DETSA_UNIT       3
#define OPD_DETSA_COMMAND    0x0310
#define OPD_DETSA_TOKEN      0x1168
#define OPD_DETSA_ATTRIBUTE  6u
#define OPD_DETSA_START      0x4u
#define OPD_FACE_START       0x08u
#define OPD_FACE_STOP        0x09u
#define OPD_FACE_STOPPED     0x40u
#define OPD_DETSA_DONE       0x08u
#define OPD_FACE_FOUND       0x04u

#define FDT_MAX          8
#define FDT_JOB          0x0110
#define FDT_JOB_SLOT     0x0F00u
#define FDT_START        0x1u
#define FDT_CYC_JOB      0x0150
#define FDT_CYC_START    0x10000u
#define FDT_CYC_OUT      0x1180         /* plane address outside cyclic jobs */
#define FDT_CYC_FIRST    0x1334
#define FDT_ATTR_COUNT   0x1244
#define FDT_ATTR_OUT     0x1248
#define FDT_IMM_OUT      0x12DC
#define FDT_MON_SETUP    0x13E0         /* [7:0] windows, [15:8] ask cyclic */
#define FDT_MON_OUT      0x13E4
#define FDT_LIST_INDEXED 0x160
#define FDT_LIST_PLAIN   0x144
#define FDT_ATTR_SIZE    40
#define FDT_ATTR_NONE    0x8000

static const hwaddr opd_unit[OPD_NUNIT] = { 0x100, 0x140, 0x200, 0x300 };

struct CxdOpdState {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    uint32_t r[OPD_SIZE / 4];
    uint64_t base;
    uint32_t start_us;
    QEMUTimer *done;
    QEMUTimer *face_stop_done;
    uint32_t face_token;
    uint32_t face_sequence;
    bool face_detector_stop;
    bool face_stop_reported;
    char *faces;                        /* property text, NULL or "" = off */
    uint16_t face[FDT_MAX][4];
    unsigned nface;
    uint32_t fdt_job;                   /* job in progress, 0 = idle */
    uint32_t fdt_cyc_out;               /* list the next cyclic job fills */
    QEMUTimer *fdt_done;
    QEMUTimer *fdt_cyc_done;
    QEMUTimer *detsa_done;
    uint32_t live_metering;             /* mid-grey code at 1/30 s, gain 1 */
    uint32_t window_scale;              /* calibration byte, 113 or 86 */
    uint32_t flash_level;               /* still level of a code-0 flash */
    double prefire;                     /* code-0 units, next still pass */
    DeviceState *scene_aif;
    DeviceState *sensor;
    DeviceState *lens;
    qemu_irq irq[OPD_NUNIT];
};

#define R(o) (s->r[(o) / 4])

static void opd_update(CxdOpdState *s)
{
    for (int k = 0; k < OPD_NUNIT; k++) {
        qemu_set_irq(s->irq[k], (R(opd_unit[k] + 4) &
                                 R(opd_unit[k] + 8) & 0xFF) != 0);
    }
}

static void opd_face_reset(CxdOpdState *s)
{
    s->face_token = 0;
    s->face_stop_reported = false;
    timer_del(s->face_stop_done);
}

static void opd_face_stop_done(void *opaque)
{
    CxdOpdState *s = opaque;

    if (!s->face_token ||
        R(OPD_DETSA_COMMAND) != (s->face_sequence | OPD_FACE_STOP)) {
        return;
    }
    s->face_stop_reported = true;
    R(opd_unit[OPD_DETSA_UNIT] + 4) |= OPD_FACE_STOPPED;
    opd_update(s);
}

/* Stock keeps the IRQ70 token from command 8 until result or stop. */
static void opd_face_command(CxdOpdState *s)
{
    uint32_t command = R(OPD_DETSA_COMMAND);
    uint32_t sequence = command & ~0xffu;

    switch (command & 0xffu) {
    case OPD_FACE_START:
        opd_face_reset(s);
        s->face_token = R(OPD_DETSA_TOKEN);
        s->face_sequence = sequence;
        break;
    case OPD_FACE_STOP:
        if (s->face_token && sequence == s->face_sequence &&
            !s->face_stop_reported && !timer_pending(s->face_stop_done)) {
            timer_mod(s->face_stop_done,
                      qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      (int64_t)s->start_us * SCALE_US);
        }
        break;
    default:
        opd_face_reset(s);
        break;
    }
}

static bool opd_detector(CxdOpdState *s)
{
    return s->faces && *s->faces;
}

static void fdt_log(uint32_t job, uint32_t flags, uint32_t tokens, unsigned n)
{
    qemu_log_mask(LOG_UNIMP, "cxd90014-opd: face job 0x%x flags 0x%x tokens "
                  "0x%x faces %u t=%" PRId64 " ms\n", job, flags, tokens, n,
                  qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL));
}

static void fdt_write(uint32_t bus, const void *buf, size_t len)
{
    if (bus && bus < 0x20000000) {
        address_space_write(&address_space_memory, bus | 0x80000000,
                            MEMTXATTRS_UNSPECIFIED, buf, len);
    }
}

static void fdt_write_list(CxdOpdState *s, uint32_t bus, bool indexed)
{
    uint8_t b[FDT_LIST_INDEXED] = { s->nface };

    for (int i = 0; i < s->nface; i++) {
        for (int k = 0; k < 4; k++) {
            stw_le_p(b + 4 + 16 * i + 2 * k, s->face[i][k] / 2);
        }
        if (indexed) {
            b[0x11 + 16 * i] = i;
        }
    }
    fdt_write(bus, b, indexed ? FDT_LIST_INDEXED : FDT_LIST_PLAIN);
}

static void fdt_write_attributes(CxdOpdState *s)
{
    uint8_t b[FDT_MAX * FDT_ATTR_SIZE] = { 0 };
    unsigned n = MIN(R(FDT_ATTR_COUNT) & 0xff, FDT_MAX);

    for (int i = 0; i < n; i++) {
        stw_le_p(b + i * FDT_ATTR_SIZE + 0x1C, FDT_ATTR_NONE);
    }
    fdt_write(R(FDT_ATTR_OUT), b, n * FDT_ATTR_SIZE);
}

static void fdt_finish(void *opaque)
{
    CxdOpdState *s = opaque;
    uint32_t flags = 0, tokens = 0;

    switch (s->fdt_job & ~FDT_JOB_SLOT) {
    case 0x40000:
        flags = 1;
        break;
    case 0x40001:
        flags = 2;
        s->fdt_cyc_out = R(FDT_CYC_FIRST);
        break;
    case 0x50003:
        flags = 3;
        if (R(FDT_MON_SETUP) & 0xff) {
            fdt_write_list(s, R(FDT_MON_OUT), false);
            tokens |= 1;
        }
        if (R(FDT_MON_SETUP) & 0xff00) {
            tokens |= 2;
        }
        break;
    case 0x50004:
        flags = 4;
        fdt_write_list(s, R(FDT_IMM_OUT), true);
        tokens = 4;
        break;
    case 0x60007:
        flags = 6;
        fdt_write_attributes(s);
        tokens = 8;
        break;
    case 0x70009:
        flags = 7;
        break;
    }
    fdt_log(s->fdt_job, flags, tokens, s->nface);
    s->fdt_job = 0;
    R(OPD_CTRL) &= ~FDT_START;
    R(opd_unit[0] + 4) |= flags;
    R(opd_unit[1] + 4) |= tokens;
    opd_update(s);
}

/* The consumer reads the list of the previous job, see 0017. */
static void fdt_cyc_finish(void *opaque)
{
    CxdOpdState *s = opaque;

    fdt_write_list(s, s->fdt_cyc_out, true);
    fdt_log(R(FDT_CYC_JOB), 5, 0, s->nface);
    s->fdt_cyc_out = R(FDT_CYC_OUT);
    R(FDT_CYC_JOB) = 0;
    R(OPD_CTRL) &= ~FDT_CYC_START;
    R(opd_unit[0] + 4) |= 5;
    opd_update(s);
}

static bool opd_detsa_owned(CxdOpdState *s)
{
    uint32_t command = R(OPD_DETSA_COMMAND) & 0xff;

    return R(OPD_DETSA_TOKEN) && (command == OPD_DETSA_ATTRIBUTE ||
                                  command == OPD_FACE_START ||
                                  command == OPD_FACE_STOP);
}

static void opd_detsa_finish(void *opaque)
{
    CxdOpdState *s = opaque;
    uint32_t status = OPD_FACE_STOPPED;

    if (!opd_detsa_owned(s)) {
        return;
    }
    switch (R(OPD_DETSA_COMMAND) & 0xff) {
    case OPD_DETSA_ATTRIBUTE:
        status = OPD_DETSA_DONE;
        memset(&R(0x1458), 0, 0x40);    /* three result arrays of 8 */
        break;
    case OPD_FACE_START:
        status = OPD_FACE_FOUND;
        R(0x1410) = 0;                  /* count and two bytes */
        break;
    }
    fdt_log(R(OPD_DETSA_COMMAND), status, 0, s->nface);
    R(OPD_CTRL) &= ~OPD_DETSA_START;
    R(opd_unit[OPD_DETSA_UNIT] + 4) |= status;
    opd_update(s);
}

static void opd_detector_control(CxdOpdState *s, uint32_t set)
{
    int64_t end = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)s->start_us * SCALE_US;

    if ((set & FDT_START) && !s->fdt_job) {
        s->fdt_job = R(FDT_JOB);
        timer_mod(s->fdt_done, end);
    }
    if ((set & FDT_CYC_START) && R(FDT_CYC_JOB) == 0x50005 &&
        !timer_pending(s->fdt_cyc_done)) {
        timer_mod(s->fdt_cyc_done, end);
    }
    if ((set & OPD_DETSA_START) && opd_detsa_owned(s) &&
        !timer_pending(s->detsa_done)) {
        timer_mod(s->detsa_done, end);
    }
}

static char *opd_get_faces(Object *obj, Error **errp)
{
    CxdOpdState *s = CXD_OPD(obj);

    return g_strdup(s->faces ? s->faces : "");
}

static void opd_set_faces(Object *obj, const char *v, Error **errp)
{
    CxdOpdState *s = CXD_OPD(obj);
    uint16_t face[FDT_MAX][4];
    unsigned n = 0;

    if (*v && strcmp(v, "none")) {
        g_auto(GStrv) item = g_strsplit(v, ":", 0);

        for (; item[n]; n++) {
            unsigned x, y, w, h;
            char end;

            if (n == FDT_MAX ||
                sscanf(item[n], "%u,%u,%u,%u%c", &x, &y, &w, &h, &end) != 4 ||
                !w || !h || x > 640 || w > 640 - x || y > 360 || h > 360 - y) {
                error_setg(errp, "faces: up to 8 of x,y,w,h in 640 x 360, "
                           "joined with ':'");
                return;
            }
            face[n][0] = x;
            face[n][1] = y;
            face[n][2] = w;
            face[n][3] = h;
        }
    }
    memcpy(s->face, face, sizeof(face[0]) * n);
    s->nface = n;
    g_free(s->faces);
    s->faces = g_strdup(v);
}

#define OPD_MODE        0x1084
#define OPD_DESC        0x1098
#define OPD_RESULT      0x109C
#define OPD_MODE_ZONES  0x1000u
#define OPD_RES_KIND    0xF48
#define OPD_ZCOLS       11
#define OPD_ZROWS       9
#define OPD_DESC_SIZE   0x26
#define OPD_WIN_DESC    0x108C
#define OPD_WIN_SIZE    0x16C
#define OPD_NWINDOW     8
#define OPD_LEVEL_B     853         /* sumB per unit of level [H] */
#define OPD_LEVEL_B_MAX 0x1FFFF
#define OPD_STILL_SCALE 18          /* live target 19 -> still target 344 [H] */
#define OPD_MIDGREY     0x200       /* hypothesis: per-pixel mean */

static hwaddr opd_bus_to_pa(uint32_t bus)
{
    return bus < 0x20000000 ? (hwaddr)bus | 0x80000000 : 0;
}

/* Metered level of the area [x0, x1) x [y0, y1) in a frame of w x h. */
static double opd_level(CxdOpdState *s, unsigned x0, unsigned x1,
                        unsigned y0, unsigned y1, unsigned w, unsigned h)
{
    unsigned sum = 0;

    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            sum += cxd_aif_lv_luma(s->scene_aif, x0 * 8 + (x1 - x0) * x,
                                   y0 * 8 + (y1 - y0) * y, w * 8, h * 8);
        }
    }
    return sum / 64.0 / 118 * s->live_metering * cxd_p2s_exposure(s->sensor) *
           (s->lens ? a5k_lens_transmission(s->lens) : 1.0);
}

static uint32_t opd_level_b(double level)
{
    return MIN(level * OPD_LEVEL_B, OPD_LEVEL_B_MAX);
}

static void opd_write_windows(CxdOpdState *s)
{
    hwaddr desc = opd_bus_to_pa(R(OPD_WIN_DESC)), res;
    uint8_t d[OPD_WIN_SIZE];
    const uint8_t *full = d + 0x8A + 8;     /* window 1 is the whole frame */
    unsigned fx, fy, fw, fh;

    if (!desc) {
        return;
    }
    address_space_read(&address_space_memory, desc, MEMTXATTRS_UNSPECIFIED,
                       d, sizeof(d));
    res = opd_bus_to_pa(ldl_le_p(d + 0x160));
    fx = lduw_le_p(full);
    fy = lduw_le_p(full + 2);
    if (!res || lduw_le_p(full + 4) < fx || lduw_le_p(full + 6) < fy) {
        return;
    }
    fw = lduw_le_p(full + 4) + 1 - fx;
    fh = lduw_le_p(full + 6) + 1 - fy;
    for (int i = 0; i < OPD_NWINDOW; i++) {
        const uint8_t *p = d + 0x8A + 8 * i;
        unsigned x0 = lduw_le_p(p), y0 = lduw_le_p(p + 2);
        unsigned x1 = lduw_le_p(p + 4) + 1, y1 = lduw_le_p(p + 6) + 1;
        uint32_t sum = 0;

        if (x1 > x0 && y1 > y0 && x0 >= fx && y0 >= fy &&
            x1 <= fx + fw && y1 <= fy + fh) {
            sum = (uint64_t)opd_level_b(opd_level(s, x0 - fx, x1 - fx, y0 - fy,
                                                  y1 - fy, fw, fh)) *
                  ((uint64_t)(x1 - x0) * (y1 - y0) >> 2) / MAX(s->window_scale, 1);
        }
        address_space_stl_le(&address_space_memory, res + 0x10 + 4 * i, sum,
                             MEMTXATTRS_UNSPECIFIED, NULL);
    }
}

static void opd_write_live(CxdOpdState *s)
{
    hwaddr res = opd_bus_to_pa(R(OPD_RESULT));
    hwaddr desc = opd_bus_to_pa(R(OPD_DESC));
    g_autofree uint8_t *b = g_malloc0(OPD_RES_KIND + 2);
    uint8_t d[OPD_DESC_SIZE];
    const uint8_t *cb = d + 0x10, *rb = d + 0x1C;

    opd_write_windows(s);
    if (!res || !desc) {
        return;
    }
    address_space_read(&address_space_memory, desc, MEMTXATTRS_UNSPECIFIED,
                       d, sizeof(d));
    for (int z = 0; z < OPD_ZCOLS * OPD_ZROWS; z++) {
        int c = z % OPD_ZCOLS, r = z / OPD_ZCOLS;
        uint8_t *cell = b + z * 12;
        double level;
        uint32_t n;

        if (cb[c + 1] <= cb[c] || rb[r + 1] <= rb[r] ||
            cb[c + 1] > cb[OPD_ZCOLS] || rb[r + 1] > rb[OPD_ZROWS]) {
            continue;
        }
        n = MIN((cb[c + 1] - cb[c]) * (rb[r + 1] - rb[r]) * 64, 0xFFFF);
        level = opd_level(s, cb[c], cb[c + 1], rb[r], rb[r + 1],
                          cb[OPD_ZCOLS], rb[OPD_ZROWS]);
        stw_le_p(cell, n);                  /* scale: [H] */
        stl_le_p(cell + 4, n * MIN(level, 16383.0));
        stl_le_p(cell + 8, opd_level_b(level));
    }
    stw_le_p(b + OPD_RES_KIND, OPD_MODE_ZONES);
    address_space_write(&address_space_memory, res, MEMTXATTRS_UNSPECIFIED,
                        b, OPD_RES_KIND + 2);
    if (trace_event_get_state_backends(TRACE_CXD_OPD_LIVE)) {
        trace_cxd_opd_live(qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL),
                           lrint(cxd_p2s_exposure(s->sensor) * 1000),
                           ldl_le_p(b + (4 * OPD_ZCOLS + 5) * 12 + 8) * 100 /
                           OPD_LEVEL_B);
    }
}

void cxd_opd_prefire(DeviceState *dev, uint8_t code)
{
    if (dev) {
        CXD_OPD(dev)->prefire = exp2(code / 8.0);
    }
}

/*
 * Level of a still cell for the flash photometry, low 13 bits of sumB
 * (docs/RE/flash/0003 section 5): ambient, plus the prefire light in the
 * first pass after the prefire command [H: pass order].  The flash light
 * follows the subject's reflectance and the iris, not the exposure time.
 */
static uint32_t opd_still_level(CxdOpdState *s, int c, int r)
{
    double level = opd_level(s, c, c + 1, r, r + 1, OPD_ZCOLS, OPD_ZROWS) *
                   OPD_STILL_SCALE;
    double exposure = s->live_metering * cxd_p2s_exposure(s->sensor);

    if (exposure > 0) {
        level += level / OPD_STILL_SCALE / exposure * s->flash_level *
                 s->prefire;
    }
    return MIN(level, 0x1FFF);
}

static void opd_write_result(CxdOpdState *s)
{
    hwaddr res = opd_bus_to_pa(R(OPD_RESULT));
    hwaddr desc = opd_bus_to_pa(R(OPD_DESC));
    uint8_t cb[OPD_ZCOLS + 1] = { 0 }, rb[OPD_ZROWS + 1] = { 0 };
    g_autofree uint8_t *b = g_malloc0(OPD_RES_KIND + 2);

    if (!res) {
        return;
    }
    if (desc) {
        address_space_read(&address_space_memory, desc + 0x10,
                           MEMTXATTRS_UNSPECIFIED, cb, sizeof(cb));
        address_space_read(&address_space_memory, desc + 0x1C,
                           MEMTXATTRS_UNSPECIFIED, rb, sizeof(rb));
    }
    for (int z = 0; z < OPD_ZCOLS * OPD_ZROWS; z++) {
        int c = z % OPD_ZCOLS, r = z / OPD_ZCOLS;
        int dx = cb[c + 1] > cb[c] ? cb[c + 1] - cb[c] : 4;
        int dy = rb[r + 1] > rb[r] ? rb[r + 1] - rb[r] : 3;
        uint32_t n = MIN(dx * dy * 64, 0xFFFF);  /* hypothesis: scale */
        uint8_t *cell = b + z * 12, *rec = b + 0x78C + z * 16;

        stw_le_p(cell, n);
        stl_le_p(cell + 4, n * OPD_MIDGREY);
        stl_le_p(cell + 8, s->live_metering && s->sensor ?
                 opd_still_level(s, c, r) : n * OPD_MIDGREY);
        stw_le_p(b + 0x538 + z * 2, OPD_MIDGREY);
        stl_le_p(rec, n * OPD_MIDGREY);
        stl_le_p(rec + 4, n);                   /* ratio a/n = 1.0 */
        stl_le_p(rec + 8, n);
        stl_le_p(rec + 12, n);                  /* ratio b/n = 1.0 */
    }
    if (s->prefire) {
        uint8_t *mid = b + (4 * OPD_ZCOLS + 5) * 12;

        qemu_log_mask(LOG_UNIMP, "cxd90014-opd: prefire pass, centre level %u\n",
                      ldl_le_p(mid + 8));
        s->prefire = 0;
    }
    stw_le_p(b + OPD_RES_KIND, OPD_MODE_ZONES);
    address_space_write(&address_space_memory, res, MEMTXATTRS_UNSPECIFIED,
                        b, OPD_RES_KIND + 2);
}

static void opd_done(void *opaque)
{
    CxdOpdState *s = opaque;
    uint32_t units = 0;
    bool detsa_pending = (R(OPD_CTRL) & OPD_DETSA_START) &&
                         R(OPD_DETSA_COMMAND) == OPD_DETSA_ATTRIBUTE &&
                         R(OPD_DETSA_TOKEN);

    if (R(OPD_MODE) & OPD_MODE_ZONES) {
        opd_write_result(s);
    } else if (!R(OPD_MODE) && s->live_metering && s->sensor) {
        opd_write_live(s);
    }

    for (int k = 0; k < OPD_NUNIT; k++) {
        /*
         * Units 0, 1 and 3 belong to the detector.  A statistics status
         * there takes the token of a job that is just being started.
         */
        if (opd_detector(s) && k != OPD_STAT_UNIT) {
            continue;
        }
        /* A frame interrupt on this unit would consume the DetSA token. */
        if (k == OPD_DETSA_UNIT && (detsa_pending || s->face_token)) {
            continue;
        }
        if (R(opd_unit[k] + 8) & 0xFF) {
            R(opd_unit[k] + 4) |= 1;
            units |= 1u << k;
        }
    }
    R(OPD_CTRL) &= ~OPD_START;
    trace_cxd_opd_done(units);
    opd_update(s);
}

/* unit index of a status/enable register, or -1 */
static int opd_unit_reg(hwaddr w, hwaddr *reg)
{
    for (int k = 0; k < OPD_NUNIT; k++) {
        if (w >= opd_unit[k] && w < opd_unit[k] + 0x10) {
            *reg = w - opd_unit[k];
            return k;
        }
    }
    return -1;
}

static bool opd_known(hwaddr w)
{
    hwaddr reg;

    return w <= OPD_CTRL || opd_unit_reg(w, &reg) >= 0 ||
           (w >= 0x1000 && w < 0x1800);
}

static uint64_t opd_read(void *opaque, hwaddr off, unsigned size)
{
    CxdOpdState *s = opaque;
    hwaddr w = off & ~3;
    unsigned sh = (off & 3) * 8;
    uint32_t v = R(w);

    if (!opd_known(w)) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-opd: rd 0x%08" HWADDR_PRIx
                      " -> 0x%x\n", s->base + w, v);
    }
    return size == 4 ? v : (v >> sh) & ((1u << (size * 8)) - 1);
}

static void opd_write(void *opaque, hwaddr off, uint64_t val, unsigned size)
{
    CxdOpdState *s = opaque;
    hwaddr w = off & ~3, reg;
    unsigned sh = (off & 3) * 8;
    uint32_t m = size == 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1) << sh;
    uint32_t v = (uint32_t)val << sh;
    int k = opd_unit_reg(w, &reg);

    trace_cxd_opd_wr((uint32_t)(s->base + w), v, m);
    if (k >= 0 && reg == 0x04) {    /* status byte, W1C */
        R(w) &= ~(v & m & 0xFF);
        opd_update(s);
        return;
    }
    if (k >= 0 && reg == 0x08) {    /* enable byte */
        R(w) = (R(w) & ~(m & 0xFF)) | (v & m & 0xFF);
        opd_update(s);
        return;
    }
    if (w == OPD_CTRL) {
        bool was = R(w) & OPD_START;

        R(w) = (R(w) & ~m) | (v & m);
        if (opd_detector(s)) {
            opd_detector_control(s, v & m);
        }
        if (!was && (R(w) & OPD_START)) {
            trace_cxd_opd_start(R(w), R(0x108), R(0x148), R(0x208),
                                R(0x308));
            timer_mod(s->done, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                      (int64_t)s->start_us * SCALE_US);
        }
        return;
    }
    if (!opd_known(w)) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-opd: wr 0x%08" HWADDR_PRIx
                      " = 0x%x (mask 0x%x)\n", s->base + w, v, m);
    }
    R(w) = (R(w) & ~m) | (v & m);
    if (s->face_detector_stop && !opd_detector(s) && w == OPD_DETSA_COMMAND) {
        opd_face_command(s);
    } else if (w == OPD_DETSA_TOKEN && s->face_token && s->face_token != R(w)) {
        opd_face_reset(s);
    }
}

static const MemoryRegionOps opd_ops = {
    .read = opd_read,
    .write = opd_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

static void opd_reset(DeviceState *dev)
{
    CxdOpdState *s = CXD_OPD(dev);

    memset(s->r, 0, sizeof(s->r));
    timer_del(s->done);
    timer_del(s->fdt_done);
    timer_del(s->fdt_cyc_done);
    timer_del(s->detsa_done);
    s->fdt_job = 0;
    s->fdt_cyc_out = 0;
    opd_face_reset(s);
    opd_update(s);
}

static void opd_init(Object *obj)
{
    CxdOpdState *s = CXD_OPD(obj);

    memory_region_init_io(&s->mr, obj, &opd_ops, s, "cxd90014-opd",
                          OPD_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mr);
    for (int k = 0; k < OPD_NUNIT; k++) {
        sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq[k]);
    }
    s->done = timer_new_ns(QEMU_CLOCK_VIRTUAL, opd_done, s);
    s->face_stop_done = timer_new_ns(QEMU_CLOCK_VIRTUAL, opd_face_stop_done, s);
    s->fdt_done = timer_new_ns(QEMU_CLOCK_VIRTUAL, fdt_finish, s);
    s->fdt_cyc_done = timer_new_ns(QEMU_CLOCK_VIRTUAL, fdt_cyc_finish, s);
    s->detsa_done = timer_new_ns(QEMU_CLOCK_VIRTUAL, opd_detsa_finish, s);
    /* can be changed while the guest runs (qom-set) */
    object_property_add_str(obj, "faces", opd_get_faces, opd_set_faces);
    /* the board creates the lens after this block */
    object_property_add_link(obj, "lens", "a5k-lens", (Object **)&s->lens,
                             object_property_allow_set_link,
                             OBJ_PROP_LINK_STRONG);
    /* scene brightness can be changed while the guest runs (qom-set) */
    object_property_add_uint32_ptr(obj, "x-live-metering", &s->live_metering,
                                   OBJ_PROP_FLAG_READWRITE);
    /* the prefire (and main flash, -M flash-light) scene constant, likewise */
    object_property_add_uint32_ptr(obj, "x-flash-level", &s->flash_level,
                                   OBJ_PROP_FLAG_READWRITE);
}

static const Property opd_props[] = {
    DEFINE_PROP_UINT64("base", CxdOpdState, base, 0xF3030000), /* log */
    /* hypothesis: completion delay, see header */
    DEFINE_PROP_UINT32("start-us", CxdOpdState, start_us, 1000),
    DEFINE_PROP_UINT32("live-metering", CxdOpdState, live_metering, 0),
    DEFINE_PROP_UINT32("flash-level", CxdOpdState, flash_level, 20),
    DEFINE_PROP_UINT32("window-scale", CxdOpdState, window_scale, 113),
    DEFINE_PROP_LINK("scene-aif", CxdOpdState, scene_aif, "cxd90014-aif",
                     DeviceState *),
    DEFINE_PROP_LINK("sensor", CxdOpdState, sensor, "cxd90014-p2s",
                     DeviceState *),
    DEFINE_PROP_BOOL("face-detector-stop", CxdOpdState, face_detector_stop,
                     false),
};

static void opd_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    device_class_set_legacy_reset(dc, opd_reset);
    device_class_set_props(dc, opd_props);
}

static const TypeInfo opd_info = {
    .name = TYPE_CXD_OPD,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CxdOpdState),
    .instance_init = opd_init,
    .class_init = opd_class_init,
};

/*
 * Contrast evaluation registers 0xF3021000..0xF3021357: nine windows of each
 * of three kinds (docs/RE/focus/0003).  Every window has a single-peak curve
 * over the lens position.  Word scale and meaning: [H].
 *
 * The scene is one flat subject, or with x-split two: x-subject left of that
 * percentage of the evaluated width and x-subject-right beyond it.  The body
 * programs the window rectangles at 0xF3020850 (docs/RE/focus/0004 section
 * 3.2), start in bits 29:16 and end in bits 13:0.  Not flipped [H].
 */
#define TYPE_CXD_AFE "cxd90014-afe"
OBJECT_DECLARE_SIMPLE_TYPE(CxdAfeState, CXD_AFE)

#define AFE_SIZE    0x358
#define AFE_FLOOR   0x400
#define AFE_PEAK    0x10000
#define AFE_RECTS   0xF3020850

struct CxdAfeState {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    DeviceState *lens;
    uint32_t subject;           /* focus position of the sharp image */
    uint32_t subject_right, split;
};

/* Word index inside its window, or -1 for the global and tail words. */
static int afe_window_word(hwaddr off)
{
    if (off >= 0x250 && off < 0x34c) {
        return (off - 0x250) % 0x1c / 4;
    }
    if (off >= 0x10 && off < 0x250) {
        unsigned w = (off - 0x10) % 0xc0 / 4;

        return w < 18 ? w % 6 : (w - 18) % 10;
    }
    return -1;
}

static uint32_t afe_rect(hwaddr off)
{
    return address_space_ldl_le(&address_space_memory, AFE_RECTS + off,
                                MEMTXATTRS_UNSPECIFIED, NULL);
}

/* Horizontal range of the window that owns a contrast word. */
static uint32_t afe_window_x(hwaddr off)
{
    unsigned w, group;

    if (off >= 0x250) {
        return afe_rect(0x7c + (off - 0x250) / 0x1c * 8);       /* kind C */
    }
    group = (off - 0x10) / 0xc0 * 3;
    w = (off - 0x10) % 0xc0 / 4;
    return w < 18 ? afe_rect(0x0c + (group + w / 6) * 8) :      /* kind A */
                    afe_rect(0x50 + (group + (w - 18) / 10) * 4);
}

/* Share of a window that lies on the left subject. */
static double afe_left(CxdAfeState *s, hwaddr off)
{
    uint32_t full = afe_rect(4), x = afe_window_x(off);
    int first = extract32(full, 16, 14), last = extract32(full, 0, 14);
    int from = extract32(x, 16, 14), to = extract32(x, 0, 14);

    if (!s->split || last <= first || to <= from) {
        return 1.0;
    }
    return CLAMP((first + (last - first) * (double)s->split / 100 - from) /
                 (to - from), 0.0, 1.0);
}

static uint64_t afe_read(void *opaque, hwaddr off, unsigned size)
{
    CxdAfeState *s = opaque;
    int w = afe_window_word(off);

    if (!s->lens || w < 0 || w > 5) {
        return 0;
    }
    if (off == 0x10) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-afe: contrast read t=%" PRId64
                      " ms\n", qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL));
    }
    if (w > 3) {
        return AFE_FLOOR;
    }
    double left = afe_left(s, off);

    return AFE_FLOOR + AFE_PEAK *
           (left * a5k_lens_contrast(s->lens, s->subject) +
            (1.0 - left) * a5k_lens_contrast(s->lens, s->subject_right));
}

static void afe_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    qemu_log_mask(LOG_UNIMP, "cxd90014-afe: wr 0x%" HWADDR_PRIx " = 0x%"
                  PRIx64 "\n", off, v);
}

static const MemoryRegionOps afe_ops = {
    .read = afe_read,
    .write = afe_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void afe_init(Object *obj)
{
    CxdAfeState *s = CXD_AFE(obj);

    memory_region_init_io(&s->mr, obj, &afe_ops, s, TYPE_CXD_AFE, AFE_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mr);
    s->subject = s->subject_right = 0x4400;
    object_property_add_link(obj, "lens", "a5k-lens", (Object **)&s->lens,
                             object_property_allow_set_link,
                             OBJ_PROP_LINK_STRONG);
    object_property_add_uint32_ptr(obj, "x-subject", &s->subject,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "x-subject-right", &s->subject_right,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "x-split", &s->split,
                                   OBJ_PROP_FLAG_READWRITE);
}

static const TypeInfo afe_info = {
    .name = TYPE_CXD_AFE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CxdAfeState),
    .instance_init = afe_init,
};

static void opd_register(void)
{
    type_register_static(&afe_info);
    type_register_static(&opd_info);
}
type_init(opd_register)
