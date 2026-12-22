/*
 * Sony CXD90014 "BOSS" memory-to-memory DMA controller (a5000).
 *
 * Two units (UDIF dmac_ch0-3 @ PA 0xF0000000, dmac_ch4-7 @ 0xF0010000),
 * four channels each, GIC IRQ 189 + ch.  Layout from dmac.ko
 * (boss_lld_get_base_addr_dmac_ch, boss_hw_dmac_start_wait/_transfer,
 * boss_hw_dmac_process, boss_hw_dmac_unit_enable):
 *
 *   unit +0x00               XDACS: bit28 unit enable, bit24 round-robin
 *                            (dmac.ko writes 0x11000000 for pri_mode 1,
 *                            0x10000000 for pri_mode 0; both enable)
 *   ch   +0x10 + 0x30*(ch%4)
 *     +0x00..+0x14  first descriptor: {len-1, src, dst, cfg, cfg, next|1}
 *     +0x18         XDDES start/config -> go; 0 = shutdown.  Written
 *                   0x11108003 by every chained user (nand.ko, /dev/dmac,
 *                   the async path; decimal 286294019 in the decompiles)
 *                   and 0x11100003 by ldec.ko (single item, XDDCC = 0):
 *                   bit15 is the only difference [inferred: link-list
 *                   enable]; bit13 is never set
 *     +0x1C         XDDPC (dmac.ko writes 0x11 before start)
 *     +0x20         XDDSD status: low nibble 8 = done OK; written 0 to ack
 *
 * In-memory descriptors (32 B, built by nand.ko muminlzp_request):
 *   {len-1 (0xFFFFFFFF = empty), src phys, dst phys, cfg, cfg,
 *    next phys | 1 (bit0 = another descriptor follows), -, -}
 * cfg (0x30F00) is treated as plain incrementing byte copy [hypothesis].
 *
 * Default: transfers complete inside the XDDES write and every chain is
 * followed through XDDCC bit0.  Experiment properties (all off by default,
 * docs/RE/binaries/0035 section 10):
 *   delay-us=N     complete N us of virtual time after the start (the copy
 *                  happens at completion); XDDES = 0 while busy aborts
 *   chain-mask=M   follow XDDCC only when XDDES & M (0x8000 = bit15
 *                  keeps every observed chain; 0x2000 breaks nand.ko)
 *   drop-ch=C, drop-nth=N  the N-th start on global channel C never
 *                  completes (no copy, no status, no IRQ); with
 *                  drop-after-ms=T instead the first start on C at or after
 *                  T ms of virtual time
 */

#include "qemu/osdep.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qom/object.h"
#include "system/address-spaces.h"
#include "trace.h"

#define TYPE_CXD_DMAC "cxd90014-dmac"
OBJECT_DECLARE_SIMPLE_TYPE(CXDDmacState, CXD_DMAC)

#define NCH 4

typedef struct CXDDmacChan {
    struct CXDDmacState *s;
    int c;
    bool busy;
    uint32_t starts;
    QEMUTimer *timer;
} CXDDmacChan;

struct CXDDmacState {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    uint32_t enable;
    uint32_t ch[NCH][12];
    qemu_irq irq[NCH];
    CXDDmacChan chan[NCH];
    uint32_t delay_us;
    uint32_t chain_mask;
    int32_t drop_ch;
    uint32_t drop_nth;
    uint32_t drop_after_ms;
    bool dropped;
};

static uint32_t g32(hwaddr pa)
{
    return address_space_ldl_le(&address_space_memory, pa,
                                MEMTXATTRS_UNSPECIFIED, NULL);
}

/* global channel number 0..7 (unit 1 is mapped at 0xF0010000) */
static int gch(CXDDmacState *s, int c)
{
    return ((s->mr.addr >> 16) & 1) * NCH + c;
}

static void copy_one(uint32_t lenm1, uint32_t src, uint32_t dst)
{
    if (lenm1 == 0xFFFFFFFF) {
        return;
    }
    uint32_t len = lenm1 + 1;
    g_autofree uint8_t *buf = g_malloc(len);
    address_space_read(&address_space_memory, src, MEMTXATTRS_UNSPECIFIED,
                       buf, len);
    address_space_write(&address_space_memory, dst, MEMTXATTRS_UNSPECIFIED,
                        buf, len);
}

static void run_chain(CXDDmacState *s, int c)
{
    uint32_t *r = s->ch[c];
    uint32_t n = 0;
    copy_one(r[0], r[1], r[2]);
    uint32_t next = r[5];
    if ((next & 1) && s->chain_mask && !(r[6] & s->chain_mask)) {
        trace_cxd_dmac_nochain(gch(s, c), next, r[6], s->chain_mask);
        next = 0;
    }
    while ((next & 1) && n++ < 65536) {
        hwaddr d = next & ~1u;
        uint32_t sac = g32(d + 12), dac = g32(d + 16);
        if (sac != r[3] || dac != r[4]) {
            trace_cxd_dmac_item_cfg(gch(s, c), n, sac, dac);
        }
        copy_one(g32(d), g32(d + 4), g32(d + 8));
        next = g32(d + 20);
    }
    trace_cxd_dmac_done(gch(s, c), n + 1);
    r[8] = 8;                       /* status: done OK */
    qemu_set_irq(s->irq[c], 1);
}

static void dmac_timer(void *opaque)
{
    CXDDmacChan *ch = opaque;
    ch->busy = false;
    run_chain(ch->s, ch->c);
}

static void dmac_start(CXDDmacState *s, int c)
{
    CXDDmacChan *ch = &s->chan[c];
    uint32_t *r = s->ch[c];

    if (ch->busy) {
        /* the driver never restarts a running channel (per-channel mutex,
         * one queued async request at a time); abandon the old one */
        qemu_log_mask(LOG_GUEST_ERROR, "cxd-dmac: ch%d restarted while busy\n",
                      gch(s, c));
        timer_del(ch->timer);
        ch->busy = false;
    }
    ch->starts++;
    trace_cxd_dmac_start(gch(s, c), ch->starts, r[0], r[1], r[2], r[3], r[4],
                         r[5], r[6], r[7]);
    if (gch(s, c) == s->drop_ch && !s->dropped &&
        ((s->drop_nth && ch->starts == s->drop_nth) ||
         (s->drop_after_ms &&
          qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) >= s->drop_after_ms))) {
        s->dropped = true;
        trace_cxd_dmac_drop(gch(s, c), ch->starts);
        return;                     /* never completes */
    }
    if (s->delay_us) {
        ch->busy = true;
        timer_mod(ch->timer, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  (int64_t)s->delay_us * SCALE_US);
        return;
    }
    run_chain(s, c);
}

static uint64_t dmac_read(void *opaque, hwaddr off, unsigned size)
{
    CXDDmacState *s = opaque;
    if (off == 0) {
        return s->enable;
    }
    if (off >= 0x10 && off < 0x10 + 0x30 * NCH) {
        hwaddr o = off - 0x10;
        return s->ch[o / 0x30][(o % 0x30) / 4];
    }
    qemu_log_mask(LOG_UNIMP, "cxd-dmac: rd 0x%" HWADDR_PRIx "\n", off);
    return 0;
}

static void dmac_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    CXDDmacState *s = opaque;
    if (off == 0) {
        s->enable = v;
        trace_cxd_dmac_xdacs((s->mr.addr >> 16) & 1, v);
        return;
    }
    if (off >= 0x10 && off < 0x10 + 0x30 * NCH) {
        hwaddr o = off - 0x10;
        int c = o / 0x30, reg = (o % 0x30) / 4;
        s->ch[c][reg] = v;
        if (reg == 6 && v) {        /* start */
            dmac_start(s, c);
        } else if (reg == 6 && s->chan[c].busy) {   /* XDDES = 0: abort */
            trace_cxd_dmac_abort(gch(s, c));
            timer_del(s->chan[c].timer);
            s->chan[c].busy = false;
        } else if (reg == 8 && v == 0) {
            qemu_set_irq(s->irq[c], 0);
        }
        return;
    }
    qemu_log_mask(LOG_UNIMP, "cxd-dmac: wr 0x%" HWADDR_PRIx " = 0x%"
                  PRIx64 "\n", off, v);
}

static const MemoryRegionOps dmac_ops = {
    .read = dmac_read, .write = dmac_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void dmac_reset(DeviceState *dev)
{
    CXDDmacState *s = CXD_DMAC(dev);
    s->enable = 0;
    memset(s->ch, 0, sizeof(s->ch));
    for (int i = 0; i < NCH; i++) {
        timer_del(s->chan[i].timer);
        s->chan[i].busy = false;
        s->chan[i].starts = 0;
    }
}

static void dmac_init(Object *obj)
{
    CXDDmacState *s = CXD_DMAC(obj);
    memory_region_init_io(&s->mr, obj, &dmac_ops, s, "cxd-dmac", 0x10000);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mr);
    for (int i = 0; i < NCH; i++) {
        sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq[i]);
        s->chan[i].s = s;
        s->chan[i].c = i;
        s->chan[i].timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, dmac_timer,
                                        &s->chan[i]);
    }
}

static const Property dmac_props[] = {
    DEFINE_PROP_UINT32("delay-us", CXDDmacState, delay_us, 0),
    DEFINE_PROP_UINT32("chain-mask", CXDDmacState, chain_mask, 0),
    DEFINE_PROP_INT32("drop-ch", CXDDmacState, drop_ch, -1),
    DEFINE_PROP_UINT32("drop-nth", CXDDmacState, drop_nth, 0),
    DEFINE_PROP_UINT32("drop-after-ms", CXDDmacState, drop_after_ms, 0),
};

static void dmac_class_init(ObjectClass *klass, const void *data)
{
    device_class_set_legacy_reset(DEVICE_CLASS(klass), dmac_reset);
    device_class_set_props(DEVICE_CLASS(klass), dmac_props);
}

static const TypeInfo dmac_info = {
    .name = TYPE_CXD_DMAC,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CXDDmacState),
    .instance_init = dmac_init,
    .class_init = dmac_class_init,
};

static void dmac_register(void)
{
    type_register_static(&dmac_info);
}
type_init(dmac_register)
