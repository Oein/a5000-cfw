/*
 * Sony CXD4115-style timer block as found in the CXD90014 (a5000) SoC.
 *
 * Register layout reverse engineered from the a5000 1.10 kernel
 * (cxd90014_timer_early_init / ext_timer_* / cxd4115_read_cycles):
 *
 *   base + 0x100*ch
 *     +0x0  CTRL   bit12 START, bit8 RELOAD-on-match, bit4 ONESHOT(with bit8),
 *                  bit1 IRQ enable, bits[1:0] also prescaler select
 *                  observed values: 0x1031 free-run clocksource (2 MHz),
 *                                   0x1102 periodic tick (1 MHz),
 *                                   0x0112/0x1112 one-shot event (1 MHz)
 *                                   0x1132 hwtimer0..3 (ch5..8): the kernel
 *                                   reads +0xC as its clock and compares
 *                                   expiry against it (hwtimer_intr), so the
 *                                   counter must keep running through a
 *                                   match: bit5 = free-running [hypothesis]
 *     +0x4  CLR    bit0 clear interrupt, bit4 clear counter (kernel writes 0x11)
 *     +0x8  CMP    compare value
 *     +0xC  COUNT  current count (read)
 *
 * Linux IRQ (= GIC ID) of channel n is 153 + n.
 *
 * Status of each semantic is tracked in emulator/docs/HARDWARE.md; anything
 * marked "hypothesis" there must be confirmed on the real camera.
 */

#include "qemu/osdep.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "migration/vmstate.h"
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qom/object.h"
#include "system/runstate.h"
#include "trace.h"

#define TYPE_CXD4115_TIMER "cxd4115-timer"
OBJECT_DECLARE_SIMPLE_TYPE(CXD4115TimerState, CXD4115_TIMER)

#define CXD_NCH 16
#define CXD_BASE_HZ 4000000ULL

#define CTRL_START  (1u << 12)
#define CTRL_RELOAD (1u << 8)
#define CTRL_ONESHT (1u << 4)
#define CTRL_IRQEN  (1u << 1)
#define CTRL_FREE   (1u << 5)   /* keep counting through a match [hypothesis] */

typedef struct CXDChan {
    struct CXD4115TimerState *s;
    int idx;
    uint32_t ctrl;
    uint32_t cmp;
    uint32_t base_count;   /* count at base_ns */
    int64_t base_ns;
    int64_t deadline_ns;   /* virtual time of the next match (timer armed) */
    uint32_t lost;         /* reload matches that found the flag still set */
    uint32_t catchup;      /* of those, still to be re-delivered */
    bool running;
    bool pending;
    QEMUTimer *timer;
    QEMUTimer *slew;       /* catch-up delivery, see cxd_write +0x4 */
    qemu_irq irq;
} CXDChan;

struct CXD4115TimerState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    CXDChan ch[CXD_NCH];
    uint32_t nch;
    bool wdt;          /* watchdog instance: CTRL bit31 = reset on match */
    bool catch_up;     /* re-deliver periodic matches lost to host lateness */
};

static uint64_t chan_hz(CXDChan *c)
{
    return CXD_BASE_HZ >> (c->ctrl & 3);
}

static uint32_t chan_count(CXDChan *c)
{
    if (!c->running) {
        return c->base_count;
    }
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    if (now < c->base_ns) {
        /*
         * QEMU_CLOCK_VIRTUAL went backwards (an accel bug, see
         * icount-common.c): muldiv64 would turn the negative delta into a
         * count ~1271 s ahead.  The hardware counter never runs backwards.
         */
        warn_report_once("cxd4115-timer: virtual clock behind channel %d "
                         "time base by %" PRId64 " ns", c->idx,
                         c->base_ns - now);
        return c->base_count;
    }
    uint64_t ticks = muldiv64(now - c->base_ns, chan_hz(c),
                              NANOSECONDS_PER_SECOND);
    return c->base_count + (uint32_t)ticks;
}

static void chan_update_irq(CXDChan *c)
{
    qemu_set_irq(c->irq, c->pending && (c->ctrl & CTRL_IRQEN));
}

static int64_t chan_period_ns(CXDChan *c)
{
    return MAX(muldiv64(c->cmp, NANOSECONDS_PER_SECOND, chan_hz(c)), 1000);
}

/* catch-up: deliver one lost periodic match (cxd_write +0x4) */
static void chan_slew(void *opaque)
{
    CXDChan *c = opaque;

    if (!c->catchup || !c->running) {
        c->catchup = 0;
        return;
    }
    if (c->pending) {   /* the guest has not taken the last one yet */
        timer_mod(c->slew, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                  chan_period_ns(c) / 4);
        return;
    }
    c->catchup--;
    c->pending = true;
    chan_update_irq(c);
}

/*
 * Arm the QEMU timer for the next match.  The match time is computed from
 * the channel's own time base (base_count at base_ns), not from "now": the
 * counter runs on the 4 MHz bus clock independently of when the model
 * happens to be called, so a late callback must not move later matches.
 * (Before this, a periodic channel re-based itself on the callback time and
 * every late QEMU timer callback stretched the period: the 100 Hz kernel
 * tick ran at 62-76 % of real time under host load, docs/RE/emulator/
 * RE_EMULATOR_FIDELITY.md section 3.)
 */
static void chan_rearm(CXDChan *c)
{
    if (!c->running) {
        timer_del(c->timer);
        return;
    }
    uint32_t delta = c->cmp - c->base_count;   /* wraps naturally */
    if (delta == 0) {
        delta = ((c->ctrl & CTRL_RELOAD) && !(c->ctrl & CTRL_FREE)) ?
                c->cmp : 0xffffffffu;
        if (delta == 0) {
            delta = 1;
        }
    }
    /* first ns at which floor((t - base_ns) * hz / 1e9) reaches delta */
    uint64_t hz = chan_hz(c);
    int64_t ns = ((uint64_t)delta * NANOSECONDS_PER_SECOND + hz - 1) / hz;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    c->deadline_ns = c->base_ns + MAX(ns, 1);
    if (c->deadline_ns <= now) {
        /*
         * The counter is already past the compare value (compare written
         * behind the count, or a free-running hwtimer channel right after
         * its match): the next match comes only after the 32-bit wrap.
         * hwtimer_on() checks for exactly this case.
         */
        uint32_t d2 = c->cmp - chan_count(c);
        if (d2 == 0) {
            d2 = ((c->ctrl & CTRL_RELOAD) && !(c->ctrl & CTRL_FREE)) ?
                 c->cmp : 0xffffffffu;
        }
        c->deadline_ns = now + MAX((int64_t)(((uint64_t)MAX(d2, 1) *
                                   NANOSECONDS_PER_SECOND + hz - 1) / hz), 1);
    }
    timer_mod(c->timer, c->deadline_ns);
}

static void chan_tick(void *opaque)
{
    CXDChan *c = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t match = c->deadline_ns;

    trace_cxd4115_fire(c->idx, c->ctrl, now - match);
    if (c->pending && (c->ctrl & CTRL_RELOAD)) {
        c->lost++;     /* flag still set: the hardware merges the match */
        c->catchup++;
    }
    c->pending = true;
    if (c->s->wdt && (c->ctrl & (1u << 31))) {
        /* rare and decisive: always reported (a guest that stopped
         * feeding it, e.g. a livelock with interrupts off).  Not when a
         * reset is already pending: after cxd90014_reset's sysctl +0x44
         * write the vCPU spins in its `b .` until the main loop resets,
         * and the expiry in that window is the same reset, not a hang. */
        if (!qemu_reset_requested_get()) {
            warn_report("cxd4115-wdt: watchdog expired, SoC reset");
            qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET);
        }
        c->running = false;
        return;
    }
    if ((c->ctrl & CTRL_RELOAD) && !(c->ctrl & CTRL_FREE)) {
        /* the counter restarted from 0 at the match, not at this callback */
        c->base_count = 0;
        c->base_ns = match;
        if (c->ctrl & CTRL_ONESHT) {
            /*
             * A one-shot match ends the run and clears START: av-cam's
             * timer setup (439193f4 / 4391944e) refuses a channel whose
             * START reads 1 (-3 "busy") and nothing in its ISR clears it
             * (docs/RE/emulator/RE_LENS_EMOUNT.md §9.1: lens handshake ch10, imager
             * power wait ch11).
             */
            c->running = false;
            c->ctrl &= ~CTRL_START;
        } else {
            /*
             * Callback later than a whole period (host scheduling): the
             * matches in between happened with the flag still set, so the
             * hardware merged them.  Keep the counter phase.
             */
            int64_t period = ((uint64_t)(c->cmp ? c->cmp : 1) *
                              NANOSECONDS_PER_SECOND + chan_hz(c) - 1) /
                             chan_hz(c);
            if (now - c->base_ns >= period) {
                int64_t k = (now - c->base_ns) / period;
                c->base_ns += k * period;
                c->lost += k;
                c->catchup += k;
            }
        }
    }
    chan_update_irq(c);
    chan_rearm(c);
}

static void chan_set_ctrl(CXDChan *c, uint32_t v)
{
    uint32_t cnt = chan_count(c);
    c->catchup = 0;
    c->ctrl = v;
    c->base_count = cnt;
    c->base_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    c->running = !!(v & CTRL_START);
    chan_update_irq(c);
    chan_rearm(c);
}

/*
 * The hardware ends a one-shot at the match: START reads 0 and the flag is
 * set from then on.  The QEMU timer callback can run later than that (host
 * load), and a guest that reads CTRL in between would still see a busy
 * channel.  av-cam's setup and start (439193b0 / 43919404) then return -3,
 * which the channel 10 wrapper 43ae2088 drops, so the arm is lost.  Take an
 * overdue match before the guest looks (docs/RE/emulator/RE_LENS_EMOUNT.md).
 */
static void chan_sync_oneshot(CXDChan *c)
{
    const uint32_t mode = CTRL_RELOAD | CTRL_ONESHT;

    if (c->running && (c->ctrl & mode) == mode && !(c->ctrl & CTRL_FREE) &&
        timer_pending(c->timer) &&
        qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) >= c->deadline_ns) {
        timer_del(c->timer);
        chan_tick(c);
    }
}

static uint64_t cxd_read(void *opaque, hwaddr off, unsigned size)
{
    CXD4115TimerState *s = opaque;
    int n = off >> 8;
    if (n >= s->nch) {
        qemu_log_mask(LOG_UNIMP, "cxd4115: read 0x%" HWADDR_PRIx "\n", off);
        return 0;
    }
    CXDChan *c = &s->ch[n];
    chan_sync_oneshot(c);
    switch (off & 0xff) {
    case 0x0: return c->ctrl;
    case 0x4: return c->pending;
    case 0x8: return c->cmp;
    case 0xc: return chan_count(c);
    default:
        qemu_log_mask(LOG_UNIMP, "cxd4115: read 0x%" HWADDR_PRIx "\n", off);
        return 0;
    }
}

static void cxd_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    CXD4115TimerState *s = opaque;
    int n = off >> 8;
    if (n >= s->nch) {
        qemu_log_mask(LOG_UNIMP, "cxd4115: write 0x%" HWADDR_PRIx
                      " = 0x%" PRIx64 "\n", off, v);
        return;
    }
    CXDChan *c = &s->ch[n];
    trace_cxd4115_write(n, off & 0xff, v);
    switch (off & 0xff) {
    case 0x0:
        chan_set_ctrl(c, v);
        break;
    case 0x4:
        if (v & 1) {
            c->pending = false;
            /*
             * catch-up: a periodic match that the guest could not see
             * because the QEMU timer ran late (host scheduling, BQL) is
             * delivered right after the acknowledge, so a tick-counting
             * kernel (jiffies, 100 Hz ext timer) keeps real time.  A late
             * callback of a whole period cannot happen on hardware, which
             * is why the merge above is not the hardware behaviour to keep
             * here.  They are slewed in at 4x the tick rate (QEMU's
             * LOST_TICK_POLICY_SLEW idea), bounded to 2 s of 100 Hz ticks;
             * a back-to-back burst starved the UI.  Never happens with
             * icount (timers fire exactly).  Property catch-up=off restores
             * plain merging.  docs/RE/emulator/RE_EMULATOR_FIDELITY.md
             * section 3.
             */
            if (c->catchup && s->catch_up && (c->ctrl & CTRL_RELOAD) &&
                !(c->ctrl & (CTRL_FREE | CTRL_ONESHT)) && c->running) {
                /* slew: one extra match per quarter period, not a burst */
                c->catchup = MIN(c->catchup, 200);
                if (!timer_pending(c->slew)) {
                    timer_mod(c->slew, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                              chan_period_ns(c) / 4);
                }
            } else {
                c->catchup = 0;
            }
        }
        if (v & 0x10) {
            c->base_count = 0;
            c->base_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
            chan_rearm(c);
        }
        chan_update_irq(c);
        break;
    case 0x8:
        c->cmp = v;
        chan_rearm(c);
        break;
    default:
        qemu_log_mask(LOG_UNIMP, "cxd4115: write 0x%" HWADDR_PRIx
                      " = 0x%" PRIx64 "\n", off, v);
    }
}

static const MemoryRegionOps cxd_ops = {
    .read = cxd_read,
    .write = cxd_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void cxd_reset(DeviceState *dev)
{
    CXD4115TimerState *s = CXD4115_TIMER(dev);
    for (int i = 0; i < CXD_NCH; i++) {
        CXDChan *c = &s->ch[i];
        timer_del(c->timer);
        timer_del(c->slew);
        c->ctrl = c->cmp = c->base_count = 0;
        c->running = c->pending = false;
        c->base_ns = c->deadline_ns = 0;
        c->lost = c->catchup = 0;
    }
}

static void cxd_init(Object *obj)
{
    CXD4115TimerState *s = CXD4115_TIMER(obj);
    memory_region_init_io(&s->iomem, obj, &cxd_ops, s, "cxd4115-timer",
                          0x1000);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    for (int i = 0; i < CXD_NCH; i++) {
        s->ch[i].s = s;
        s->ch[i].idx = i;
        s->ch[i].timer = timer_new_ns(QEMU_CLOCK_VIRTUAL, chan_tick, &s->ch[i]);
        s->ch[i].slew = timer_new_ns(QEMU_CLOCK_VIRTUAL, chan_slew, &s->ch[i]);
        sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->ch[i].irq);
    }
}

static const Property cxd_props[] = {
    DEFINE_PROP_UINT32("num-channels", CXD4115TimerState, nch, CXD_NCH),
    DEFINE_PROP_BOOL("watchdog", CXD4115TimerState, wdt, false),
    DEFINE_PROP_BOOL("catch-up", CXD4115TimerState, catch_up, true),
};

static void cxd_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    device_class_set_legacy_reset(dc, cxd_reset);
    device_class_set_props(dc, cxd_props);
}

static const TypeInfo cxd_info = {
    .name = TYPE_CXD4115_TIMER,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CXD4115TimerState),
    .instance_init = cxd_init,
    .class_init = cxd_class_init,
};

static void cxd_register(void)
{
    type_register_static(&cxd_info);
}
type_init(cxd_register)
