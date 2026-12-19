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
 * Then a mode-0 pass fills count and sumB of the 99 cells with
 *   scene luma / 118 * live-metering * iris * exposure sent to the sensor
 * so the auto-exposure loop closes (RE_EMULATOR_FIDELITY.md 20.12).
 */

#include "qemu/osdep.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/dma/cxd90014_aif.h"
#include "hw/misc/cxd90014_lens.h"
#include "hw/misc/cxd90014_p2s.h"
#include "hw/qdev-properties.h"
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qom/object.h"
#include "system/address-spaces.h"
#include "trace.h"

#define TYPE_CXD_OPD "cxd90014-opd"
OBJECT_DECLARE_SIMPLE_TYPE(CxdOpdState, CXD_OPD)

#define OPD_SIZE    0x2000
#define OPD_CTRL    0x00C
#define OPD_START   0x2u
#define OPD_NUNIT   4
#define OPD_DETSA_UNIT       3
#define OPD_DETSA_COMMAND    0x0310
#define OPD_DETSA_TOKEN      0x1168
#define OPD_DETSA_ATTRIBUTE  6u
#define OPD_DETSA_START      0x4u
#define OPD_FACE_START       0x08u
#define OPD_FACE_STOP        0x09u
#define OPD_FACE_STOPPED     0x40u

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
    uint32_t live_metering;             /* mid-grey code at 1/30 s, gain 1 */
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

#define OPD_MODE        0x1084
#define OPD_DESC        0x1098
#define OPD_RESULT      0x109C
#define OPD_MODE_ZONES  0x1000u
#define OPD_RES_KIND    0xF48
#define OPD_ZCOLS       11
#define OPD_ZROWS       9
#define OPD_MIDGREY     0x200       /* hypothesis: per-pixel mean */

static hwaddr opd_bus_to_pa(uint32_t bus)
{
    return bus < 0x20000000 ? (hwaddr)bus | 0x80000000 : 0;
}

static double opd_zone_level(CxdOpdState *s, int c, int r)
{
    unsigned sum = 0;

    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            sum += cxd_aif_lv_luma(s->scene_aif, c * 8 + x, r * 8 + y,
                                   OPD_ZCOLS * 8, OPD_ZROWS * 8);
        }
    }
    return sum / 64.0 / 118 * s->live_metering * cxd_p2s_exposure(s->sensor) *
           (s->lens ? a5k_lens_transmission(s->lens) : 1.0);
}

static void opd_write_result(CxdOpdState *s, bool live)
{
    hwaddr res = opd_bus_to_pa(R(OPD_RESULT));
    hwaddr desc = opd_bus_to_pa(R(OPD_DESC));
    uint8_t cb[OPD_ZCOLS + 1] = { 0 }, rb[OPD_ZROWS + 1] = { 0 };
    g_autofree uint8_t *b = g_malloc0(OPD_RES_KIND + 2);

    if (!res || (live && !desc)) {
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
        if (live) {
            stl_le_p(cell + 8, n * MIN(opd_zone_level(s, c, r), 16383.0));
            continue;
        }
        stl_le_p(cell + 4, n * OPD_MIDGREY);
        stl_le_p(cell + 8, n * OPD_MIDGREY);
        stw_le_p(b + 0x538 + z * 2, OPD_MIDGREY);
        stl_le_p(rec, n * OPD_MIDGREY);
        stl_le_p(rec + 4, n);                   /* ratio a/n = 1.0 */
        stl_le_p(rec + 8, n);
        stl_le_p(rec + 12, n);                  /* ratio b/n = 1.0 */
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
        opd_write_result(s, false);
    } else if (!R(OPD_MODE) && s->live_metering && s->sensor) {
        opd_write_result(s, true);
    }

    for (int k = 0; k < OPD_NUNIT; k++) {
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
    if (s->face_detector_stop && w == OPD_DETSA_COMMAND) {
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
    /* the board creates the lens after this block */
    object_property_add_link(obj, "lens", "a5k-lens", (Object **)&s->lens,
                             object_property_allow_set_link,
                             OBJ_PROP_LINK_STRONG);
    /* scene brightness can be changed while the guest runs (qom-set) */
    object_property_add_uint32_ptr(obj, "x-live-metering", &s->live_metering,
                                   OBJ_PROP_FLAG_READWRITE);
}

static const Property opd_props[] = {
    DEFINE_PROP_UINT64("base", CxdOpdState, base, 0xF3030000), /* log */
    /* hypothesis: completion delay, see header */
    DEFINE_PROP_UINT32("start-us", CxdOpdState, start_us, 1000),
    DEFINE_PROP_UINT32("live-metering", CxdOpdState, live_metering, 0),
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

static void opd_register(void)
{
    type_register_static(&opd_info);
}
type_init(opd_register)
