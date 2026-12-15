/*
 * CXD90014 unit at 0xF3040000, GIC IRQ 73: the live-view image pyramid
 * that feeds face detection (a5000, av-cam.bin 1.10).
 *
 * docs/RE/emulator/RE_EMULATOR_FIDELITY.md section 19.  av-cam's per-frame
 * face job (worker body 437E02D8 "Sequence_Face", msgq 0x25) opens this
 * unit and the RC resize unit, arms this one with a completion callback
 * and then waits on a message queue with no timeout (437E0656).  Only the
 * IRQ 73 handler sends that message.  Without the interrupt the first face
 * job of a session parks its worker task for good, holds a 0x30700 DMM
 * unit (833 KB) and the unit semaphore 0x20, and every later job is
 * dropped by the in-flight guard; one unit is lost per live-view session
 * and after about four sessions face allocation and the next still
 * capture fail.
 *
 * Registers as the driver uses them (436ADF34 arm, 436ADFEC ISR,
 * accessors 436AE068..436AE180) [V, disassembly]:
 *   +0x004  status [3:0], write 1 to clear; the ISR acts on bit 1
 *   +0x008  interrupt enable; bit 1 = completion (436AE178)
 *   +0x100  unit power / enable, 1 on open and 0 on close (436AE068)
 *   +0x108  bit 0, bit 16 = mode bits (436AE074 / 436AE084)
 *   +0x110  bit 0 = START (436AE094, via 43A494E6)
 *   +0x11C, +0x120 ([9:0] lines, [23:16] = 0xA0), +0x124 .. +0x13C
 *           geometry and the output plane addresses
 * Input arrives on AIF ch21 (0xF3041200, streamed from the RC) and the
 * planes leave on ch22 (0xF3041280); that AIF group is its own device.
 *
 * Model: a START (bit 0 written 1) completes after PYR_NS; START then
 * reads 0 and status bit 1 sets.  IRQ 73 = status & enable.  Everything
 * else reads back as written.  [H: the completion time; START clearing
 * itself; status bits other than 1.]  No image data is produced: the
 * output planes keep what was in memory, so face detection finds no face.
 */

#include "qemu/osdep.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "qemu/timer.h"
#include "qemu/module.h"
#include "qom/object.h"
#include "trace.h"

#define TYPE_CXD_PYR "cxd90014-pyr"
OBJECT_DECLARE_SIMPLE_TYPE(PyrState, CXD_PYR)

#define PYR_SIZE    0x1000
#define PYR_NS      (1 * SCALE_MS)      /* hypothesis */

struct PyrState {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    uint32_t r[PYR_SIZE / 4];
    bool busy;
    QEMUTimer *done;
    qemu_irq irq;
};

#define R(o) (s->r[(o) / 4])

static void pyr_update(PyrState *s)
{
    qemu_set_irq(s->irq, (R(0x004) & R(0x008) & 0xf) != 0);
}

static void pyr_done(void *opaque)
{
    PyrState *s = opaque;

    s->busy = false;
    R(0x110) &= ~1u;
    R(0x004) |= 2;
    trace_cxd_pyr_done(R(0x004), R(0x008));
    pyr_update(s);
}

static uint64_t pyr_read(void *opaque, hwaddr off, unsigned size)
{
    PyrState *s = opaque;
    return R(off);
}

static void pyr_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    PyrState *s = opaque;

    switch (off) {
    case 0x004:
        R(off) &= ~(v & 0xf);
        pyr_update(s);
        return;
    case 0x008:
        R(off) = v;
        pyr_update(s);
        return;
    case 0x110:
        R(off) = v;
        if ((v & 1) && !s->busy) {
            s->busy = true;
            trace_cxd_pyr_start(R(0x100), R(0x120), R(0x128));
            timer_mod(s->done, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + PYR_NS);
        }
        return;
    }
    R(off) = v;
}

static const MemoryRegionOps pyr_ops = {
    .read = pyr_read, .write = pyr_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void pyr_reset(DeviceState *dev)
{
    PyrState *s = CXD_PYR(dev);

    memset(s->r, 0, sizeof(s->r));
    s->busy = false;
    timer_del(s->done);
    pyr_update(s);
}

static void pyr_init(Object *obj)
{
    PyrState *s = CXD_PYR(obj);

    memory_region_init_io(&s->mr, obj, &pyr_ops, s, "pyr", PYR_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mr);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    s->done = timer_new_ns(QEMU_CLOCK_VIRTUAL, pyr_done, s);
}

static void pyr_class_init(ObjectClass *klass, const void *data)
{
    device_class_set_legacy_reset(DEVICE_CLASS(klass), pyr_reset);
}

static const TypeInfo pyr_info = {
    .name = TYPE_CXD_PYR,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(PyrState),
    .instance_init = pyr_init,
    .class_init = pyr_class_init,
};

static void pyr_register(void)
{
    type_register_static(&pyr_info);
}
type_init(pyr_register)
