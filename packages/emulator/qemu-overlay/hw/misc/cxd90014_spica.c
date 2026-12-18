/*
 * CXD90014 SPICA image accelerator units, control/IRQ part (a5000, fw 1.10).
 *
 * Spec: docs/RE/emulator/RE_SA_JPEG.md §5 (SPICA).  Addresses below are
 * av-cam.bin VAs (load address 0x43541000, Thumb).
 *
 * Two units: 0xF3810000 (unit 0, IRQ 81) and 0xF3910000 (unit 1, IRQ 82),
 * 4 KiB each (descriptor 438DC05C: unit base at obj+0x2C; AIF channels
 * 0x2F/0x2D/0x2E = group 0xF3811000 for unit 0, 0x32/0x30/0x31 = group
 * 0xF3911000 for unit 1).  Driver "ddl_spica" 438DA7A4 -> 438DAFC8 ->
 * kick 43ABC4E6.  [V] = read from the driver, [H] = hypothesis.
 *
 *   +0x000  written 0xF at open [V]; meaning open, read back as written.
 *   +0x008  written 0x7F at open [V]; read back as written.
 *   +0x010  status [V]: ISR 43ABC22E -> 438DC46C reads it and writes the same
 *           value to +0x014.  Bit 4 = job done (calls the callback stored by
 *           438DCA88, the one the kick path waits for), bit 12 = the other
 *           path's done (callback at obj+4), bit 16 = error.
 *   +0x014  acknowledge: the value read from +0x010 is written back; open
 *           writes 0x11111 [V].  Model: write-1-to-clear of +0x010 [H].
 *   +0x018  interrupt enable: open writes 0x11010 = bits 4/12/16 [V], the
 *           same bits the ISR tests.  IRQ level = +0x010 & +0x018 [H].
 *   +0x020  run: 43ABC4E6 writes 1 after starting its AIF channels [V];
 *           0 at open.  Model: bit 0 set starts one job ("path A") [H],
 *           cleared at the end of the job [H].
 *   +0x038  path B mode (43ABC35E, driver 438DA6D0 -> 438DAC00): the
 *           kick writes +0x100 (mode), the 12-bit coefficient table
 *           +0x104..+0x148, +0x038 = bit 0 | bit 8, then starts one AIF
 *           channel (438DCB78) and never writes +0x020 [V].  Its callback
 *           is the obj+4 slot, which the ISR calls on status bit 12 [V].
 *           Model: a write to +0x038 arms path B [H].
 *   other   job parameters (+0x024..+0x0BC, +0x100..+0x148, descriptor
 *           tables +0x200..+0x27C) read back as written.
 *
 * Job timing [H]: a job ends when the unit's AIF group (GPIO in 0, the
 * group's "done" output) completes after the run write / the +0x038 write,
 * or fallback-us later if no group completion arrives.  The end of a path A
 * job sets status bit 4, of a path B job bit 12.
 *
 * No image data is moved [H]: the SPICA output buffer keeps what it held.
 * The still pipeline that follows (SA JPEG encode, RE_SA_JPEG.md) does not
 * depend on the pixels for its control flow.  The error bit is never set.
 *
 * Device evidence [V]: /proc/interrupts on the real camera counts IRQ 81
 * (liro-81) 790 after use; IRQ 82 0.  Without this model the shutter's
 * SDF pass waits 20 s for flag bit 4 (43A1B196, log 0x7053 sub 0xEE), then
 * the module fails (0x6017 / 0x658) and is retried.
 */

#include "qemu/osdep.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qom/object.h"
#include "trace.h"

#define TYPE_CXD_SPICA "cxd90014-spica"
OBJECT_DECLARE_SIMPLE_TYPE(CxdSpicaState, CXD_SPICA)

#define SP_SIZE     0x1000
#define SP_STATUS   0x010
#define SP_ACK      0x014
#define SP_ENABLE   0x018
#define SP_RUN      0x020
#define SP_BMODE    0x038

#define SP_DONE     0x00000010u     /* path A (+0x020 run) done */
#define SP_DONE_B   0x00001000u     /* path B (+0x038 mode) done */
#define SP_IRQBITS  0x00011010u

struct CxdSpicaState {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    uint32_t r[SP_SIZE / 4];
    uint64_t base;
    uint32_t fallback_us;
    bool running;                   /* path A job in flight */
    bool paired_completion;
    bool b_armed;                   /* path B job in flight */
    uint32_t jobs;
    QEMUTimer *t_fallback;
    qemu_irq irq;
};

#define R(o) (s->r[(o) / 4])

static void sp_update(CxdSpicaState *s)
{
    qemu_set_irq(s->irq, !!(R(SP_STATUS) & R(SP_ENABLE) & SP_IRQBITS));
}

static void sp_end(CxdSpicaState *s, bool fallback)
{
    if (s->running) {
        s->running = false;
        R(SP_RUN) &= ~1u;
        R(SP_STATUS) |= SP_DONE;
    } else if (s->b_armed) {
        s->b_armed = false;
        R(SP_STATUS) |= SP_DONE_B;
    } else {
        return;
    }
    if (!s->running && !s->b_armed) {
        timer_del(s->t_fallback);
    }
    trace_cxd_spica_done((uint32_t)s->base, s->jobs, fallback, R(SP_STATUS),
                         R(SP_ENABLE));
    sp_update(s);
}

static void sp_job(CxdSpicaState *s, int path)
{
    s->jobs++;
    trace_cxd_spica_start((uint32_t)s->base, s->jobs, path, R(0x024),
                          R(0x100), R(SP_BMODE));
    timer_mod(s->t_fallback, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              (int64_t)s->fallback_us * SCALE_US);
}

static void sp_fallback_timer(void *opaque)
{
    sp_end(opaque, true);
}

/* GPIO in 0: the unit's AIF group completed (pulse) */
static void sp_aif_done(void *opaque, int n, int level)
{
    CxdSpicaState *s = opaque;

    if (!level) {
        return;
    }
    if (n == 1) {
        /* Movie path A programs channels 0 and 2, path B programs 1.
         * The group has completed all three before this pulse. */
        if (s->paired_completion && s->running && s->b_armed) {
            sp_end(s, false);
            sp_end(s, false);
        }
        return;
    }
    sp_end(s, false);
}

static uint64_t sp_read(void *opaque, hwaddr off, unsigned size)
{
    CxdSpicaState *s = opaque;
    unsigned sh = (off & 3) * 8;
    uint32_t v = R(off & ~3);

    return size == 4 ? v : (v >> sh) & ((1u << (size * 8)) - 1);
}

static void sp_write(void *opaque, hwaddr off, uint64_t val, unsigned size)
{
    CxdSpicaState *s = opaque;
    hwaddr w = off & ~3;
    unsigned sh = (off & 3) * 8;
    uint32_t m = size == 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1) << sh;
    uint32_t v = (uint32_t)val << sh;

    switch (w) {
    case SP_STATUS:                 /* not written by software */
        return;
    case SP_ACK:
        R(SP_STATUS) &= ~(v & m);
        R(w) = (R(w) & ~m) | (v & m);
        sp_update(s);
        return;
    case SP_ENABLE:
        R(w) = (R(w) & ~m) | (v & m);
        sp_update(s);
        return;
    case SP_RUN:
        R(w) = (R(w) & ~m) | (v & m);
        if ((v & m & 1) && !s->running) {
            s->running = true;
            sp_job(s, 0);
        }
        return;
    case SP_BMODE:
        R(w) = (R(w) & ~m) | (v & m);
        if (!s->b_armed) {
            s->b_armed = true;
            sp_job(s, 1);
        }
        return;
    }
    R(w) = (R(w) & ~m) | (v & m);
}

static const MemoryRegionOps sp_ops = {
    .read = sp_read,
    .write = sp_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

static void sp_reset(DeviceState *dev)
{
    CxdSpicaState *s = CXD_SPICA(dev);

    memset(s->r, 0, sizeof(s->r));
    s->running = s->b_armed = false;
    timer_del(s->t_fallback);
    sp_update(s);
}

static void sp_init(Object *obj)
{
    CxdSpicaState *s = CXD_SPICA(obj);

    memory_region_init_io(&s->mr, obj, &sp_ops, s, "cxd90014-spica", SP_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mr);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    qdev_init_gpio_in(DEVICE(obj), sp_aif_done, 2);
    s->t_fallback = timer_new_ns(QEMU_CLOCK_VIRTUAL, sp_fallback_timer, s);
}

static const Property sp_props[] = {
    DEFINE_PROP_BOOL("paired-completion", CxdSpicaState, paired_completion, false),
    DEFINE_PROP_UINT64("base", CxdSpicaState, base, 0xF3810000), /* log */
    DEFINE_PROP_UINT32("fallback-us", CxdSpicaState, fallback_us, 5000), /* [H] */
};

static void sp_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    device_class_set_legacy_reset(dc, sp_reset);
    device_class_set_props(dc, sp_props);
}

static const TypeInfo sp_info = {
    .name = TYPE_CXD_SPICA,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CxdSpicaState),
    .instance_init = sp_init,
    .class_init = sp_class_init,
};

static void sp_register(void)
{
    type_register_static(&sp_info);
}
type_init(sp_register)
