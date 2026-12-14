/*
 * CXD90014 SA DSP core, "null SA" model (a5000, fw 1.10).
 *
 * Spec: docs/RE/emulator/RE_SA_DSP.md §5 (context: RE_LIVEVIEW_REQUEST.md §3-§4,
 * RE_SD_MEDIA_SERVICE.md §3.3 / §7.2).  Addresses below are av-cam.bin
 * VAs (load address 0x43541000).
 *
 * Four instances, one per core (av-cam accessors 43923E74..43924660):
 *   core 0  0xF34A0000  IRQ A/B/C = GIC 51 / 52 / 53  ID "ZMA0V1.0SA5_V1.0"
 *   core 1  0xF34B0000  IRQ A/B/C = GIC 54 / 55 / 56  ID "ZMA1V1.0SA5_V1.0"
 *   core 2  0xF34C0000  IRQ A/B/C = GIC 61 / 62 / 63  ID "SA0_V1.0SA5_V1.0"
 *   core 3  0xF35C0000  IRQ A/B/C = GIC 64 / 65 / 66  ID "SA1_V1.0SA5_V1.0"
 * Region size 0x1000 (hypothesis: the highest offset av-cam uses is +0x22C).
 * The clock/reset block 0xF3400000 stays on the catch-all register file and
 * does not gate this model (RE_SA_DSP §5.1, [?] which register gates).
 *
 * Registers (per core):
 *   +0x000         RW latch, bit0 = run enable (43923E74)
 *   +0x004         RW latch, bit0 = GO (43923EE0).  Writing bit0 = 1 while
 *                  +0x000 bit0 = 1 starts a "function" (below).  Bit0 reads
 *                  1 while running and 0 after completion (hypothesis: the
 *                  read site 43923EAC was not traced; 0 after completion is
 *                  the safe choice, RE_SA_DSP §5.2)
 *   +0x008 +0x00C  RW latches (+0x008 = 0x80000000 for DRAM programs,
 *   +0x01C +0x030  43923F18; +0x030 = program entry PA, 43924070)
 *   +0x084 +0x088  read 0 (only printed with the result, 439240A0/D4)
 *   +0x0F0..+0x0FF read-only 16-byte core ID, compared at task-44 init
 *                  (4391B334); 4 little-endian words of the ASCII string
 *   +0x100/140/200 source A/B/C status byte: read 0 (ISR 4391A4C4 copies it
 *                  into the event)
 *   +0x104/144/204 source A/B/C interrupt factor (byte).  Write = clear the
 *                  written bits (W1C): the ISR writes back the value it read,
 *                  the arm step 43925FB4 writes 0xFF.  The 0xFF must not read
 *                  back, or the 0x41 result carries int_fact 0xFF and ZIT
 *                  rejects it (RE_SA_DSP §5.2 pitfall)
 *   +0x108/148/208 source A/B/C factor enable mask (byte), RW latch.  Arming
 *                  writes 0xFF, the ISR writes 0 (43924214)
 *   +0x110..+0x11C, +0x150..+0x15C, +0x210..+0x21C
 *                  host->SA mailboxes A/B/C, RW latches (43924284)
 *   +0x120..+0x12C, +0x160..+0x16C, +0x220..+0x22C
 *                  SA->host mailboxes A/B/C: read 0 (copied into the 0x41
 *                  result by 43AC864E, only printed on error)
 *   anything else  RW latch + LOG_UNIMP
 * IRQ line X = (factor_X & mask_X & 0xFF) != 0, level (RE_SA_DSP §1.3).
 *
 * Start behaviour (HLE, AI_WORKFLOW §1.5: the SA program ISA is unknown):
 * a GO write logs the entry PA, +0x008 and the source-A host->SA mailbox
 * (trace event cxd_sa_start plus a LOG_UNIMP line, so later SA clients can
 * be identified), then arms a one-shot timer.  The completion cannot happen
 * inside the MMIO write: the ISR posts to SA manager task 44, which is the
 * task doing the write.  On expiry factor A |= 0x01 ("finished": int_fact 1,
 * SDF WrapSaCalcBase 436532D0, ZIT 4398EA3C) and GO bit0 clears.  +0x000 is
 * left as written (hypothesis, RE_SA_DSP §5.3 [?]).  Sources B and C are
 * wired but never raised.  The model never reads or writes guest RAM: every
 * result message is built by av-cam (4391D3BC).  Exception: the ZIMA
 * command doorbell HLE below (+0x00C), which completes JPEG driver commands
 * and writes their output and report into guest RAM [H].
 *
 * Open questions (RE_SA_DSP §7): real run time (the 100 us default is a
 * placeholder), semantics of +0x004 read-back, +0x008/+0x00C/+0x01C,
 * +0x084/+0x088 and the status bytes; which clients use sources B/C.
 */

#include "qemu/osdep.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "qapi/error.h"
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/units.h"
#include <math.h>
#include "qom/object.h"
#include "exec/cpu-common.h"      /* cpu_physical_memory_read (buffer observation) */
#include "trace.h"

/*
 * Buffer observation (1:1 request/response strategy, docs/RE/subsystems/0005).
 * The SA start mailbox words cha_mbx0..3 are DDR-base-relative offsets: the real
 * PA = prog_base(+0x008, =0x80000000) + cha_mbxN (subsystems/0005 §3.3).  This
 * lets the model READ the guest's engine buffers (carve-out 0x8C800000..0xA0000000)
 * so the engine's requests can be observed with their data, the prerequisite for a
 * functional/replay model (subsystems/0004 §3).  Read-only; logging only.
 */
#define A5K_DDR_BASE 0x80000000ULL
#define A5K_SA_OBS_SUM 0x1000     /* bytes to checksum per buffer (bounded) */

#define TYPE_CXD_SA "cxd90014-sa"
OBJECT_DECLARE_SIMPLE_TYPE(CxdSaState, CXD_SA)

#define SA_SIZE     0x1000
#define SA_NSRC     3               /* sources A, B, C */
#define SA_IDLEN    16

#define SA_RUN      0x000
#define SA_GO       0x004
#define SA_PROG     0x008
#define SA_ENTRY    0x030
#define SA_ID       0x0F0
#define SA_MBOX_A   0x110

/* per-source register block: A = +0x100, B = +0x140, C = +0x200 */
static const hwaddr sa_src_base[SA_NSRC] = { 0x100, 0x140, 0x200 };

struct CxdSaState {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    QEMUTimer *done;
    qemu_irq irq[SA_NSRC];

    uint32_t r[SA_SIZE / 4];        /* latches */
    uint8_t factor[SA_NSRC];
    uint8_t mask[SA_NSRC];
    bool running;
    uint32_t starts;
    QEMUTimer *zj_t[SA_NSRC];       /* ZIMA command doorbell HLE */
    bool zj_busy[SA_NSRC];
    uint8_t zj_hdr[0x400];          /* last JPEG header found (ZJ_HDR_WIN) */
    uint32_t zj_hdr_len;

    /* properties */
    uint32_t index;
    uint64_t base;                  /* log only */
    char *core_id;
    uint32_t delay_us;
    uint8_t id[SA_IDLEN];
};

#define R(o) (s->r[(o) / 4])

static void sa_update(CxdSaState *s)
{
    for (int i = 0; i < SA_NSRC; i++) {
        qemu_set_irq(s->irq[i], (s->factor[i] & s->mask[i]) != 0);
    }
}

/* Classify a word offset: source index and register within it, or -1. */
static int sa_src_reg(hwaddr w, hwaddr *reg)
{
    for (int i = 0; i < SA_NSRC; i++) {
        if (w >= sa_src_base[i] && w < sa_src_base[i] + 0x30) {
            *reg = w - sa_src_base[i];
            return i;
        }
    }
    return -1;
}

static void sa_done(void *opaque)
{
    CxdSaState *s = opaque;

    s->running = false;
    R(SA_GO) &= ~1u;
    /*
     * Source A: "finished" = 0x01 for function jobs (arm 43925FB4..: mask
     * 0xFF).  The install/boot-type arm 43925E44 (core state 1, also
     * 43925E68.. for cores 1-3) enables only bit 7 (mask 0x80) and its
     * event handler (43925888 case state 1) does not test the factor, so
     * the model raises bit 7 for it.  hypothesis: bit 7 = program-ready;
     * the real factor value of that job is not known.
     */
    s->factor[0] |= (s->mask[0] & 0x81) == 0x80 ? 0x80 : 0x01;
    trace_cxd_sa_done(s->index, s->factor[0], s->mask[0]);
    sa_update(s);
}

/* Observe a mailbox-referenced engine buffer: resolve PA = base + off, read a
 * sample + checksum from guest RAM, and log.  base = prog-base reg if set, else the
 * DDR base.  off==0 means "unused" (skip). */
static void sa_observe_buf(CxdSaState *s, const char *tag, uint32_t off)
{
    if (off == 0) {
        return;
    }
    uint64_t base = R(SA_PROG) ? R(SA_PROG) : A5K_DDR_BASE;
    uint64_t pa = base + off;
    uint8_t head[16];
    cpu_physical_memory_read(pa, head, sizeof head);
    uint32_t sum = 0;
    for (unsigned i = 0; i < A5K_SA_OBS_SUM; i += 4) {
        uint8_t w[4];
        cpu_physical_memory_read(pa + i, w, 4);
        sum += (uint32_t)w[0] | w[1] << 8 | w[2] << 16 | (uint32_t)w[3] << 24;
    }
    qemu_log_mask(LOG_UNIMP,
        "cxd90014-sa%u: %s off 0x%08x -> PA 0x%09" PRIx64
        " head %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x"
        " sum[0x%x]=0x%08x\n", s->index, tag, off, pa,
        head[0], head[1], head[2], head[3], head[4], head[5], head[6], head[7],
        head[8], head[9], head[10], head[11], head[12], head[13], head[14],
        head[15], A5K_SA_OBS_SUM, sum);
}

static uint32_t sa_rd32(uint64_t pa)
{
    uint8_t w[4];
    cpu_physical_memory_read(pa, w, 4);
    return (uint32_t)w[0] | w[1] << 8 | w[2] << 16 | (uint32_t)w[3] << 24;
}

/* --- recovered ARM-side compute model (docs/RE/imaging/0011) -----------------
 * Kept byte-identical to packages/emulator/tools/sa_procmodel/ (that standalone
 * copy carries the 31-check headless self-test; keep the two in sync).  Embedded
 * here rather than linked because the QEMU meson.build lives in the gitignored
 * qemu/ tree and would not persist through the overlay. */
static int32_t sa_pm_round_div(int32_t a, int32_t b)
{
    int neg = 0;
    if (b == 0) {
        return 0;
    }
    if (b < 0) { b = -b; a = -a; }
    if (a < 0) { neg = 1; a = -a; }
    int32_t q = (a + b / 2) / b;
    return neg ? -q : q;
}

/* SHD::CalcLensShdGainAdj @0x4387d9b4: gain = round(interp_val*base/255) */
static int32_t sa_pm_lensshd_gain(int32_t interp_val, int32_t base_ch)
{
    return sa_pm_round_div(interp_val * base_ch, 255);
}

/* FUN_43825b1c kernel B: 8-exp/8-mant mini-float decode, lin=(1<<e)*(m+256) */
static uint64_t sa_pm_minifloat_decode(uint16_t v)
{
    uint32_t e = (v >> 8) & 0xff;
    uint32_t m = (v & 0xff) + 0x100;
    return ((uint64_t)1u << e) * m;
}

/* Decode the nested SA request, grounded in confirmed RE (subsystems/0005 §3.4 and
 * the ARM-side assembler docs/RE/imaging/0011 §5.1):
 *   cha_mbx1 -> param block { u32 flag; u32 rsv; u32 size; u32 ptr; }
 *   cha_mbx0 -> descriptor list { u32 self; u32 ptr[]... } (scatter list)
 * This is the "decode request" half of the functional model: it names the request
 * fields the ARM side built.  It does NOT process pixels - that transform lives in
 * the SA DSP microcode (opaque; imaging/0008 §3.1), so a true 1:1 output needs the
 * recovered parameter formulas fed to a replay/compute model, tracked separately.
 * That compute model is implemented and unit-tested headless in
 * ../../../tools/sa_procmodel/ (the recovered ARM-side formulas, docs/RE/imaging/0011);
 * wiring decoded param values through it is the next step toward functional output. */
static void sa_decode_request(CxdSaState *s)
{
    uint64_t base = R(SA_PROG) ? R(SA_PROG) : A5K_DDR_BASE;
    uint32_t mbx1 = R(SA_MBOX_A + 4);
    uint32_t mbx0 = R(SA_MBOX_A);

    if (mbx1) {
        uint64_t pa = base + mbx1;
        uint32_t flag = sa_rd32(pa), rsv = sa_rd32(pa + 4);
        uint32_t size = sa_rd32(pa + 8), ptr = sa_rd32(pa + 12);
        qemu_log_mask(LOG_UNIMP,
            "cxd90014-sa%u: request param-block @PA 0x%09" PRIx64
            " { flag=0x%x rsv=0x%x size=0x%x ptr=0x%08x }\n",
            s->index, pa, flag, rsv, size, ptr);
        /* Compute-model probe: run the recovered ARM-side formulas on the live
         * decoded param words.  This exercises the compute model inside the
         * emulator path (not pixels - those are opaque DSP).  The field->input
         * mapping is PROVISIONAL (confirming it needs a device param capture,
         * M5); the arithmetic itself is the verified sa_procmodel.  Logged so a
         * trace shows the model running on real request data. */
        if (ptr) {
            uint32_t cal = sa_rd32(base + ptr); /* first cal word the ARM wrote */
            int32_t gain = sa_pm_lensshd_gain((int32_t)(cal & 0xff),
                                              (int32_t)((cal >> 8) & 0xff));
            uint64_t lin = sa_pm_minifloat_decode((uint16_t)(cal >> 16));
            qemu_log_mask(LOG_UNIMP,
                "cxd90014-sa%u: [procmodel] cal0=0x%08x -> lensshd_gain=%d "
                "minifloat=%" PRIu64 " (field map provisional)\n",
                s->index, cal, gain, lin);
        }
    }
    if (mbx0) {
        uint64_t pa = base + mbx0;
        qemu_log_mask(LOG_UNIMP,
            "cxd90014-sa%u: request descriptor @PA 0x%09" PRIx64
            " self=0x%08x p0=0x%08x p1=0x%08x p2=0x%08x\n",
            s->index, pa, sa_rd32(pa), sa_rd32(pa + 4),
            sa_rd32(pa + 8), sa_rd32(pa + 12));
    }
}

static void sa_start(CxdSaState *s)
{
    s->starts++;
    trace_cxd_sa_start(s->index, s->starts, R(SA_ENTRY), R(SA_PROG),
                       R(SA_MBOX_A), R(SA_MBOX_A + 4), R(SA_MBOX_A + 8),
                       R(SA_MBOX_A + 12));
    /* observe the referenced engine buffers (read-only, subsystems/0005) */
    sa_observe_buf(s, "cha_mbx0", R(SA_MBOX_A));
    sa_observe_buf(s, "cha_mbx1", R(SA_MBOX_A + 4));
    sa_observe_buf(s, "cha_mbx2", R(SA_MBOX_A + 8));
    sa_observe_buf(s, "cha_mbx3", R(SA_MBOX_A + 12));
    sa_decode_request(s);
    qemu_log_mask(LOG_UNIMP, "cxd90014-sa%u: start #%u entry 0x%08x "
                  "+0x008 0x%08x mbox %08x %08x %08x %08x (null SA: "
                  "completes with factor A 0x01, no data)\n",
                  s->index, s->starts, R(SA_ENTRY), R(SA_PROG),
                  R(SA_MBOX_A), R(SA_MBOX_A + 4), R(SA_MBOX_A + 8),
                  R(SA_MBOX_A + 12));
    s->running = true;
    timer_mod(s->done, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              (int64_t)s->delay_us * SCALE_US);
}

static uint32_t sa_read_word(CxdSaState *s, hwaddr w)
{
    hwaddr reg;
    int src;

    switch (w) {
    case SA_RUN:
    case SA_GO:
    case SA_PROG:
    case 0x00C:
    case 0x01C:
    case SA_ENTRY:
        return R(w);
    case 0x084:
    case 0x088:
        return 0;
    case SA_ID ... SA_ID + 0xC:
        return ldl_le_p(&s->id[w - SA_ID]);
    }
    src = sa_src_reg(w, &reg);
    if (src >= 0) {
        switch (reg) {
        case 0x00:                  /* status byte */
            return 0;
        case 0x04:
            return s->factor[src];
        case 0x08:
            return s->mask[src];
        case 0x10 ... 0x1C:         /* host->SA mailbox */
            return R(w);
        case 0x20 ... 0x2C:         /* SA->host mailbox */
            return 0;
        }
    }
    qemu_log_mask(LOG_UNIMP, "cxd90014-sa%u: rd 0x%08" HWADDR_PRIx
                  " -> 0x%x\n", s->index, s->base + w, R(w));
    return R(w);
}

/* --- ZIMA command doorbell + JPEG codec HLE [H] ---------------------------
 * HLE: the SA programs (sa_jpeg_enc / sa_jpeg_dec, Sony DSP code) cannot be
 * run, so the model performs the JPEG driver's commands itself.  Protocol
 * from av-cam 1.10 (docs/RE/emulator/RE_SA_JPEG.md), all addresses av-cam VAs:
 *   - after the ZIMA core boot (state-1 job, factor 0x80) the driver
 *     (dispatch 439262BC / 43926190) never writes GO again; it writes the
 *     command to a host->SA mailbox and rings a doorbell byte at +0x00C:
 *       channel A: +0x110 = seq << 24 | type << 8, +0x114 = command buffer,
 *                  +0x00C byte 0 = 1, completion on source A;
 *       channel B: +0x150 / +0x154, +0x00C byte 2 = 1, source B;
 *       channel C: +0x210 / +0x214, +0x00C byte 0 = 2, source C (sort).
 *   - the completion is any factor bit on that source (state 2 handler
 *     43925A00); the callbacks only read the report ("rpt", 16 bytes:
 *     +4 status 1 = OK, +8 bytes written from the output base).
 * Command buffers and the rpt are bus addresses (bus 0x0xxxxxxx-0x1xxxxxxx =
 * PA 0x8xxxxxxx-0x9xxxxxxx).  What the model does per command type:
 *   0x14 / 0x16 encode: writes a baseline JPEG scan that matches the header
 *        the CPU already put in front of the output (DQT/DHT/SOF0/SOS at
 *        output + o - 0x24B, 438C1028): a synthetic picture (grey with a
 *        luma gradient and tiles), not the camera image.  The entropy coder
 *        uses the header's own Huffman and quantisation tables.
 *   0x1B estimate: reports the size the encode would produce.
 *   0x11 decode: a baseline decoder writes YC 4:2:2 [H] (zj_decode).
 *   0x13 fill: the 32-bit fill value over the output rectangle [H].
 *   0x19 tanz strip encode: reports the strip's size only; 0x1A tanz sort
 *        writes the whole scan [H].
 *   0x12 rotate, 0x18 strip ready, 0xEA terminate, others:
 *        completion only (rpt status 1 where the rpt offset is known).
 * Everything here is [H] HLE; only the register protocol and the buffer
 * layouts are read from the firmware.
 */
#define SA_DOORBELL 0x00C
#define ZJ_HDR_LEN  0x24B           /* CPU-written header length (438C1028) */
#define ZJ_HDR_WIN  0x400           /* window searched for a header [H] */

static const hwaddr zj_mbox[SA_NSRC] = { 0x110, 0x150, 0x210 };

static uint64_t zj_pa(uint32_t bus)
{
    return A5K_DDR_BASE + (bus & 0x1FFFFFFFu);
}

static void zj_wr32(uint64_t pa, uint32_t v)
{
    uint8_t b[4] = { v, v >> 8, v >> 16, v >> 24 };
    cpu_physical_memory_write(pa, b, 4);
}

typedef struct ZjHuff {
    bool ok;
    uint16_t code[256];
    uint8_t len[256];               /* 0 = symbol absent */
    uint8_t bits[16];               /* as in DHT, for the decoder */
    uint8_t vals[256];
} ZjHuff;

typedef struct ZjHdr {
    unsigned w, h, ncomp;
    unsigned hs[3], vs[3], tq[3], td[3], ta[3];
    uint16_t q[4][64];
    ZjHuff dc[4], ac[4];
} ZjHdr;

static void zj_build_huff(ZjHuff *t, const uint8_t *bits, const uint8_t *vals,
                          unsigned nvals)
{
    unsigned code = 0, k = 0;

    memset(t, 0, sizeof(*t));
    memcpy(t->bits, bits, 16);
    memcpy(t->vals, vals, MIN(nvals, 256u));
    for (unsigned l = 1; l <= 16; l++) {
        for (unsigned i = 0; i < bits[l - 1] && k < nvals; i++, k++) {
            t->code[vals[k]] = code++;
            t->len[vals[k]] = l;
        }
        code <<= 1;
    }
    t->ok = true;
}

/* Parse the CPU-written header (no SOI: it starts at DQT). */
static bool zj_parse_hdr(const uint8_t *p, size_t n, ZjHdr *h)
{
    size_t i = 0;

    memset(h, 0, sizeof(*h));
    while (i + 4 <= n) {
        if (p[i] != 0xFF) {
            return false;
        }
        uint8_t mk = p[i + 1];
        size_t len = p[i + 2] << 8 | p[i + 3];
        const uint8_t *d = p + i + 4;
        size_t dl = len - 2;

        if (len < 2 || i + 2 + len > n) {
            return false;
        }
        if (mk == 0xDB) {                       /* DQT */
            for (size_t j = 0; j < dl;) {
                unsigned pq = d[j] >> 4, tq = d[j] & 3;
                j++;
                for (int k = 0; k < 64; k++) {
                    h->q[tq][k] = pq ? (d[j + 2 * k] << 8 | d[j + 2 * k + 1])
                                     : d[j + k];
                }
                j += pq ? 128 : 64;
            }
        } else if (mk == 0xC4) {                /* DHT */
            for (size_t j = 0; j + 17 <= dl;) {
                unsigned tc = d[j] >> 4, th = d[j] & 3, nv = 0;
                for (int k = 0; k < 16; k++) {
                    nv += d[j + 1 + k];
                }
                if (j + 17 + nv > dl) {
                    return false;
                }
                zj_build_huff(tc ? &h->ac[th] : &h->dc[th], d + j + 1,
                              d + j + 17, nv);
                j += 17 + nv;
            }
        } else if (mk == 0xC0) {                /* SOF0 */
            h->h = d[1] << 8 | d[2];
            h->w = d[3] << 8 | d[4];
            h->ncomp = d[5] > 3 ? 3 : d[5];
            for (unsigned c = 0; c < h->ncomp; c++) {
                h->hs[c] = d[6 + 3 * c + 1] >> 4;
                h->vs[c] = d[6 + 3 * c + 1] & 15;
                h->tq[c] = d[6 + 3 * c + 2] & 3;
            }
        } else if (mk == 0xDA) {                /* SOS: last header segment */
            unsigned ns = d[0] > 3 ? 3 : d[0];
            for (unsigned c = 0; c < ns; c++) {
                h->td[c] = d[2 + 2 * c] >> 4 & 3;
                h->ta[c] = d[2 + 2 * c] & 3;
            }
            return h->w && h->h && h->ncomp;
        }
        i += 2 + len;
    }
    return false;
}

typedef struct ZjOut {
    uint64_t pa;                    /* next byte */
    size_t n, cap;                  /* bytes written / room */
    uint32_t acc;
    int nacc;
    uint8_t buf[4096];
    size_t nbuf;
    bool full;
} ZjOut;

static void zj_flush(ZjOut *o)
{
    if (o->nbuf && o->pa) {
        cpu_physical_memory_write(o->pa, o->buf, o->nbuf);
        o->pa += o->nbuf;
    }
    o->nbuf = 0;
}

static void zj_byte(ZjOut *o, uint8_t b)
{
    if (o->n >= o->cap) {
        o->full = true;
        return;
    }
    o->buf[o->nbuf++] = b;
    o->n++;
    if (o->nbuf == sizeof(o->buf)) {
        zj_flush(o);
    }
}

static void zj_bits(ZjOut *o, uint32_t v, int n)
{
    while (n-- > 0) {
        o->acc = o->acc << 1 | ((v >> n) & 1);
        if (++o->nacc == 8) {
            zj_byte(o, o->acc);
            if ((o->acc & 0xFF) == 0xFF) {
                zj_byte(o, 0);              /* byte stuffing */
            }
            o->acc = 0;
            o->nacc = 0;
        }
    }
}

static bool zj_sym(ZjOut *o, const ZjHuff *t, unsigned s)
{
    if (!t->ok || !t->len[s]) {
        return false;
    }
    zj_bits(o, t->code[s], t->len[s]);
    return true;
}

/* One block: DC difference d (quantised units), AC all zero (EOB). */
static bool zj_block(ZjOut *o, const ZjHuff *dc, const ZjHuff *ac, int d)
{
    unsigned a = d < 0 ? -d : d, cat = 0;

    while (a >> cat) {
        cat++;
    }
    if (!zj_sym(o, dc, cat)) {
        return false;
    }
    if (cat) {
        zj_bits(o, d < 0 ? (uint32_t)(d - 1) : (uint32_t)d, cat);
    }
    return zj_sym(o, ac, 0x00);
}

/*
 * Synthetic picture [H]: chroma neutral, luma = a left-to-right ramp with a
 * checker of 4x4-MCU tiles on top, so a viewer shows that the file decodes
 * and has the requested geometry.  Returns the scan length incl. EOI, or 0.
 * With pa = 0 nothing is written (estimate).
 */
static size_t zj_encode(const ZjHdr *h, uint64_t pa, size_t cap)
{
    unsigned hmax = 1, vmax = 1;
    ZjOut o = { .pa = pa, .cap = cap };
    int pred[3] = { 0, 0, 0 };

    for (unsigned c = 0; c < h->ncomp; c++) {
        hmax = MAX(hmax, h->hs[c]);
        vmax = MAX(vmax, h->vs[c]);
    }
    unsigned mx = DIV_ROUND_UP(h->w, 8 * hmax);
    unsigned my = DIV_ROUND_UP(h->h, 8 * vmax);
    unsigned q0 = h->q[h->tq[0]][0] ? h->q[h->tq[0]][0] : 1;

    for (unsigned y = 0; y < my && !o.full; y++) {
        for (unsigned x = 0; x < mx && !o.full; x++) {
            int lev = -80 + (int)(160 * x / MAX(mx - 1, 1u));
            lev += ((x / 4 + y / 4) & 1) ? 24 : -24;
            int ydc = lev * 8 / (int)q0;  /* DC = 8 x mean offset / Q */
            for (unsigned c = 0; c < h->ncomp; c++) {
                int target = c == 0 ? ydc : 0;
                for (unsigned b = 0; b < h->hs[c] * h->vs[c]; b++) {
                    if (!zj_block(&o, &h->dc[h->td[c]], &h->ac[h->ta[c]],
                                  target - pred[c])) {
                        return 0;
                    }
                    pred[c] = target;
                }
            }
        }
    }
    if (o.nacc) {
        zj_bits(&o, 0x7F, 8 - o.nacc);      /* pad with 1 bits */
    }
    zj_byte(&o, 0xFF);
    zj_byte(&o, 0xD9);
    zj_flush(&o);
    return o.full ? 0 : o.n;
}

/* Encode (0x14 / 0x16) and estimate (0x1B): command buffer 43AB67A6. */
/* trace: the non-zero rows of a command buffer (0x180 bytes, 43AB6BAC) */
static void zj_dump(CxdSaState *s, uint64_t cb, unsigned type)
{
    if (!trace_event_get_state_backends(TRACE_CXD_SA_CBDUMP)) {
        return;
    }
    for (int k = 0; k < 0x180 / 16; k++) {
        uint32_t v[4];
        for (int j = 0; j < 4; j++) {
            v[j] = sa_rd32(cb + k * 16 + j * 4);
        }
        if (v[0] | v[1] | v[2] | v[3]) {
            trace_cxd_sa_cbdump(s->index, type, k * 16, v[0], v[1], v[2], v[3]);
        }
    }
}

/*
 * Find the CPU-written header (DQT .. SOS, no SOI) below the output at bus
 * address pa: the plain encode's 0x24B-byte header ends right at pa
 * (438C1028); the tanz strip encoder's starts on the 0x280 boundary below
 * the first strip's output (seen at run time: header at out - 0x280,
 * o = 0) [H], so the window is searched for a DQT.  A header found is kept:
 * later strips (output right after the previous strip) and the sort reuse
 * it [H].
 */
static bool zj_find_hdr(CxdSaState *s, uint64_t pa, ZjHdr *h)
{
    uint8_t hdr[ZJ_HDR_WIN];

    cpu_physical_memory_read(pa - ZJ_HDR_WIN, hdr, sizeof(hdr));
    for (size_t i = 0; i + 4 < ZJ_HDR_WIN; i++) {
        bool at_end = i == ZJ_HDR_WIN - ZJ_HDR_LEN;
        if (hdr[i] == 0xFF && hdr[i + 1] == 0xDB && hdr[i + 2] == 0 &&
            (at_end || hdr[i + 3] == 0x43 || hdr[i + 3] == 0x84) &&
            zj_parse_hdr(hdr + i, ZJ_HDR_WIN - i, h)) {
            s->zj_hdr_len = ZJ_HDR_WIN - i;
            memcpy(s->zj_hdr, hdr + i, s->zj_hdr_len);
            return true;
        }
    }
    return s->zj_hdr_len && zj_parse_hdr(s->zj_hdr, s->zj_hdr_len, h);
}

static void zj_report(uint32_t rpt, size_t n, uint32_t size)
{
    if (rpt) {
        uint64_t rp = zj_pa(rpt);
        zj_wr32(rp, 0);
        zj_wr32(rp + 4, n ? 1 : 0x80);      /* 0x80: buffer full */
        zj_wr32(rp + 8, n ? size : 0);
        zj_wr32(rp + 12, 0);
    }
}

/*
 * Encode 0x14/0x16, estimate 0x1B, tanz strip encode 0x19 (command buffer
 * 43AB67A6 / 43AB69EE, same layout).  A strip (0x19, one vertical strip of
 * +0x18 MCU columns, input streamed from SPICA, +0x34 = 0x65000000) only
 * reports the size its scan would have [H]: the image is written whole by
 * the sort (0x1A) that follows the strips.
 */
static void zj_jpeg(CxdSaState *s, uint64_t cb, unsigned type)
{
    uint32_t out = sa_rd32(cb + 0x44) & 0x3FFFFFFFu;
    uint32_t o = sa_rd32(cb + 0x04) & 0x7F;
    uint32_t cap = sa_rd32(cb + 0x48);
    uint32_t rpt = sa_rd32(cb + 0x5C);
    uint64_t opa = zj_pa(out);
    ZjHdr h = { 0 };
    size_t n = 0;

    if (zj_find_hdr(s, opa + o, &h)) {
        if (type == 0x19) {
            h.w = MIN(h.w, (sa_rd32(cb + 0x18) & 0xFFFF) * 16);
        }
        n = zj_encode(&h, type == 0x1B || type == 0x19 ? 0 : opa + o,
                      cap > o ? cap - o : 0);
    }
    trace_cxd_sa_jpeg(s->index, type, h.w, h.h, (uint32_t)(opa + o),
                      (uint32_t)n, rpt);
    zj_report(rpt, n, type == 0x1B ? n : o + n);
}

/*
 * Tanz sort 0x1A (command buffer 43AB6A5E, 0x200 bytes): +0x00 u16 strip
 * count, +0x08 / +0x0C per-strip table lists, +0x10 output base, +0x14
 * capacity, +0x24 rpt; the client (438C5118) takes rpt+8 as the code length
 * [V].  The real core merges the strips' row segments into one raster-order
 * scan; the model encodes the whole synthetic picture there [H].
 */
static void zj_sort(CxdSaState *s, uint64_t cb)
{
    uint32_t out = sa_rd32(cb + 0x10) & 0x7FFFFFFFu;
    uint32_t cap = sa_rd32(cb + 0x14) & 0x0FFFFFFFu;
    uint32_t rpt = sa_rd32(cb + 0x24) & 0x3FFFFFFFu;
    ZjHdr h = { 0 };
    size_t n = 0;

    if (out && zj_find_hdr(s, zj_pa(out), &h)) {
        n = zj_encode(&h, zj_pa(out), cap);
    }
    trace_cxd_sa_jpeg(s->index, 0x1A, h.w, h.h, (uint32_t)zj_pa(out),
                      (uint32_t)n, rpt);
    zj_report(rpt, n, n);
}

/*
 * Baseline decoder for the decode command (0x11) [H].  Reads the scan the
 * client points at, the tables from the file header found below it in
 * memory, and writes YC 4:2:2 [H: byte order Cb Y Cr Y, from the fill
 * value 0x00800080 = black that the client clears the same buffer with].
 * An image wider than the output is reduced by 2, 4 or 8 (point sampling).
 * No restart-marker support (the camera's files have no DRI).
 */
typedef struct ZjIn {
    uint64_t pa, end;
    uint8_t buf[4096];
    size_t nbuf, ibuf;
    uint32_t acc;
    int nacc;
    bool eos;
} ZjIn;

static int zj_in_byte(ZjIn *in)
{
    if (in->ibuf == in->nbuf) {
        size_t k = MIN((uint64_t)sizeof(in->buf), in->end - in->pa);
        if (!k) {
            return -1;
        }
        cpu_physical_memory_read(in->pa, in->buf, k);
        in->pa += k;
        in->nbuf = k;
        in->ibuf = 0;
    }
    return in->buf[in->ibuf++];
}

static int zj_in_bit(ZjIn *in)
{
    if (!in->nacc) {
        int b = in->eos ? 0 : zj_in_byte(in);
        if (b == 0xFF) {
            int n = zj_in_byte(in);
            if (n != 0) {
                in->eos = true;             /* a marker: feed zeros */
                b = 0;
            }
        } else if (b < 0) {
            in->eos = true;
            b = 0;
        }
        in->acc = b;
        in->nacc = 8;
    }
    in->nacc--;
    return (in->acc >> in->nacc) & 1;
}

static int zj_in_sym(ZjIn *in, const ZjHuff *t)
{
    int code = 0, first = 0, k = 0;

    for (int l = 0; l < 16; l++) {
        code = code << 1 | zj_in_bit(in);
        int n = t->bits[l];
        if (code - first < n) {
            return t->vals[k + code - first];
        }
        k += n;
        first = (first + n) << 1;
    }
    return -1;
}

static int zj_in_val(ZjIn *in, int n)
{
    int v = 0;

    for (int i = 0; i < n; i++) {
        v = v << 1 | zj_in_bit(in);
    }
    return n && v < (1 << (n - 1)) ? v - (1 << n) + 1 : v;
}

static const uint8_t zj_zz[64] = {
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

/* one block -> 8x8 samples (level shifted, clamped); false on a bad code */
static bool zj_in_block(ZjIn *in, const ZjHuff *dc, const ZjHuff *ac,
                        const uint16_t *q, int *pred, uint8_t *px)
{
    float c[64] = { 0 }, t[64];
    bool acs = false;
    int sz = zj_in_sym(in, dc);

    if (sz < 0 || sz > 11) {
        return false;
    }
    *pred += zj_in_val(in, sz);
    c[0] = *pred * q[0];
    for (int k = 1; k < 64;) {
        int rs = zj_in_sym(in, ac);
        if (rs < 0) {
            return false;
        }
        if ((rs & 15) == 0) {
            if (rs != 0xF0) {
                break;
            }
            k += 16;
            continue;
        }
        k += rs >> 4;
        if (k > 63) {
            return false;
        }
        c[zj_zz[k]] = zj_in_val(in, rs & 15) * q[k];
        acs = true;
        k++;
    }
    if (!acs) {
        int v = (int)lrintf(c[0] / 8) + 128;
        memset(px, v < 0 ? 0 : v > 255 ? 255 : v, 64);
        return true;
    }
    static float cs[8][8];                  /* cs[x][u] = C(u) cos(..) / 2 */
    if (cs[0][0] == 0) {
        for (int x = 0; x < 8; x++) {
            for (int u = 0; u < 8; u++) {
                cs[x][u] = (u ? 1.0f : (float)(G_SQRT2 / 2)) *
                           (float)cos((2 * x + 1) * u * G_PI / 16) / 2;
            }
        }
    }
    for (int y = 0; y < 8; y++) {           /* separable IDCT */
        for (int x = 0; x < 8; x++) {
            float a = 0;
            for (int u = 0; u < 8; u++) {
                a += cs[x][u] * c[y * 8 + u];
            }
            t[y * 8 + x] = a;
        }
    }
    for (int x = 0; x < 8; x++) {
        for (int y = 0; y < 8; y++) {
            float a = 0;
            for (int v = 0; v < 8; v++) {
                a += cs[y][v] * t[v * 8 + x];
            }
            int p = (int)lrintf(a) + 128;
            px[y * 8 + x] = p < 0 ? 0 : p > 255 ? 255 : p;
        }
    }
    return true;
}

/* returns the number of output lines written, 0 on failure */
static unsigned zj_decode_scan(const ZjHdr *h, uint64_t in_pa, uint64_t in_end,
                               uint64_t out_pa, unsigned outw, unsigned outh,
                               unsigned pitch)
{
    unsigned hmax = 1, vmax = 1, k = 1;
    int pred[3] = { 0, 0, 0 };
    ZjIn in = { .pa = in_pa, .end = in_end };

    if (h->ncomp != 1 && h->ncomp != 3) {
        return 0;
    }
    for (unsigned c = 0; c < h->ncomp; c++) {
        hmax = MAX(hmax, h->hs[c]);
        vmax = MAX(vmax, h->vs[c]);
    }
    while (k < 8 && (h->w / k > outw || h->h / k > outh)) {
        k *= 2;
    }
    unsigned mw = 8 * hmax, mh = 8 * vmax;
    unsigned mx = DIV_ROUND_UP(h->w, mw), my = DIV_ROUND_UP(h->h, mh);
    unsigned ow = MIN(DIV_ROUND_UP(h->w, k), outw) & ~1u;
    unsigned rows = mh / k;                 /* output lines per MCU row */
    g_autofree uint8_t *line = g_malloc((size_t)pitch * 2 * rows);
    g_autofree uint8_t *plane = g_malloc((size_t)3 * mw * mh);
    unsigned oy = 0;

    for (unsigned y = 0; y < my && oy < outh; y++) {
        memset(line, 0, (size_t)pitch * 2 * rows);
        for (unsigned x = 0; x < mx; x++) {
            for (unsigned c = 0; c < h->ncomp; c++) {
                for (unsigned by = 0; by < h->vs[c]; by++) {
                    for (unsigned bx = 0; bx < h->hs[c]; bx++) {
                        uint8_t px[64];
                        if (!zj_in_block(&in, &h->dc[h->td[c]],
                                         &h->ac[h->ta[c]], h->q[h->tq[c]],
                                         &pred[c], px)) {
                            return oy;
                        }
                        for (int r = 0; r < 8; r++) {
                            memcpy(plane + c * mw * mh +
                                   (by * 8 + r) * mw + bx * 8, px + r * 8, 8);
                        }
                    }
                }
            }
            /* MCU -> output samples (every k-th pixel) */
            for (unsigned r = 0; r < rows; r++) {
                for (unsigned i = 0; i < mw / k; i++) {
                    unsigned X = x * (mw / k) + i;
                    if (X >= ow) {
                        break;
                    }
                    unsigned sx = i * k, sy = r * k;
                    uint8_t yv = plane[sy * mw + sx], cv = 128;
                    if (h->ncomp == 3) {
                        unsigned c = (X & 1) ? 2 : 1;
                        cv = plane[c * mw * mh +
                                   (sy * h->vs[c] / vmax) * mw +
                                   sx * h->hs[c] / hmax];
                    }
                    line[r * pitch * 2 + X * 2] = cv;
                    line[r * pitch * 2 + X * 2 + 1] = yv;
                }
            }
        }
        for (unsigned r = 0; r < rows && oy < outh && oy < h->h / k; r++, oy++) {
            cpu_physical_memory_write(out_pa + (uint64_t)oy * pitch * 2,
                                      line + r * pitch * 2, ow * 2);
        }
    }
    return oy;
}

/*
 * Decode (0x11): command buffer 43AB680E [V]: +0x04 bits 6:0 = offset of
 * the scan in the input, +0x18 output MCU columns (16 px), +0x1C lines,
 * +0x20 pitch (pixels), +0x34 input base, +0x38 input size (from the base),
 * +0x44 output YC, rpt at +0x5C (seen at run time).
 */
static void zj_decode(CxdSaState *s, uint64_t cb)
{
    uint32_t in = sa_rd32(cb + 0x34) & 0x7FFFFFFFu;
    uint32_t o = sa_rd32(cb + 0x04) & 0x7F;
    uint32_t insz = sa_rd32(cb + 0x38);
    uint32_t out = sa_rd32(cb + 0x44) & 0x3FFFFFFFu;
    uint32_t cols = sa_rd32(cb + 0x18) & 0xFFFF, lines = sa_rd32(cb + 0x1C);
    uint32_t pitch = sa_rd32(cb + 0x20) & 0xFFFF, rpt = sa_rd32(cb + 0x5C);
    ZjHdr h = { 0 };
    unsigned n = 0;

    if (in && out && pitch && lines < 0x10000 && cols &&
        zj_find_hdr(s, zj_pa(in) + o, &h)) {
        n = zj_decode_scan(&h, zj_pa(in) + o, zj_pa(in) + insz, zj_pa(out),
                           MIN(cols * 16, pitch), lines, pitch);
    }
    trace_cxd_sa_jpeg(s->index, 0x11, h.w, h.h, (uint32_t)zj_pa(out), n, rpt);
    zj_report(rpt, n, 0);
}

/*
 * Fill (0x13) [H]: the 32-bit value at +0x68 repeated over +0x1C lines of
 * +0x18 pixels (2 bytes each), pitch +0x20 pixels, at +0x44; rpt +0x5C.
 */
static void zj_fill(CxdSaState *s, uint64_t cb)
{
    uint32_t out = sa_rd32(cb + 0x44) & 0x3FFFFFFFu;
    uint32_t w = sa_rd32(cb + 0x18) & 0xFFFF, lines = sa_rd32(cb + 0x1C);
    uint32_t pitch = sa_rd32(cb + 0x20) & 0xFFFF, v = sa_rd32(cb + 0x68);
    uint32_t rpt = sa_rd32(cb + 0x5C);
    g_autofree uint8_t *line = NULL;

    if (out && w && w <= pitch && lines <= 0x2000) {
        line = g_malloc(w * 2);
        for (uint32_t i = 0; i < w * 2; i += 4) {
            uint8_t b[4] = { v, v >> 8, v >> 16, v >> 24 };
            memcpy(line + i, b, MIN(4u, w * 2 - i));
        }
        for (uint32_t y = 0; y < lines; y++) {
            cpu_physical_memory_write(zj_pa(out) + (uint64_t)y * pitch * 2,
                                      line, w * 2);
        }
    }
    trace_cxd_sa_jpeg(s->index, 0x13, w, lines, (uint32_t)zj_pa(out), 0, rpt);
    zj_report(rpt, 1, 0);
}

static void zj_done(CxdSaState *s, int ch)
{
    uint32_t w0 = R(zj_mbox[ch]), w1 = R(zj_mbox[ch] + 4);
    unsigned type = (w0 >> 8) & 0xFF;

    s->zj_busy[ch] = false;
    zj_dump(s, zj_pa(w1), type);
    switch (type) {
    case 0x14:
    case 0x16:
    case 0x19:                      /* tanz encode: same command buffer */
    case 0x1B:
        zj_jpeg(s, zj_pa(w1), type);
        break;
    case 0x11:
        zj_decode(s, zj_pa(w1));
        break;
    case 0x13:
        zj_fill(s, zj_pa(w1));
        break;
    case 0x1A:
        zj_sort(s, zj_pa(w1));
        break;
    default:
        break;
    }
    /* the doorbell byte is consumed by the core */
    R(SA_DOORBELL) &= ch == 1 ? ~0x00FF0000u : ~0x000000FFu;
    s->factor[ch] |= 0x01;
    trace_cxd_sa_cmd(s->index, ch, w0, w1, 1);
    sa_update(s);
}

static void zj_timer_a(void *opaque) { zj_done(opaque, 0); }
static void zj_timer_b(void *opaque) { zj_done(opaque, 1); }
static void zj_timer_c(void *opaque) { zj_done(opaque, 2); }

static void zj_ring(CxdSaState *s, int ch)
{
    if (s->zj_busy[ch]) {
        return;
    }
    s->zj_busy[ch] = true;
    trace_cxd_sa_cmd(s->index, ch, R(zj_mbox[ch]), R(zj_mbox[ch] + 4), 0);
    timer_mod(s->zj_t[ch], qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              (int64_t)s->delay_us * SCALE_US);
}

static void sa_write_word(CxdSaState *s, hwaddr w, uint32_t v, uint32_t m)
{
    hwaddr reg;
    int src;

    switch (w) {
    case SA_GO:
        R(w) = (R(w) & ~m) | (v & m);
        if ((m & 1) && (v & 1) && !s->running) {
            if (R(SA_RUN) & 1) {
                sa_start(s);
            } else {
                qemu_log_mask(LOG_UNIMP, "cxd90014-sa%u: GO while +0x000 "
                              "bit0 = 0 (ignored)\n", s->index);
            }
        }
        return;
    case SA_DOORBELL: {
        uint32_t nv = v & m;

        R(w) = (R(w) & ~m) | nv;
        if ((m & 0xFF) && (nv & 0xFF) == 1) {
            zj_ring(s, 0);
        } else if ((m & 0xFF) && (nv & 0xFF) == 2) {
            zj_ring(s, 2);
        }
        if ((m & 0xFF0000) && ((nv >> 16) & 0xFF) == 1) {
            zj_ring(s, 1);
        }
        return;
    }
    case SA_RUN:
    case SA_PROG:
    case 0x01C:
    case SA_ENTRY:
        R(w) = (R(w) & ~m) | (v & m);
        return;
    }
    src = sa_src_reg(w, &reg);
    if (src >= 0) {
        trace_cxd_sa_wr(s->index, (uint32_t)w, v, m);
        switch (reg) {
        case 0x04:                  /* factor: W1C of the low byte */
            s->factor[src] &= ~(v & m & 0xFF);
            sa_update(s);
            return;
        case 0x08:
            s->mask[src] = (s->mask[src] & ~(m & 0xFF)) | (v & m & 0xFF);
            sa_update(s);
            return;
        case 0x10 ... 0x1C:
            R(w) = (R(w) & ~m) | (v & m);
            return;
        }
    }
    qemu_log_mask(LOG_UNIMP, "cxd90014-sa%u: wr 0x%08" HWADDR_PRIx
                  " = 0x%x (mask 0x%x)\n", s->index, s->base + w, v, m);
    R(w) = (R(w) & ~m) | (v & m);
}

static uint64_t sa_read(void *opaque, hwaddr off, unsigned size)
{
    CxdSaState *s = opaque;
    unsigned sh = (off & 3) * 8;
    uint32_t v = sa_read_word(s, off & ~3);

    return size == 4 ? v : (v >> sh) & ((1u << (size * 8)) - 1);
}

static void sa_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    CxdSaState *s = opaque;
    unsigned sh = (off & 3) * 8;
    uint32_t m = size == 4 ? 0xFFFFFFFFu : ((1u << (size * 8)) - 1) << sh;

    sa_write_word(s, off & ~3, (uint32_t)v << sh, m);
}

static const MemoryRegionOps sa_ops = {
    .read = sa_read, .write = sa_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

static void sa_reset(DeviceState *dev)
{
    CxdSaState *s = CXD_SA(dev);

    timer_del(s->done);
    for (int i = 0; i < SA_NSRC; i++) {
        timer_del(s->zj_t[i]);
        s->zj_busy[i] = false;
    }
    s->zj_hdr_len = 0;
    memset(s->r, 0, sizeof(s->r));
    memset(s->factor, 0, sizeof(s->factor));
    memset(s->mask, 0, sizeof(s->mask));
    s->running = false;
    sa_update(s);
}

static void sa_realize(DeviceState *dev, Error **errp)
{
    CxdSaState *s = CXD_SA(dev);

    if (!s->core_id || strlen(s->core_id) != SA_IDLEN) {
        error_setg(errp, "cxd90014-sa: core-id must be %d characters",
                   SA_IDLEN);
        return;
    }
    memcpy(s->id, s->core_id, SA_IDLEN);

    /* One-shot runtime self-check of the embedded compute model (sa_procmodel,
     * docs/RE/imaging/0011).  Proves the recovered formulas, as compiled into THIS
     * running qemu-system-arm, produce the unit-tested values at runtime - a
     * deterministic, capture-independent check (distinct from observing them on a
     * real SA request, which is capture-gated; see docs/BUILD_LINUX.md).  Fixed
     * vector: cal0=0x0100FF80 -> interp=0x80(128), base=0xFF(255). */
    if (s->index == 0) {
        uint32_t cal = 0x0100FF80u;
        int32_t gain = sa_pm_lensshd_gain((int32_t)(cal & 0xff),
                                          (int32_t)((cal >> 8) & 0xff));
        uint64_t lin = sa_pm_minifloat_decode((uint16_t)(cal >> 16));
        qemu_log_mask(LOG_UNIMP,
            "cxd90014-sa: [procmodel-selftest] lensshd_gain=%d (want 128) "
            "minifloat=%" PRIu64 " (want 512) -> %s\n",
            gain, lin, (gain == 128 && lin == 512) ? "PASS" : "FAIL");
    }
}

static void sa_init(Object *obj)
{
    CxdSaState *s = CXD_SA(obj);

    memory_region_init_io(&s->mr, obj, &sa_ops, s, "cxd90014-sa", SA_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mr);
    for (int i = 0; i < SA_NSRC; i++) {
        sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq[i]);
    }
    s->done = timer_new_ns(QEMU_CLOCK_VIRTUAL, sa_done, s);
    s->zj_t[0] = timer_new_ns(QEMU_CLOCK_VIRTUAL, zj_timer_a, s);
    s->zj_t[1] = timer_new_ns(QEMU_CLOCK_VIRTUAL, zj_timer_b, s);
    s->zj_t[2] = timer_new_ns(QEMU_CLOCK_VIRTUAL, zj_timer_c, s);
}

static const Property sa_props[] = {
    DEFINE_PROP_UINT32("index", CxdSaState, index, 0),
    DEFINE_PROP_UINT64("base", CxdSaState, base, 0),    /* log only */
    DEFINE_PROP_STRING("core-id", CxdSaState, core_id),
    /* hypothesis: real SA run time unknown (RE_SA_DSP §7 q1) */
    DEFINE_PROP_UINT32("delay-us", CxdSaState, delay_us, 100),
};

static void sa_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = sa_realize;
    device_class_set_legacy_reset(dc, sa_reset);
    device_class_set_props(dc, sa_props);
}

static const TypeInfo sa_info = {
    .name = TYPE_CXD_SA,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CxdSaState),
    .instance_init = sa_init,
    .class_init = sa_class_init,
};

static void sa_register(void)
{
    type_register_static(&sa_info);
}
type_init(sa_register)
