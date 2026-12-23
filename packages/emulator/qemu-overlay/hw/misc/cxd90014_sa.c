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
#include "hw/dma/cxd90014_aif.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/misc/a5k_capture.h"
#include "hw/qdev-properties.h"
#include "qapi/error.h"
#include "qemu/timer.h"
#include "qemu/log.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "qemu/units.h"
#include "qemu/cutils.h"
#include "hw/misc/cxd90014_ycc.h"
#include <math.h>
#include "qom/object.h"
#include "exec/cpu-common.h"      /* cpu_physical_memory_read (buffer observation) */
#include "trace.h"
#include <zlib.h>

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
#define SA_DOORBELL 0x00C
#define SA_ENTRY    0x030
#define SA_ID       0x0F0
#define SA_MBOX_A   0x110

/* per-source register block: A = +0x100, B = +0x140, C = +0x200 */
static const hwaddr sa_src_base[SA_NSRC] = { 0x100, 0x140, 0x200 };

enum {
    APOLLO_FRAME_WIDTH = 880,
    APOLLO_FRAME_HEIGHT = 592,
    APOLLO_FRAME_PITCH = 0x700,
    APOLLO_SEARCH = 48,
    APOLLO_TRAVEL = 60 * APOLLO_SEARCH,
    APOLLO_CANVAS_WIDTH = 2 * APOLLO_TRAVEL + APOLLO_FRAME_WIDTH,
};

typedef struct ApolloMosaic {
    uint32_t previous_hash;
    unsigned count, components;
    int first, end, previous_x;
    int kept_first, kept_end;          /* extent without the newest frame */
    uint8_t pixels[];
} ApolloMosaic;

typedef enum ApolloStitchStage {
    APOLLO_STITCH_IDLE,
    APOLLO_STITCH_READY,
    APOLLO_STITCH_SUBMITTED,
} ApolloStitchStage;

typedef struct CxdSaAacRing {
    uint32_t base;
    uint32_t size;
} CxdSaAacRing;

typedef struct CxdSaAacSetup {
    CxdSaAacRing pcm;
    CxdSaAacRing es;
    CxdSaAacRing reports;
} CxdSaAacSetup;

#define SA_AVCD_RECORD  0x120
#define SA_AVCD_QUEUE   10
#define SA_AVCD_GOP_MAX 64
#define SA_AVCD_PICTURES 192

/* What slice headers need from the SPS and the PPS, cxd90014_sa_avcsyn.c.inc */
typedef struct SaAvcParams {
    bool sps, pps;                  /* valid */
    unsigned frame_num_bits, poc_bits;
    bool fields, bottom_poc, cabac, weighted;
    int qp;
} SaAvcParams;

typedef struct SaAvcPicture {
    uint32_t head, next, size;      /* ring offsets, bytes incl. lengths */
    uint32_t hash;
    int frame;                      /* display index within the group */
    /* AVCHD only */
    uint32_t stream;                /* end of its access unit in es */
    bool random, idr;               /* I picture with an SPS */
    int64_t order;                  /* picture order count, made unique */
    int64_t poc_base;               /* order count state after it */
    uint32_t poc_last;
} SaAvcPicture;

/* One NAL unit in the elementary stream ring: ring offsets. */
typedef struct SaAvcNal {
    uint32_t start, size, next;
    uint8_t head[2];
} SaAvcNal;

typedef struct SaAvcQueued {
    uint8_t record[SA_AVCD_RECORD];
    uint32_t width, height;
    unsigned rows;                  /* bit 0 even rows, bit 1 odd rows */
    GBytes *pixels;
} SaAvcQueued;

/* H.264 playback decoder, cxd90014_sa_avcdec.c.inc */
typedef struct SaAvcDec {
    QEMUTimer *timer;
    uint32_t table;
    uint32_t es_base, es_size, width, height;
    bool annexb;                    /* start codes, not length words */
    bool paired;                    /* field pictures: two make a frame */
    GByteArray *parameters;         /* SPS and PPS, Annex B */
    SaAvcPicture pictures[SA_AVCD_PICTURES];
    unsigned count, decoded, submitted;
    GByteArray *es;                 /* AVCHD: access units of the group */
    uint32_t unit;                  /* AVCHD: access unit of the parameters */
    SaAvcParams params;             /* AVCHD */
    GBytes *pixels;                 /* decoded group, display order */
    int first_frame;                /* display index of the first in pixels */
    SaAvcQueued queue[SA_AVCD_QUEUE];
    unsigned head, queued, slot, published;
    uint32_t refused;
} SaAvcDec;

/* AAC playback decoder, cxd90014_sa_aacdec.c.inc */
typedef struct SaAacDec {
    bool ac3;                       /* AC-3 (D601), not AAC (D701) */
    uint32_t unit;                  /* samples per access unit */
    uint32_t workspace;
    CxdSaAacSetup rings;
    uint32_t last_poll, heartbeat;
    unsigned reply;
    bool playing, silent, ended, cut, resume, stop, dropping;
    bool filling;                   /* idle state 3: zero the consumed ring */
    uint32_t filled;                /* bytes of zeros written since the stop */
    uint32_t cut_at, resume_at, stop_at;    /* samples since start */
    uint32_t progress, consumed;
    uint32_t drop;                  /* samples of the stream to leave out */
    uint32_t pcm_write, pcm_read;   /* ring offsets */
    GByteArray *history;            /* ADTS or AC-3, last two units */
    GByteArray *held;               /* decoded samples not yet published */
    uint32_t last[2];
} SaAacDec;

struct CxdSaState {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    QEMUTimer *done;
    qemu_irq irq[SA_NSRC];

    uint32_t r[SA_SIZE / 4];        /* latches */
    uint8_t factor[SA_NSRC];
    uint8_t mask[SA_NSRC];
    bool running;
    bool avc_program;
    bool avc_initialized;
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
    uint32_t strip_delay_us;            /* 0x18 / 0x19, see zj_ring() */
    DeviceState *still_aif;
    DeviceState *pipeline_aif;
    DeviceState *apollo_source;
    DeviceState *sweep_aif;
    bool jpeg_scene;
    bool jpeg_pipeline;         /* encode the frame the pipeline delivered */
    bool jpeg_input;            /* plain encode reads its YC input (+0x34) */
    bool apollo_motion;
    bool apollo_vertical;
    bool apollo_jpeg_scene;
    ApolloMosaic *mosaic;
    ApolloStitchStage stitch_stage;
    bool avc_boot_version;
    bool avc_idr_report;
    bool avc_release_watermark;
    uint32_t avc_release_delay;
    bool avc_idr_sync_metadata;
    bool avc_parameter_metadata;
    bool avc_mp4_spans;
    bool avc_interlaced_fixture;
    bool avc_scene;
    bool avc_scene_vga;
    GBytes *avc_scene_input;
    GBytes *avc_scene_key;           /* change test for avc_scene_input */
    GBytes *avc_scene_group;
    unsigned avc_scene_picture;
    unsigned avc_scene_group_size;
    SaAvcParams avc_params;         /* of the recorder */
    uint32_t avc_ring_at;           /* its next access unit in the ring */
    bool sa3_install_source_c;
    bool sa3_aac_setup;
    bool sa3_aac_heartbeat;
    bool sa3_aac_encode;
    bool sa3_ac3_encode;
    bool audio_ac3_active;
    bool audio_silent;              /* Audio Recording Off */
    uint32_t aac_pcm_read;
    uint32_t aac_es_write;
    uint32_t aac_report_write;
    uint32_t aac_sample_count;
    unsigned int aac_status_index;
    uint32_t aac_last_poll;
    uint32_t aac_heartbeat;
    uint32_t sa3_aac_shared;
    CxdSaAacSetup aac_setup;
    uint32_t avc_report_count;
    bool avc_drained;                   /* command 3: all output is out */
    bool avc_decode;
    bool aac_decode;
    SaAvcDec avcdec;
    SaAacDec aacdec;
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

static bool sa_vertical_stitch(CxdSaState *s, bool write_pixels);
static void sa_avcd_start(CxdSaState *s);
static bool sa_aacd_boot(CxdSaState *s);

static void sa_done(void *opaque)
{
    CxdSaState *s = opaque;

    bool stitched = false;
    if (s->stitch_stage == APOLLO_STITCH_SUBMITTED) {
        stitched = sa_vertical_stitch(s, true);
        s->stitch_stage = APOLLO_STITCH_IDLE;
        R(SA_DOORBELL) &= ~0xffu;
        trace_cxd_sa_cmd(s->index, 0, R(0x150), R(0x154), 1);
    } else if (s->apollo_vertical && s->apollo_jpeg_scene &&
               sa_vertical_stitch(s, false)) {
        s->stitch_stage = APOLLO_STITCH_READY;
        s->factor[0] |= 0x40;
        trace_cxd_sa_done(s->index, s->factor[0], s->mask[0]);
        sa_update(s);
        return;
    }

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
    if (stitched) {
        s->factor[0] |= 0x02;
    } else {
        s->factor[0] |= (s->mask[0] & 0x81) == 0x80 ? 0x80 : 0x01;
    }
    trace_cxd_sa_done(s->index, s->factor[0], s->mask[0]);
    /*
     * SA3 install selector 0xF arms both 0x80 bootstrap factors. Source A
     * marks the core ready, and source C completes the program install.
     * Match the observed dual-mailbox setup and leave ordinary jobs alone.
     */
    if (s->sa3_install_source_c && s->index == 3 &&
        R(SA_PROG) == 0x80000000 && s->mask[0] == 0x80 &&
        s->mask[2] == 0x80 && R(0x150) && R(0x210) && R(0x214)) {
        s->factor[2] |= 0x80;
        if (s->sa3_aac_setup || s->sa3_aac_heartbeat) {
            s->sa3_aac_shared = R(0x210);
        }
    }
    if (sa_aacd_boot(s)) {
        s->factor[2] |= 0x80;
    }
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

/* Expand the shared chroma samples from each packed Cb/Y/Cr/Y pair. */
static void apollo_copy_pixel(ApolloMosaic *m, unsigned x, unsigned y,
                              const uint8_t *row, unsigned sensor_x)
{
    unsigned pair = (sensor_x / 2) * 4;
    uint8_t *out = &m->pixels[(y * APOLLO_CANVAS_WIDTH + x) * m->components];

    out[0] = row[2 * sensor_x + 1];
    if (m->components == 3) {
        out[1] = row[pair];
        out[2] = row[pair + 2];
    }
}
static void apollo_copy_strip(ApolloMosaic *m, uint64_t address, int frame_x,
                              int left, int right, bool vertical)
{
    uint8_t row[2 * APOLLO_FRAME_WIDTH];
    int offset = left - frame_x;
    unsigned width = right - left;

    if (vertical) {
        /* Lay the sensor Y axis along the JPEG sweep axis. */
        for (unsigned x = 0; x < width; x++) {
            cpu_physical_memory_read(address + (offset + x) * APOLLO_FRAME_PITCH,
                                     row, sizeof(row));
            for (unsigned y = 0; y < APOLLO_FRAME_WIDTH; y++) {
                apollo_copy_pixel(m, left + x, y, row,
                                  APOLLO_FRAME_WIDTH - 1 - y);
            }
        }
        return;
    }

    for (unsigned y = 0; y < APOLLO_FRAME_HEIGHT; y++) {
        cpu_physical_memory_read(address + y * APOLLO_FRAME_PITCH,
                                 row, sizeof(row));
        for (unsigned x = 0; x < width; x++) {
            apollo_copy_pixel(m, left + x, y, row, offset + x);
        }
    }
}

static void apollo_collect(CxdSaState *s, uint64_t first_frame,
                           uint64_t second_frame, uint32_t first_hash,
                           uint32_t second_hash, int shift)
{
    if (!s->mosaic) {
        unsigned components = cxd_aif_sweep_rgb(s->sweep_aif) ? 3 : 1;
        unsigned rows = s->apollo_vertical ? APOLLO_FRAME_WIDTH : APOLLO_FRAME_HEIGHT;
        s->mosaic = g_malloc0(sizeof(*s->mosaic) +
                             rows * APOLLO_CANVAS_WIDTH * components);
        s->mosaic->components = components;
    }
    ApolloMosaic *m = s->mosaic;
    int frame_width = s->apollo_vertical ? APOLLO_FRAME_HEIGHT : APOLLO_FRAME_WIDTH;
    if (!m->count || m->previous_hash != first_hash) {
        m->count = 1;
        m->first = m->previous_x = APOLLO_TRAVEL;
        m->end = m->first + frame_width;
        apollo_copy_strip(m, first_frame, m->first, m->first, m->end,
                          s->apollo_vertical);
    }

    int x = m->previous_x - shift;
    int end = x + frame_width;
    if (x < 0 || end > APOLLO_CANVAS_WIDTH) {
        m->count = 0;
        return;
    }
    m->kept_first = m->first;
    m->kept_end = m->end;
    if (x < m->first) {
        apollo_copy_strip(m, second_frame, x, x, m->first, s->apollo_vertical);
        m->first = x;
    }
    if (end > m->end) {
        apollo_copy_strip(m, second_frame, x, m->end, end, s->apollo_vertical);
        m->end = end;
    }
    m->previous_x = x;
    m->previous_hash = second_hash;
    m->count++;
}

/*
 * SA2 runs the full vertical stitch at 0x11EF0380. Read its measured
 * frame-count, geometry and output mapping before acknowledging setup.
 */
static bool sa_vertical_stitch(CxdSaState *s, bool write_pixels)
{
    uint32_t descriptor = R(SA_MBOX_A);
    uint32_t map = R(SA_MBOX_A + 4);
    uint64_t base = R(SA_PROG);

    if (!s->apollo_source || s->index != 2 || R(SA_ENTRY) != 0x11ef0380 ||
        !(s->mask[0] & (write_pixels ? 0x02 : 0x40)) || base != A5K_DDR_BASE ||
        descriptor < 0x0c800000 || descriptor > 0x1ffff000 ||
        map < 0x0c800000 || map > 0x1ffff000) {
        return false;
    }

    const CxdSaState *source = CXD_SA(s->apollo_source);
    ApolloMosaic *m = source->mosaic;
    uint64_t command = base + descriptor;
    uint32_t across = sa_rd32(command + 0x1c);
    uint32_t length = sa_rd32(command + 0x20);
    uint32_t output = sa_rd32(command + 0x24);
    uint32_t pitch = sa_rd32(command + 0x28);

    uint32_t frames = sa_rd32(command);

    /*
     * The engine may compare one frame more than it stitches: a Wide sweep
     * compared 59 and asked for 58.  Taken to be the newest one [H].
     */
    if (!m || frames < 2 || (m->count != frames && m->count != frames + 1) ||
        length < 2 || length > 5536 || across != 2160 || pitch != 4352 ||
        output < 0x0c800000 || output > 0x20000000 - pitch * length ||
        sa_rd32(base + map + 0x1c) != output) {
        qemu_log_mask(LOG_GUEST_ERROR,
                      "cxd90014-sa: vertical stitch refused: %u frames of %u, "
                      "%ux%u pitch %u output 0x%08x map 0x%08x\n",
                      m ? m->count : 0, frames, across, length, pitch,
                      output, sa_rd32(base + map + 0x1c));
        return false;
    }

    if (m->count == frames + 1) {
        m->first = m->kept_first;
        m->end = m->kept_end;
        m->count = frames;
    }
    if (write_pixels) {
        /*
         * The picture is upright: rows of 2160 packed YC pixels, one per step
         * along the sweep.  The stock engine rotates it left for the JPEG, and
         * the mosaic already holds that rotated raster.
         */
        unsigned canvas_width = m->end - m->first;
        g_autofree uint8_t *line = g_malloc(across * 2u);
        for (unsigned y = 0; y < length; y++) {
            const uint8_t *column = &m->pixels[(m->first + y * canvas_width / length) *
                                               m->components];
            for (unsigned x = 0; x < across; x += 2) {
                const uint8_t *a = column + (size_t)((across - 1 - x) *
                    APOLLO_FRAME_WIDTH / across) * APOLLO_CANVAS_WIDTH * m->components;
                const uint8_t *b = column + (size_t)((across - 2 - x) *
                    APOLLO_FRAME_WIDTH / across) * APOLLO_CANVAS_WIDTH * m->components;
                line[2 * x] = m->components == 3 ? (a[1] + b[1] + 1) / 2 : 128;
                line[2 * x + 1] = a[0];
                line[2 * x + 2] = m->components == 3 ? (a[2] + b[2] + 1) / 2 : 128;
                line[2 * x + 3] = b[0];
            }
            cpu_physical_memory_write(base + output + (uint64_t)y * pitch,
                                      line, across * 2u);
        }
    }
    qemu_log_mask(LOG_GUEST_ERROR,
                  "cxd90014-sa: vertical stitch %s %ux%u pitch %u from %u "
                  "Apollo frames to 0x%08x\n",
                  write_pixels ? "output" : "setup", across, length, pitch,
                  m->count, output);
    return true;
}

static bool sa_apollo_frame_address(uint32_t offset)
{
    return offset == 0x0ce00000 || offset == 0x0cf34000 ||
           offset == 0x0d068000;
}

/*
 * Opt-in horizontal translation control for the measured Apollo request.
 * See RE_SA_DSP.  The packed fixture uses the measured AIF row addresses.
 * Estimate the displacement from those bytes and leave the stock engine
 * responsible for direction, progress, validity and completion.
 */
static void sa_apollo_motion(CxdSaState *s)
{
    enum {
        WIDTH = APOLLO_FRAME_WIDTH, HEIGHT = APOLLO_FRAME_HEIGHT,
        STRIDE = APOLLO_FRAME_PITCH, SEARCH = APOLLO_SEARCH,
    };
    uint64_t base = R(SA_PROG);
    uint32_t desc = R(SA_MBOX_A);

    if (R(SA_ENTRY) != 0x11fa0200 || base != A5K_DDR_BASE ||
        desc < 0x0c800000 || desc > 0x1ffff000 ||
        sa_rd32(base + desc + 8) != WIDTH ||
        sa_rd32(base + desc + 12) != HEIGHT ||
        sa_rd32(base + desc + 0x278) != STRIDE) {
        return;
    }

    uint32_t a = sa_rd32(base + desc + 0x274);
    uint32_t b = sa_rd32(base + desc + 0x27c);
    uint32_t out = sa_rd32(base + desc + 0x288);
    if (!sa_apollo_frame_address(a) || !sa_apollo_frame_address(b) || a == b ||
        out < 0x0c800000 || out > 0x1ffff000) {
        return;
    }

    uint32_t score[2 * SEARCH + 1] = { 0 };
    uint32_t hash_a = 2166136261u, hash_b = hash_a;
    uint8_t row_a[2 * WIDTH], row_b[2 * WIDTH];
    for (int y = s->apollo_vertical ? 64 : 32; y < HEIGHT; y += 64) {
        cpu_physical_memory_read(base + a + y * STRIDE, row_a, sizeof(row_a));
        if (s->apollo_vertical) {
            if (y + SEARCH >= HEIGHT) {
                break;
            }
            for (int dy = -SEARCH; dy <= SEARCH; dy++) {
                cpu_physical_memory_read(base + b + (y + dy) * STRIDE,
                                         row_b, sizeof(row_b));
                for (int x = SEARCH; x < WIDTH - SEARCH; x += 11) {
                    int pixel_a = row_a[2 * x + 1];
                    int pixel_b = row_b[2 * x + 1];
                    score[dy + SEARCH] += abs(pixel_a - pixel_b);
                    if (!dy && s->apollo_jpeg_scene) {
                        hash_a = (hash_a ^ pixel_a) * 16777619u;
                        hash_b = (hash_b ^ pixel_b) * 16777619u;
                    }
                }
            }
            continue;
        }
        cpu_physical_memory_read(base + b + y * STRIDE, row_b, sizeof(row_b));
        for (int x = SEARCH; x < WIDTH - SEARCH; x += 11) {
            int pixel = row_a[2 * x + 1];
            if (s->apollo_jpeg_scene) {
                hash_a = (hash_a ^ pixel) * 16777619u;
                hash_b = (hash_b ^ row_b[2 * x + 1]) * 16777619u;
            }
            for (int dx = -SEARCH; dx <= SEARCH; dx++) {
                score[dx + SEARCH] += abs(pixel - row_b[2 * (x + dx) + 1]);
            }
        }
    }

    unsigned int best = UINT_MAX, next = UINT_MAX;
    int shift = 0;
    for (int dx = -SEARCH; dx <= SEARCH; dx++) {
        unsigned int value = score[dx + SEARCH];
        if (value < best) {
            next = best;
            best = value;
            shift = dx;
        } else if (value < next) {
            next = value;
        }
    }
    if (best == next || best * 5 >= next * 4) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-sa: Apollo ambiguous frames "
                      "%08x/%08x scores %u/%u\n", a, b, best, next);
        return;
    }

    /*
     * The first address carries the earlier frame.  The matching offset
     * in the second frame is its image displacement.  Leave other
     * result fields, including status, intact.
     */
    if (s->apollo_jpeg_scene && shift) {
        apollo_collect(s, base + a, base + b, hash_a, hash_b, shift);
    }
    uint32_t mantissa = shift;
    uint8_t pair[8] = { mantissa, mantissa >> 8, mantissa >> 16,
                        mantissa >> 24 };
    unsigned primary = s->apollo_vertical ? 0x98 : 0x68;
    unsigned fallback = s->apollo_vertical ? 0x120 : 0x118;
    cpu_physical_memory_write(base + out + primary, pair, sizeof(pair));
    cpu_physical_memory_write(base + out + fallback, pair, sizeof(pair));
    qemu_log_mask(LOG_UNIMP, "cxd90014-sa: Apollo frames "
                  "%08x/%08x displacement %d scores %u/%u workspace %08x\n",
                  a, b, shift, best, next, out);
}

static void sa_start(CxdSaState *s)
{
    s->stitch_stage = APOLLO_STITCH_IDLE;
    /* Firmware 1.10 uses this SA0 boot command for the AVC program. */
    s->avc_program = s->avc_boot_version && s->index == 0 &&
                     R(SA_PROG) == 0x80000000 &&
                     R(SA_MBOX_A) == 0x90000000;
    s->avc_initialized = false;
    s->avc_report_count = 0;
    s->avc_drained = false;
    s->sa3_aac_shared = 0;
    s->aac_setup = (CxdSaAacSetup) { 0 };
    s->aac_last_poll = 0;
    s->aac_heartbeat = 0;
    s->aac_pcm_read = 0;
    s->aac_es_write = 0;
    s->aac_report_write = 0;
    s->aac_sample_count = 0;
    s->aac_status_index = 0;
    s->audio_ac3_active = false;
    s->aacdec.workspace = 0;
    sa_avcd_start(s);
    s->starts++;
    trace_cxd_sa_start(s->index, s->starts, R(SA_ENTRY), R(SA_PROG),
                       R(SA_MBOX_A), R(SA_MBOX_A + 4), R(SA_MBOX_A + 8),
                       R(SA_MBOX_A + 12));
    /* observe the referenced engine buffers (read-only, subsystems/0005) */
    sa_observe_buf(s, "cha_mbx0", R(SA_MBOX_A));
    sa_observe_buf(s, "cha_mbx1", R(SA_MBOX_A + 4));
    sa_observe_buf(s, "cha_mbx2", R(SA_MBOX_A + 8));
    sa_observe_buf(s, "cha_mbx3", R(SA_MBOX_A + 12));
    if (s->apollo_motion) {
        sa_apollo_motion(s);
    }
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
            if (src == 0 && reg == 0x20 && s->avc_program && !s->running) {
                return !s->avc_initialized ? 0x03290000 :
                       s->avc_drained ? 0x03290003 : 0x03290001;
            }
            if (src == 0 && reg == 0x24 && s->avc_initialized) {
                return s->avc_report_count;
            }
            if (src == 0 && reg == 0x28 && s->avc_initialized &&
                s->avc_release_watermark && s->avc_report_count) {
                /* The host compares its next index with this value plus one. */
                uint32_t picture = s->avc_report_count - 1;
                return picture - MIN(picture, s->avc_release_delay);
            }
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
 *   0x12 rotate: clockwise packed 4:2:2 transfer for the measured
 *        thumbnail command layout.
 *   0x18 strip ready, 0xEA terminate, others: completion only
 *        (rpt status 1 where the rpt offset is known).
 * Everything here is [H] HLE; only the register protocol and the buffer
 * layouts are read from the firmware.
 */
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

/* Baseline Huffman tables of ITU-T T.81 Annex K.3. */
static const uint8_t zj_dc_symbols[12] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11,
};
static const uint8_t zj_dc_bits_luma[16] = {
    0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0,
};
static const uint8_t zj_dc_bits_chroma[16] = {
    0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0,
};
static const uint8_t zj_ac_bits_luma[16] = {
    0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125,
};
static const uint8_t zj_ac_symbols_luma[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06,
    0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08,
    0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72,
    0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45,
    0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75,
    0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3,
    0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6,
    0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9,
    0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4,
    0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};
static const uint8_t zj_ac_bits_chroma[16] = {
    0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 119,
};
static const uint8_t zj_ac_symbols_chroma[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41,
    0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
    0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1,
    0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44,
    0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74,
    0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a,
    0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4,
    0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7,
    0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4,
    0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa,
};

/*
 * Geometry and tables that a strip or estimate command carries itself:
 * +0x18 MCU columns, +0x1C lines, +0x80 luma and +0xC0 chroma quantisers in
 * zigzag order, first value in bits 31:24.  Huffman tables are the baseline
 * ones; the command has none.
 */
static void zj_command_hdr(uint64_t cb, ZjHdr *h)
{
    *h = (ZjHdr) {
        .w = (sa_rd32(cb + 0x18) & 0xFFFF) * 16,
        .h = sa_rd32(cb + 0x1C) & 0xFFFF,
        .ncomp = 3, .hs = { 2, 1, 1 }, .vs = { 1, 1, 1 },
        .tq = { 0, 1, 1 }, .td = { 0, 1, 1 }, .ta = { 0, 1, 1 },
    };
    for (unsigned k = 0; k < 128; k++) {
        h->q[k / 64][k % 64] =
            sa_rd32(cb + 0x80 + (k & ~3u)) >> (24 - 8 * (k & 3)) & 0xFF;
    }
    zj_build_huff(&h->dc[0], zj_dc_bits_luma, zj_dc_symbols,
                  sizeof(zj_dc_symbols));
    zj_build_huff(&h->dc[1], zj_dc_bits_chroma, zj_dc_symbols,
                  sizeof(zj_dc_symbols));
    zj_build_huff(&h->ac[0], zj_ac_bits_luma, zj_ac_symbols_luma,
                  sizeof(zj_ac_symbols_luma));
    zj_build_huff(&h->ac[1], zj_ac_bits_chroma, zj_ac_symbols_chroma,
                  sizeof(zj_ac_symbols_chroma));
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

static const uint8_t zj_zz[64];
static float zj_cs[8][8];

static void zj_basis_init(void)
{
    if (zj_cs[0][0] != 0) {
        return;
    }
    for (int x = 0; x < 8; x++) {
        for (int u = 0; u < 8; u++) {
            zj_cs[x][u] = (u ? 1.0f : (float)(G_SQRT2 / 2)) *
                          (float)cos((2 * x + 1) * u * G_PI / 16) / 2;
        }
    }
}

static unsigned zj_category(int value)
{
    unsigned magnitude = abs(value);
    unsigned bits = 0;
    while (magnitude >> bits) {
        bits++;
    }
    return bits;
}

static void zj_amplitude(ZjOut *o, int value, unsigned bits)
{
    zj_bits(o, value < 0 ? (uint32_t)(value - 1) : (uint32_t)value, bits);
}

/* One block: DC difference d (quantised units), AC all zero (EOB). */
static bool zj_block(ZjOut *o, const ZjHuff *dc, const ZjHuff *ac, int d)
{
    unsigned cat = zj_category(d);
    if (!zj_sym(o, dc, cat)) {
        return false;
    }
    zj_amplitude(o, d, cat);
    return zj_sym(o, ac, 0x00);
}

/*
 * Share the declared sensor scene with the RAW HLE. This is a JPEG input
 * model, not a reconstruction of the camera's SPICA or color processing.
 * Map the entire scene to the still raster and center-crop it to this view.
 */
typedef struct ZjScene {
    CxdAifScene source;
    unsigned width, height;
    unsigned crop_width, crop_height;
    unsigned grid_width, grid_height;
    unsigned luma_pitch;
    unsigned coefficient_limit;
} ZjScene;

static int zj_scene_sample(const ZjScene *scene, unsigned x, unsigned y,
                           unsigned component)
{
    const unsigned sensor_width = scene->grid_width;
    const unsigned sensor_height = scene->grid_height;
    const CxdAifScene *source = &scene->source;
    if (scene->luma_pitch) {
        unsigned sx = MIN(x, scene->width - 1) * source->width / scene->width;
        unsigned sy = MIN(y, scene->height - 1) * source->height / scene->height;
        if (component >= source->components) {
            return 0;
        }
        return source->pixels[sy * scene->luma_pitch +
                              sx * source->components + component] - 128;
    }
    unsigned sx = cxd_aif_scene_axis(x, scene->width, scene->crop_width,
                                     sensor_width, source->width);
    unsigned sy = cxd_aif_scene_axis(y, scene->height, scene->crop_height,
                                     sensor_height, source->height);
    const uint8_t *p = source->pixels +
        (sy * source->width + sx) * source->components;
    if (source->components == 1) {
        return component == 0 ? p[0] - 128 : 0;
    }
    /* Full-range BT.601, with the JPEG level shift applied. */
    if (component == 0) {
        return ((77 * p[0] + 150 * p[1] + 29 * p[2] + 128) >> 8) - 128;
    }
    if (component == 1) {
        return CLAMP((-43 * p[0] - 85 * p[1] + 128 * p[2] + 128) >> 8,
                     -128, 127);
    }
    return CLAMP((128 * p[0] - 107 * p[1] - 21 * p[2] + 128) >> 8,
                 -128, 127);
}

static bool zj_scene_block(ZjOut *o, const ZjHdr *h, const ZjScene *scene,
                           unsigned c, unsigned x0, unsigned y0,
                           unsigned dx, unsigned dy, int *predictor)
{
    float tmp[8][8], coefficients[8][8];
    const uint16_t *q = h->q[h->tq[c]];
    const ZjHuff *dc = &h->dc[h->td[c]], *ac = &h->ac[h->ta[c]];

    for (unsigned y = 0; y < 8; y++) {
        float row[8];
        for (unsigned x = 0; x < 8; x++) {
            int sum = 0;
            for (unsigned sy = 0; sy < dy; sy++) {
                for (unsigned sx = 0; sx < dx; sx++) {
                    sum += zj_scene_sample(scene, x0 + x * dx + sx,
                                           y0 + y * dy + sy, c);
                }
            }
            row[x] = (float)sum / (dx * dy);
        }
        for (unsigned u = 0; u < 8; u++) {
            float sum = 0;
            for (unsigned x = 0; x < 8; x++) {
                sum += row[x] * zj_cs[x][u];
            }
            tmp[y][u] = sum;
        }
    }
    for (unsigned v = 0; v < 8; v++) {
        for (unsigned u = 0; u < 8; u++) {
            float sum = 0;
            for (unsigned y = 0; y < 8; y++) {
                sum += tmp[y][u] * zj_cs[y][v];
            }
            coefficients[v][u] = sum;
        }
    }
    int target = lrintf(coefficients[0][0] / MAX(q[0], 1));
    int delta = target - *predictor;
    unsigned bits = zj_category(delta);
    if (!zj_sym(o, dc, bits)) {
        return false;
    }
    zj_amplitude(o, delta, bits);
    *predictor = target;

    unsigned zeros = 0;
    unsigned limit = scene->coefficient_limit ? scene->coefficient_limit : 64;
    for (unsigned k = 1; k < limit; k++) {
        unsigned index = zj_zz[k];
        int value = lrintf(coefficients[index / 8][index % 8] / MAX(q[k], 1));
        value = CLAMP(value, -1023, 1023);
        if (!value) {
            zeros++;
            continue;
        }
        while (zeros >= 16) {
            if (!zj_sym(o, ac, 0xf0)) {
                return false;
            }
            zeros -= 16;
        }
        bits = zj_category(value);
        if (!zj_sym(o, ac, (zeros << 4) | bits)) {
            return false;
        }
        zj_amplitude(o, value, bits);
        zeros = 0;
    }
    return (limit == 64 && !zeros) || zj_sym(o, ac, 0);
}

/*
 * Synthetic picture [H]: chroma neutral, luma = a left-to-right ramp with a
 * checker of 4x4-MCU tiles on top, so a viewer shows that the file decodes
 * and has the requested geometry.  Returns the scan length incl. EOI, or 0.
 * With pa = 0 nothing is written (estimate).
 */
static size_t zj_encode(CxdSaState *s, const ZjHdr *h, uint64_t pa,
                        size_t cap, const ZjScene *panorama,
                        unsigned coefficient_limit, bool *buffer_full)
{
    unsigned hmax = 1, vmax = 1;
    ZjOut o = { .pa = pa, .cap = cap };
    int pred[3] = { 0, 0, 0 };

    if (buffer_full) {
        *buffer_full = false;
    }

    for (unsigned c = 0; c < h->ncomp; c++) {
        hmax = MAX(hmax, h->hs[c]);
        vmax = MAX(vmax, h->vs[c]);
    }
    unsigned mx = DIV_ROUND_UP(h->w, 8 * hmax);
    unsigned my = DIV_ROUND_UP(h->h, 8 * vmax);
    unsigned q0 = h->q[h->tq[0]][0] ? h->q[h->tq[0]][0] : 1;
    ZjScene scene = { .width = h->w, .height = h->h,
                      .grid_width = 5504, .grid_height = 3656,
                      .coefficient_limit = coefficient_limit };
    bool pipeline = !panorama && s && s->jpeg_pipeline &&
        cxd_aif_pipeline_still(s->pipeline_aif, &scene.source);
    if (pipeline) {
        scene.grid_width = scene.source.width;
        scene.grid_height = scene.source.height;
    }
    bool use_scene = panorama || pipeline || (s && s->jpeg_scene &&
        cxd_aif_still_scene(s->still_aif, &scene.source));
    if (panorama) {
        scene = *panorama;
        scene.grid_width = 5504;
        scene.grid_height = 3656;
    }
    if (use_scene) {
        if (!h->w || !h->h) {
            return 0;
        }
        const unsigned gw = pipeline ? scene.grid_width : 5504;
        const unsigned gh = pipeline ? scene.grid_height : 3656;
        scene.crop_width = MIN(gw, gh * h->w / h->h);
        scene.crop_height = MIN(gh, gw * h->h / h->w);
        for (unsigned c = 0; c < h->ncomp; c++) {
            if (!h->hs[c] || !h->vs[c] || hmax % h->hs[c] || vmax % h->vs[c]) {
                return 0;
            }
        }
        zj_basis_init();
    }

    for (unsigned y = 0; y < my && !o.full; y++) {
        for (unsigned x = 0; x < mx && !o.full; x++) {
            int lev = a5k_capture_luma_offset(x, y, mx);
            int ydc = lev * 8 / (int)q0;  /* DC = 8 x mean offset / Q */
            for (unsigned c = 0; c < h->ncomp; c++) {
                int target = c == 0 ? ydc : 0;
                for (unsigned b = 0; b < h->hs[c] * h->vs[c]; b++) {
                    if (use_scene) {
                        unsigned dx = hmax / h->hs[c], dy = vmax / h->vs[c];
                        unsigned x0 = 8 * (x * hmax + (b % h->hs[c]) * dx);
                        unsigned y0 = 8 * (y * vmax + (b / h->hs[c]) * dy);
                        if (!zj_scene_block(&o, h, &scene, c, x0, y0, dx, dy,
                                            &pred[c])) {
                            return 0;
                        }
                        continue;
                    }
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
    if (buffer_full) {
        *buffer_full = o.full;
    }
    return o.full ? 0 : o.n;
}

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
 * Plain encode input [H: layout] (jpeg-input=on).  Command +0x34 is the bus
 * address of a packed YC 4:2:2 picture (Cb Y Cr Y, 2 bytes per pixel, the
 * fill 0x13 value 0x00800080 is black), +0x20 its pitch in pixels.  The
 * movie THM job uses it: two fills write the 160 x 15 bars at +0x34 and
 * +0x34 + 105 * pitch * 2, and the resize unit writes the 160 x 90 picture
 * between them, then 0x14 encodes the whole 160 x 120 (docs/RE/movie/0009).
 * Streamed inputs (0x65000000 still strips, 0x62000000 panorama) are not
 * DRAM addresses and keep the other sources.  Returns the YCbCr pixels, one
 * byte per component, or NULL.
 */
static uint8_t *zj_input_scene(CxdSaState *s, uint64_t cb, const ZjHdr *h,
                               ZjScene *scene)
{
    uint32_t in = sa_rd32(cb + 0x34);
    uint32_t pitch = sa_rd32(cb + 0x20);
    uint32_t offset = in & 0x1fffffff;

    if (!h->w || !h->h || h->w > 8192 || h->h > 8192 || pitch < h->w ||
        pitch > 8192 || (in & 0x60000000) || offset < 0x100000 ||
        (uint64_t)pitch * 2 * h->h > 0x20000000 - offset) {
        return NULL;
    }
    uint8_t *pixels = g_malloc((size_t)h->w * h->h * 3);
    g_autofree uint8_t *row = g_malloc(pitch * 2);

    for (unsigned y = 0; y < h->h; y++) {
        cpu_physical_memory_read(zj_pa(in) + (uint64_t)y * pitch * 2, row,
                                 pitch * 2);
        for (unsigned x = 0; x < h->w; x++) {
            uint8_t *p = pixels + ((size_t)y * h->w + x) * 3;
            unsigned pair = (x & ~1u) * 2;

            p[0] = row[2 * x + 1];
            p[1] = row[pair];
            p[2] = row[pair + 2];
        }
    }
    /*
     * The VGA movie THM (160 x 120) is filled over the IIB from the same
     * resize path as the VGA movie picture, which the model does not carry;
     * its DRAM buffer stays zero (a green thumbnail).  With x-avc-scene-vga
     * set, stand that transfer in by downscaling the Movie scene the preview
     * reconstructed (docs/RE/movie/0011).
     */
    if (s && s->avc_scene_vga && s->sweep_aif && h->w == 160 && h->h == 120) {
        cxd_aif_movie_scene_ycc(s->sweep_aif, h->w, h->h, pixels);
    }
    *scene = (ZjScene) {
        .source = { .pixels = pixels, .width = h->w, .height = h->h,
                    .components = 3 },
        .width = h->w,
        .height = h->h,
        .luma_pitch = h->w * 3,
    };
    return pixels;
}

/*
 * Encode 0x14/0x16 and tanz strip encode 0x19 (command buffer
 * 43AB67A6 / 43AB69EE, same layout).  A strip (0x19, one vertical strip of
 * +0x18 MCU columns, input streamed from SPICA, +0x34 = 0x65000000 for a
 * still and 0x62000000 for a panorama) only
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

    /* Also keeps the first stream's header for the sort. */
    bool found = zj_find_hdr(s, opa + o, &h);

    if (type == 0x19) {
        zj_command_hdr(cb, &h);
        found = h.w && h.h;
    }
    if (found && type != 0x19 && s->jpeg_input && !s->jpeg_scene &&
        !s->jpeg_pipeline) {
        ZjScene input;
        g_autofree uint8_t *pixels = zj_input_scene(s, cb, &h, &input);
        size_t scan_cap = cap > o ? cap - o : 0;
        bool buffer_full = true;

        /* Like the stock re-encode, drop detail until the scan fits. */
        for (unsigned limit = 64; pixels && !n && buffer_full && limit;
             limit /= 2) {
            input.coefficient_limit = limit;
            n = zj_encode(s, &h, opa + o, scan_cap, &input, 0, &buffer_full);
        }
        if (pixels) {
            trace_cxd_sa_jpeg(s->index, type, h.w, h.h, (uint32_t)(opa + o),
                              (uint32_t)n, rpt);
            zj_report(rpt, n, o + n);
            return;
        }
    }
    if (found) {
        size_t scan_cap = cap > o ? cap - o : 0;
        bool buffer_full;
        n = zj_encode(s, &h, type == 0x19 ? 0 : opa + o,
                      scan_cap, NULL, 0, &buffer_full);
        /*
         * The stock thumbnail buffer is smaller than some scene scans.
         * Keep the same tables and color while dropping higher coefficients.
         * Restrict the retry to the 160x120 still thumbnail.
         */
        if (type == 0x16 && h.w == 160 && h.h == 120 && s->jpeg_scene) {
            for (unsigned limit = 32; !n && buffer_full && limit; limit /= 2) {
                n = zj_encode(s, &h, opa + o, scan_cap, NULL, limit,
                              &buffer_full);
            }
        }
    }
    trace_cxd_sa_jpeg(s->index, type, h.w, h.h, (uint32_t)(opa + o),
                      (uint32_t)n, rpt);
    zj_report(rpt, n, o + n);
}

/* Estimate 0x1B (43AB689A) supplies geometry and Q tables directly. */
static void zj_estimate(CxdSaState *s, uint64_t cb)
{
    uint32_t rpt = sa_rd32(cb + 0x5C);
    ZjHdr h;
    size_t n = 0;

    zj_command_hdr(cb, &h);
    if (h.w && h.w <= UINT16_MAX && h.h) {
        n = zj_encode(NULL, &h, 0, SIZE_MAX, NULL, 0, NULL);
    }
    trace_cxd_sa_jpeg(s->index, 0x1B, h.w, h.h, 0, (uint32_t)n, rpt);
    zj_report(rpt, n, n);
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
        ApolloMosaic *m = s->mosaic;
        bool vertical_pano = h.h == 2160 && h.w >= 2160 && h.w <= 5536;
        bool horizontal_pano = h.h == 1856 && (h.w == 8192 || h.w == 12416);
        int frame_width = s->apollo_vertical ? APOLLO_FRAME_HEIGHT : APOLLO_FRAME_WIDTH;
        if (s->apollo_jpeg_scene &&
            (s->apollo_vertical ? vertical_pano : horizontal_pano)) {
            if (m && m->count > 1 && m->end - m->first > frame_width) {
                ZjScene panorama = {
                    .source = {
                        .pixels = &m->pixels[m->first * m->components],
                        .width = m->end - m->first,
                        .height = s->apollo_vertical ? APOLLO_FRAME_WIDTH : APOLLO_FRAME_HEIGHT,
                        .components = m->components,
                    },
                    .width = h.w,
                    .height = h.h,
                    .luma_pitch = APOLLO_CANVAS_WIDTH * m->components,
                };
                unsigned limit = 64;
                do {
                    panorama.coefficient_limit = limit;
                    n = zj_encode(s, &h, zj_pa(out), cap, &panorama, 0, NULL);
                    if (n || !vertical_pano || limit == 1) {
                        break;
                    }
                    limit /= 2;
                } while (true);
                qemu_log_mask(LOG_GUEST_ERROR,
                    "cxd90014-sa: Apollo mosaic %ux%u from %u frames, "
                    "scan %zu bytes, cap %u, coefficient limit %u\n",
                    panorama.source.width, panorama.source.height,
                    m->count, n, cap, limit);
                if (n) {
                    m->count = 0;
                }
            }
        } else {
            n = zj_encode(s, &h, zj_pa(out), cap, NULL, 0, NULL);
        }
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
    zj_basis_init();                        /* cs[x][u] = C(u) cos(..) / 2 */
    for (int y = 0; y < 8; y++) {           /* separable IDCT */
        for (int x = 0; x < 8; x++) {
            float a = 0;
            for (int u = 0; u < 8; u++) {
                a += zj_cs[x][u] * c[y * 8 + u];
            }
            t[y * 8 + x] = a;
        }
    }
    for (int x = 0; x < 8; x++) {
        for (int y = 0; y < 8; y++) {
            float a = 0;
            for (int v = 0; v < 8; v++) {
                a += zj_cs[y][v] * t[v * 8 + x];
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

/*
 * The playback command rotates a packed Cb/Y/Cr/Y rectangle clockwise.
 * The source and destination row pitches share word +0x20.
 * The two source luma samples of each destination pair come from
 * consecutive source rows, so their chroma is averaged.
 */
static void zj_rotate(CxdSaState *s, uint64_t cb)
{
    uint32_t width = sa_rd32(cb + 0x18);
    uint32_t height = sa_rd32(cb + 0x1c);
    uint32_t pitches = sa_rd32(cb + 0x20);
    uint32_t input_pitch = pitches & 0xffff;
    uint32_t output_pitch = pitches >> 16;
    uint32_t input = sa_rd32(cb + 0x34) & 0x3fffffffu;
    uint32_t output = sa_rd32(cb + 0x44) & 0x3fffffffu;
    uint32_t report = sa_rd32(cb + 0x5c);
    uint32_t mode = sa_rd32(cb + 0x128);
    bool index_layout = mode == 0x00100001;
    uint32_t portrait_base = sa_rd32(cb + 0x12c) & 0x3fffffffu;
    bool portrait_layout = mode == 0x003fc001 &&
        input_pitch == width &&
        input == (sa_rd32(cb + 0x124) & 0x3fffffffu) &&
        portrait_base && output >= portrait_base &&
        output - portrait_base < 2 * output_pitch;
    uint32_t rows = 0;

    if (input && output && width && height &&
        !(width & 1) && !(height & 1) &&
        width <= input_pitch && height <= output_pitch &&
        input_pitch <= 8192 && output_pitch <= 8192 &&
        sa_rd32(cb + 0x120) == 0x00400000 &&
        (index_layout || portrait_layout)) {
        g_autofree uint8_t *source = g_malloc((size_t)input_pitch * height * 2);
        g_autofree uint8_t *line = g_malloc(height * 2);
        cpu_physical_memory_read(zj_pa(input), source,
                                 (size_t)input_pitch * height * 2);

        for (uint32_t y = 0; y < width; y++) {
            for (uint32_t x = 0; x < height; x += 2) {
                size_t a = (size_t)(height - 1 - x) * input_pitch * 2;
                size_t b = a - input_pitch * 2;
                uint32_t pair = (y & ~1u) * 2;
                line[x * 2] = (source[a + pair] + source[b + pair] + 1) / 2;
                line[x * 2 + 1] = source[a + y * 2 + 1];
                line[x * 2 + 2] =
                    (source[a + pair + 2] + source[b + pair + 2] + 1) / 2;
                line[x * 2 + 3] = source[b + y * 2 + 1];
            }
            cpu_physical_memory_write(zj_pa(output) +
                                      (uint64_t)y * output_pitch * 2,
                                      line, height * 2);
        }
        rows = width;
        zj_report(report, rows, 0);
    }
    trace_cxd_sa_jpeg(s->index, 0x12, height, width,
                      (uint32_t)zj_pa(output), rows, report);
}

static bool sa_aac_ddr_range(uint32_t base, uint32_t length)
{
    return base >= 0x8C800000 && base < 0xA0000000 &&
           length && length <= 0xA0000000 - base;
}

static bool sa_aac_ring(const uint8_t *command, uint32_t type,
                        CxdSaAacRing *ring)
{
    ring->base = ldl_le_p(command + 8);
    ring->size = ldl_le_p(command + 12);
    return ldl_le_p(command) == type && ldl_le_p(command + 4) == 0x18 &&
           !ldl_le_p(command + 16) && !ldl_le_p(command + 20) &&
           sa_aac_ddr_range(ring->base, ring->size) &&
           !(ring->base & 0x1F) && !(ring->size & 0x1F);
}

static bool sa_aac_handle_setup(CxdSaState *s)
{
    uint32_t shared = s->sa3_aac_shared;
    uint8_t batch[0x5C];
    uint8_t idle[4] = { 0 };
    CxdSaAacSetup setup;

    if (!sa_aac_ddr_range(shared, 0x200) || (shared & 0x1F) ||
        sa_rd32(shared + 0x100) != 1 || sa_rd32(shared + 0x108) != 5) {
        return false;
    }

    cpu_physical_memory_read(shared + 0x10C, batch, sizeof(batch));
    if (ldl_le_p(batch) != 0x35 || ldl_le_p(batch + 4) != 8 ||
        !sa_aac_ring(batch + 0x08, 0x01, &setup.pcm) ||
        !sa_aac_ring(batch + 0x20, 0x03, &setup.es) ||
        !sa_aac_ring(batch + 0x38, 0x05, &setup.reports) ||
        ldl_le_p(batch + 0x50) != 0x38 ||
        ldl_le_p(batch + 0x54) != 0x0C ||
        ldl_le_p(batch + 0x58) != 3) {
        return false;
    }

    /*
     * Consume only the verified setup batch. The DSP-side ring positions
     * are initialized by the driver. No codec results are produced here.
     */
    s->aac_setup = setup;
    s->aac_pcm_read = 0;
    s->aac_status_index = 0;
    s->audio_ac3_active = false;
    cpu_physical_memory_write(shared + 0x100, idle, sizeof(idle));
    trace_cxd_sa_aac_setup(shared, s->aac_setup.pcm.base,
                           s->aac_setup.es.base, s->aac_setup.reports.base);
    return true;
}

static void sa_aac_service_heartbeat(CxdSaState *s)
{
    uint32_t shared = s->sa3_aac_shared;
    uint32_t poll;
    uint8_t counter[4];

    if (!s->sa3_aac_heartbeat || !sa_aac_ddr_range(shared, 0x430)) {
        return;
    }
    poll = sa_rd32(shared + 0x104);
    if (poll == s->aac_last_poll) {
        return;
    }
    s->aac_last_poll = poll;
    s->aac_heartbeat++;
    stl_le_p(counter, s->aac_heartbeat);
    cpu_physical_memory_write(shared + 0x42C, counter, sizeof(counter));
}

#define SA_AAC_SAMPLES_PER_AU 1024
#define SA_AAC_BATCH_AUS 4
#define SA_AAC_PCM_BYTES (SA_AAC_SAMPLES_PER_AU * SA_AAC_BATCH_AUS * 4)
#define SA_AC3_SAMPLES_PER_FRAME 1536
#define SA_AC3_FRAME_BYTES 768
#define SA_AUDIO_PCM_BYTES (SA_AC3_SAMPLES_PER_FRAME * SA_AAC_BATCH_AUS * 4)
#define SA_AAC_REPORT_SIZE 32

static unsigned int sa_audio_frame_samples(const CxdSaState *s)
{
    return s->audio_ac3_active ? SA_AC3_SAMPLES_PER_FRAME :
                                SA_AAC_SAMPLES_PER_AU;
}

typedef struct SaAacAccessUnit {
    const uint8_t *payload;
    uint32_t length;
} SaAacAccessUnit;

static void sa_aac_write_word(uint32_t address, uint32_t value)
{
    uint8_t word[4];

    stl_le_p(word, value);
    cpu_physical_memory_write(address, word, sizeof(word));
}

static uint32_t sa_aac_ring_offset(const CxdSaAacRing *ring, uint32_t address)
{
    if (address < ring->base || address - ring->base > ring->size) {
        return UINT32_MAX;
    }
    return (address - ring->base) % ring->size;
}

static void sa_aac_read_pcm(const CxdSaAacRing *ring, uint32_t offset,
                            uint8_t *pcm, uint32_t bytes)
{
    uint32_t first = MIN(ring->size - offset, bytes);

    cpu_physical_memory_read(ring->base + offset, pcm, first);
    if (first < bytes) {
        cpu_physical_memory_read(ring->base, pcm + first, bytes - first);
    }
}

static char *sa_audio_host_encode(const uint8_t *pcm, uint32_t bytes, bool ac3,
                                size_t *result_size)
{
    char *input = NULL, *output = NULL, *encoded = NULL;
    int input_fd, output_fd, status;
    input_fd = g_file_open_tmp("a5k-aac-pcm-XXXXXX", &input, NULL);
    if (input_fd < 0) {
        return NULL;
    }
    close(input_fd);
    output_fd = g_file_open_tmp("a5k-aac-es-XXXXXX", &output, NULL);
    if (output_fd >= 0) {
        const char *parameters[] = {
            "ffmpeg", "-nostdin", "-v", "error", "-threads", "1",
            "-f", "s16le", "-ar", "48000", "-ac", "2", "-i", input,
            "-c:a", ac3 ? "ac3" : "aac", "-b:a", ac3 ? "192k" : "128k",
            "-f", ac3 ? "ac3" : "adts", "-y", output,
        };
        g_auto(GStrv) argv = g_new0(char *, ARRAY_SIZE(parameters) + 1);

        close(output_fd);
        for (unsigned int i = 0; i < ARRAY_SIZE(parameters); i++) {
            argv[i] = g_strdup(parameters[i]);
        }
        if (g_file_set_contents(input, (const char *)pcm,
                                bytes, NULL) &&
            g_spawn_sync(NULL, argv, NULL,
                         G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                         G_SPAWN_STDERR_TO_DEV_NULL,
                         NULL, NULL, NULL, NULL, &status, NULL) &&
            g_spawn_check_exit_status(status, NULL)) {
            g_file_get_contents(output, &encoded, result_size, NULL);
        }
        unlink(output);
    }
    unlink(input);
    g_free(input);
    g_free(output);
    return encoded;
}

static bool sa_aac_parse_adts(const uint8_t *data, size_t length,
                             SaAacAccessUnit units[SA_AAC_BATCH_AUS],
                             unsigned int unit_count)
{
    /*
     * The host encoder returns one priming frame followed by one AU per
     * submitted block of up to 1024 samples. The native ES ring uses raw AAC AUs.
     */
    for (unsigned int i = 0; i <= unit_count; i++) {
        uint32_t packet_size;

        if (length < 7 || data[0] != 0xff || data[1] != 0xf1 ||
            data[2] != 0x4c || (data[3] >> 6) != 2 || (data[6] & 3)) {
            return false;
        }
        packet_size = ((data[3] & 3) << 11) |
                      (data[4] << 3) | (data[5] >> 5);
        if (packet_size <= 7 || packet_size > length) {
            return false;
        }
        if (i != 0) {
            units[i - 1] = (SaAacAccessUnit) { data + 7, packet_size - 7 };
        }
        data += packet_size;
        length -= packet_size;
    }
    return length == 0;
}

static bool sa_audio_parse_ac3(const uint8_t *data, size_t length,
                               SaAacAccessUnit units[SA_AAC_BATCH_AUS],
                               unsigned int unit_count)
{
    if (length != unit_count * SA_AC3_FRAME_BYTES) {
        return false;
    }
    for (unsigned int i = 0; i < unit_count; i++) {
        if (data[0] != 0x0B || data[1] != 0x77 || data[4] != 0x14) {
            return false;
        }
        units[i] = (SaAacAccessUnit) { data, SA_AC3_FRAME_BYTES };
        data += SA_AC3_FRAME_BYTES;
    }
    return true;
}

static void sa_aac_write_au(CxdSaState *s, const SaAacAccessUnit *unit,
                            bool is_final)
{
    const CxdSaAacRing *es = &s->aac_setup.es;
    const CxdSaAacRing *reports = &s->aac_setup.reports;
    uint8_t report[SA_AAC_REPORT_SIZE] = { 0 };
    uint32_t offset = s->aac_es_write - es->base;
    uint32_t first = MIN(unit->length, es->size - offset);

    cpu_physical_memory_write(s->aac_es_write, unit->payload, first);
    if (first < unit->length) {
        cpu_physical_memory_write(es->base, unit->payload + first,
                                  unit->length - first);
    }
    if (is_final) {
        report[3] = 0x80;
    }
    stl_le_p(report + 8, s->aac_sample_count);
    stl_le_p(report + 0x14, unit->length);
    cpu_physical_memory_write(s->aac_report_write, report, sizeof(report));
    s->aac_es_write = es->base + (offset + unit->length) % es->size;
    s->aac_report_write = reports->base +
        (s->aac_report_write - reports->base + sizeof(report)) % reports->size;
    s->aac_sample_count += sa_audio_frame_samples(s);
}

static bool sa_aac_encode_pending(CxdSaState *s, uint32_t sample_count,
                                  bool is_final)
{
    uint32_t shared = s->sa3_aac_shared;
    const CxdSaAacRing *pcm = &s->aac_setup.pcm;
    const CxdSaAacRing *es = &s->aac_setup.es;
    const CxdSaAacRing *reports = &s->aac_setup.reports;
    uint32_t bytes = sample_count * 4;
    unsigned int unit_count = DIV_ROUND_UP(sample_count,
                                           sa_audio_frame_samples(s));
    uint32_t pcm_write = sa_rd32(shared);
    uint32_t pcm_read = s->aac_pcm_read - pcm->base;
    uint32_t es_read = sa_aac_ring_offset(es, sa_rd32(shared + 8));
    uint32_t report_read = sa_aac_ring_offset(reports, sa_rd32(shared + 0x10));
    uint32_t es_free, report_free, es_bytes = 0;
    uint8_t samples[SA_AUDIO_PCM_BYTES];
    size_t encoded_size = 0;
    g_autofree char *encoded = NULL;
    SaAacAccessUnit units[SA_AAC_BATCH_AUS];

    /*
     * SetLpcmWp publishes an inclusive byte end. StartEncode initially
     * supplies an aligned start address, before input becomes available.
     */
    pcm_write += (pcm_write & 3) == 3;
    pcm_write = sa_aac_ring_offset(pcm, pcm_write);
    if (pcm_write == UINT32_MAX || es_read == UINT32_MAX ||
        report_read == UINT32_MAX || (pcm_write & 3) ||
        (report_read % SA_AAC_REPORT_SIZE) ||
        (pcm_write + pcm->size - pcm_read) % pcm->size < bytes) {
        return false;
    }

    es_free = (es_read + es->size - (s->aac_es_write - es->base) - 1) % es->size;
    report_free = (report_read + reports->size -
                   (s->aac_report_write - reports->base) - 1) % reports->size;
    if (es_free < 4096 || report_free < unit_count * SA_AAC_REPORT_SIZE) {
        return false;
    }

    if (s->audio_silent) {
        memset(samples, 0, bytes);
    } else {
        sa_aac_read_pcm(pcm, pcm_read, samples, bytes);
    }
    encoded = sa_audio_host_encode(samples, bytes, s->audio_ac3_active,
                                   &encoded_size);
    if (!encoded) {
        return false;
    }
    const uint8_t *data = (const uint8_t *)encoded;
    bool parsed = s->audio_ac3_active ?
        sa_audio_parse_ac3(data, encoded_size, units, unit_count) :
        sa_aac_parse_adts(data, encoded_size, units, unit_count);
    if (!parsed) {
        return false;
    }
    for (unsigned int i = 0; i < unit_count; i++) {
        es_bytes += units[i].length;
    }
    if (es_bytes > es_free) {
        return false;
    }

    for (unsigned int i = 0; i < unit_count; i++) {
        sa_aac_write_au(s, &units[i], is_final && i + 1 == unit_count);
    }
    s->aac_pcm_read = pcm->base + (pcm_read + bytes) % pcm->size;
    sa_aac_write_word(shared + 0x20, s->aac_pcm_read);
    sa_aac_write_word(shared + 0x28, s->aac_es_write);
    sa_aac_write_word(shared + 0x30, s->aac_report_write);
    return true;
}

static void sa_aac_finish_command(CxdSaState *s, uint32_t slot,
                                  uint32_t result)
{
    uint8_t status[32] = { 0 };

    stl_le_p(status + 8, result);
    cpu_physical_memory_write(slot, status, sizeof(status));
    sa_aac_write_word(slot, 1);
    s->aac_status_index = (s->aac_status_index + 1) % 10;
    sa_aac_write_word(s->sa3_aac_shared + 0x100, 0);
}

static bool sa_audio_silent_end(CxdSaState *s)
{
    uint32_t shared = s->sa3_aac_shared;
    uint8_t silence[SA_AC3_SAMPLES_PER_FRAME * 4] = { 0 };
    SaAacAccessUnit units[SA_AAC_BATCH_AUS];
    size_t size = 0;
    g_autofree char *encoded =
        sa_audio_host_encode(silence, sa_audio_frame_samples(s) * 4,
                             s->audio_ac3_active, &size);

    if (!encoded || !(s->audio_ac3_active ?
                      sa_audio_parse_ac3((uint8_t *)encoded, size, units, 1) :
                      sa_aac_parse_adts((uint8_t *)encoded, size, units, 1))) {
        return false;
    }
    sa_aac_write_au(s, &units[0], true);
    sa_aac_write_word(shared + 0x28, s->aac_es_write);
    sa_aac_write_word(shared + 0x30, s->aac_report_write);
    return true;
}

static void sa_aac_drain_to(CxdSaState *s, uint32_t slot,
                            uint32_t requested_samples)
{
    const uint32_t batch = sa_audio_frame_samples(s) * SA_AAC_BATCH_AUS;
    uint32_t remaining;

    if (!s->aac_pcm_read) {
        return;
    }
    if (requested_samples <= s->aac_sample_count) {
        /*
         * The requested end is already out.  The host still needs one report
         * with the end bit, so add a silent AU after it [H].
         */
        if (sa_audio_silent_end(s)) {
            s->aac_pcm_read = 0;
            sa_aac_finish_command(s, slot, 0x44);
        }
        return;
    }
    remaining = requested_samples - s->aac_sample_count;
    if (sa_aac_encode_pending(s, MIN(remaining, batch), remaining <= batch) &&
        remaining <= batch) {
        s->aac_pcm_read = 0;
        sa_aac_finish_command(s, slot, 0x44);
    }
}

static void sa_aac_handle_codec(CxdSaState *s)
{
    uint32_t shared = s->sa3_aac_shared;

    if (sa_rd32(shared + 0x100) == 1) {
        uint8_t command[0x24];
        uint32_t slot = shared + 0x200 + 32 * s->aac_status_index;
        uint32_t pcm_start;

        if (sa_rd32(shared + 0x108) != 1 || sa_rd32(slot) != 0) {
            return;
        }
        cpu_physical_memory_read(shared + 0x10C, command, sizeof(command));
        if (ldl_le_p(command) == 0x43 && ldl_le_p(command + 4) == 0x0C) {
            qemu_log_mask(LOG_UNIMP, "cxd90014-sa3: audio end at sample %u, "
                          "published %u\n", ldl_le_p(command + 8),
                          s->aac_sample_count);
            sa_aac_drain_to(s, slot, ldl_le_p(command + 8));
            return;
        }
        /* Both codecs use 0x41 and share the command and report rings. */
        static const uint32_t aac_stereo[] = { 0, 1, 0, 0xA, 0, 1 };
        static const uint32_t ac3_stereo[] = { 0, 0, 0, 1, 4, 0 };
        bool aac = s->sa3_aac_encode;
        bool ac3 = s->sa3_ac3_encode;

        for (unsigned int i = 0; i < ARRAY_SIZE(aac_stereo); i++) {
            uint32_t parameter = ldl_le_p(command + 0x0C + 4 * i);

            if (i == 2 && parameter == 1) {
                /* With Audio Recording Off: the multiplexer still wants sound */
                parameter = 0;
            }
            aac &= parameter == aac_stereo[i];
            ac3 &= parameter == ac3_stereo[i];
        }
        pcm_start = ldl_le_p(command + 8);
        if (ldl_le_p(command) != 0x41 ||
            ldl_le_p(command + 4) != sizeof(command) ||
            (pcm_start & 3) || pcm_start < s->aac_setup.pcm.base ||
            pcm_start - s->aac_setup.pcm.base >= s->aac_setup.pcm.size ||
            (!aac && !ac3) ||
            s->aac_setup.pcm.size <= (ac3 ? SA_AUDIO_PCM_BYTES :
                                     SA_AAC_PCM_BYTES) ||
            s->aac_setup.reports.size % SA_AAC_REPORT_SIZE) {
            return;
        }

        s->audio_ac3_active = ac3;
        s->audio_silent = ldl_le_p(command + 0x14) == 1;
        s->aac_pcm_read = pcm_start;
        s->aac_es_write = s->aac_setup.es.base;
        s->aac_report_write = s->aac_setup.reports.base;
        s->aac_sample_count = 0;
        sa_aac_write_word(shared + 0x20, s->aac_pcm_read);
        sa_aac_finish_command(s, slot, 0x42);
    }
    if (s->aac_pcm_read) {
        sa_aac_encode_pending(s, sa_audio_frame_samples(s) * SA_AAC_BATCH_AUS,
                              false);
    }
}

#include "cxd90014_sa_avcsyn.c.inc"
#include "cxd90014_sa_avcdec.c.inc"
#include "cxd90014_sa_aacdec.c.inc"

static void zj_done(CxdSaState *s, int ch)
{
    uint32_t w0 = R(zj_mbox[ch]), w1 = R(zj_mbox[ch] + 4);
    unsigned type = (w0 >> 8) & 0xFF;

    s->zj_busy[ch] = false;
    if (ch == 2 && sa_aacd_service(s)) {
        R(SA_DOORBELL) &= ~0x000000FFu;
        return;
    }
    if (ch == 2 && s->sa3_aac_shared) {
        sa_aac_service_heartbeat(s);
        if (s->sa3_aac_setup &&
            (sa_aac_handle_setup(s) || s->aac_setup.pcm.size)) {
            if ((s->sa3_aac_encode || s->sa3_ac3_encode) &&
                sa_aac_ddr_range(s->sa3_aac_shared, 0x440)) {
                sa_aac_handle_codec(s);
            }
            R(SA_DOORBELL) &= ~0x000000FFu;
            return;
        }
    }

    zj_dump(s, zj_pa(w1), type);
    if (s->avc_program && ch == 0 && w0 == 1 && w1 != 0) {
        /* The AVC client polls mailbox A for initialization completion. */
        s->avc_initialized = true;
    }
    switch (type) {
    case 0x14:
    case 0x16:
    case 0x19:                      /* tanz encode: same command buffer */
        zj_jpeg(s, zj_pa(w1), type);
        break;
    case 0x1B:
        zj_estimate(s, zj_pa(w1));
        break;
    case 0x11:
        zj_decode(s, zj_pa(w1));
        break;
    case 0x12:
        zj_rotate(s, zj_pa(w1));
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
    /*
     * A strip is streamed in by the VFX and SPICA transfers that the engine
     * starts after this doorbell, so it cannot finish before them.  If it
     * does, the engine submits the next strip while the AIF channel is still
     * on, is refused, and repeats the whole pass
     * (docs/RE/emulator/RE_INTERMITTENT_FAULTS.md section 3).
     */
    unsigned type = (R(zj_mbox[ch]) >> 8) & 0xFF;
    uint32_t delay_us = type == 0x18 || type == 0x19 ?
                        MAX(s->strip_delay_us, s->delay_us) : s->delay_us;

    timer_mod(s->zj_t[ch], qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              (int64_t)delay_us * SCALE_US);
}

static void sa_trace_avc_input(CxdSaState *s)
{
    uint32_t sequence = R(0x118);
    uint32_t base = R(0x114);
    uint32_t slot;
    uint32_t source;
    uint8_t row[2880];
    unsigned nonzero = 0;

    if (!trace_event_get_state_backends(TRACE_CXD_SA_AVC_INPUT) ||
        !sequence || base != 0x198070a0) {
        return;
    }
    slot = base + 0x11c + ((sequence - 1) & 7) * 0x900;
    source = sa_rd32(zj_pa(slot));
    if (source < 0x1d000000 || source > 0x1effffff) {
        return;
    }
    for (unsigned y = 0; y < 1080; y++) {
        cpu_physical_memory_read(zj_pa(source) + y * sizeof(row), row,
                                 sizeof(row));
        for (size_t x = 0; x < sizeof(row); x++) {
            nonzero += row[x] != 0;
        }
    }
    trace_cxd_sa_avc_input(sequence, source, nonzero);
}

/* Diagnostic fixture for the firmware's report-to-mux path. */
static const uint8_t avc_idr_fixture[] = {
    0x00, 0x00, 0x00, 0x01, 0x09, 0x10, 0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x28, 0xdc, 0x05,
    0xa0, 0x22, 0x7e, 0x5c, 0x39, 0xa8, 0x10, 0x10, 0x2a, 0x00, 0x00, 0x03, 0x00, 0x02, 0x00, 0x00,
    0x03, 0x00, 0x78, 0x1e, 0x30, 0x67, 0x00, 0x00, 0x00, 0x01, 0x68, 0xce, 0x0f, 0xc8, 0x00, 0x00,
    0x01, 0x06, 0x05, 0xff, 0xff, 0x4e, 0xdc, 0x45, 0xe9, 0xbd, 0xe6, 0xd9, 0x48, 0xb7, 0x96, 0x2c,
    0xd8, 0x20, 0xd9, 0x23, 0xee, 0xef, 0x78, 0x32, 0x36, 0x34, 0x20, 0x2d, 0x20, 0x63, 0x6f, 0x72,
    0x65, 0x20, 0x31, 0x36, 0x34, 0x20, 0x72, 0x33, 0x31, 0x30, 0x38, 0x20, 0x33, 0x31, 0x65, 0x31,
    0x39, 0x66, 0x39, 0x20, 0x2d, 0x20, 0x48, 0x2e, 0x32, 0x36, 0x34, 0x2f, 0x4d, 0x50, 0x45, 0x47,
    0x2d, 0x34, 0x20, 0x41, 0x56, 0x43, 0x20, 0x63, 0x6f, 0x64, 0x65, 0x63, 0x20, 0x2d, 0x20, 0x43,
    0x6f, 0x70, 0x79, 0x6c, 0x65, 0x66, 0x74, 0x20, 0x32, 0x30, 0x30, 0x33, 0x2d, 0x32, 0x30, 0x32,
    0x33, 0x20, 0x2d, 0x20, 0x68, 0x74, 0x74, 0x70, 0x3a, 0x2f, 0x2f, 0x77, 0x77, 0x77, 0x2e, 0x76,
    0x69, 0x64, 0x65, 0x6f, 0x6c, 0x61, 0x6e, 0x2e, 0x6f, 0x72, 0x67, 0x2f, 0x78, 0x32, 0x36, 0x34,
    0x2e, 0x68, 0x74, 0x6d, 0x6c, 0x20, 0x2d, 0x20, 0x6f, 0x70, 0x74, 0x69, 0x6f, 0x6e, 0x73, 0x3a,
    0x20, 0x63, 0x61, 0x62, 0x61, 0x63, 0x3d, 0x30, 0x20, 0x72, 0x65, 0x66, 0x3d, 0x31, 0x20, 0x64,
    0x65, 0x62, 0x6c, 0x6f, 0x63, 0x6b, 0x3d, 0x30, 0x3a, 0x30, 0x3a, 0x30, 0x20, 0x61, 0x6e, 0x61,
    0x6c, 0x79, 0x73, 0x65, 0x3d, 0x30, 0x3a, 0x30, 0x20, 0x6d, 0x65, 0x3d, 0x64, 0x69, 0x61, 0x20,
    0x73, 0x75, 0x62, 0x6d, 0x65, 0x3d, 0x30, 0x20, 0x70, 0x73, 0x79, 0x3d, 0x31, 0x20, 0x70, 0x73,
    0x79, 0x5f, 0x72, 0x64, 0x3d, 0x31, 0x2e, 0x30, 0x30, 0x3a, 0x30, 0x2e, 0x30, 0x30, 0x20, 0x6d,
    0x69, 0x78, 0x65, 0x64, 0x5f, 0x72, 0x65, 0x66, 0x3d, 0x30, 0x20, 0x6d, 0x65, 0x5f, 0x72, 0x61,
    0x6e, 0x67, 0x65, 0x3d, 0x31, 0x36, 0x20, 0x63, 0x68, 0x72, 0x6f, 0x6d, 0x61, 0x5f, 0x6d, 0x65,
    0x3d, 0x31, 0x20, 0x74, 0x72, 0x65, 0x6c, 0x6c, 0x69, 0x73, 0x3d, 0x30, 0x20, 0x38, 0x78, 0x38,
    0x64, 0x63, 0x74, 0x3d, 0x30, 0x20, 0x63, 0x71, 0x6d, 0x3d, 0x30, 0x20, 0x64, 0x65, 0x61, 0x64,
    0x7a, 0x6f, 0x6e, 0x65, 0x3d, 0x32, 0x31, 0x2c, 0x31, 0x31, 0x20, 0x66, 0x61, 0x73, 0x74, 0x5f,
    0x70, 0x73, 0x6b, 0x69, 0x70, 0x3d, 0x31, 0x20, 0x63, 0x68, 0x72, 0x6f, 0x6d, 0x61, 0x5f, 0x71,
    0x70, 0x5f, 0x6f, 0x66, 0x66, 0x73, 0x65, 0x74, 0x3d, 0x30, 0x20, 0x74, 0x68, 0x72, 0x65, 0x61,
    0x64, 0x73, 0x3d, 0x31, 0x32, 0x20, 0x6c, 0x6f, 0x6f, 0x6b, 0x61, 0x68, 0x65, 0x61, 0x64, 0x5f,
    0x74, 0x68, 0x72, 0x65, 0x61, 0x64, 0x73, 0x3d, 0x32, 0x20, 0x73, 0x6c, 0x69, 0x63, 0x65, 0x64,
    0x5f, 0x74, 0x68, 0x72, 0x65, 0x61, 0x64, 0x73, 0x3d, 0x30, 0x20, 0x6e, 0x72, 0x3d, 0x30, 0x20,
    0x64, 0x65, 0x63, 0x69, 0x6d, 0x61, 0x74, 0x65, 0x3d, 0x31, 0x20, 0x69, 0x6e, 0x74, 0x65, 0x72,
    0x6c, 0x61, 0x63, 0x65, 0x64, 0x3d, 0x30, 0x20, 0x62, 0x6c, 0x75, 0x72, 0x61, 0x79, 0x5f, 0x63,
    0x6f, 0x6d, 0x70, 0x61, 0x74, 0x3d, 0x30, 0x20, 0x63, 0x6f, 0x6e, 0x73, 0x74, 0x72, 0x61, 0x69,
    0x6e, 0x65, 0x64, 0x5f, 0x69, 0x6e, 0x74, 0x72, 0x61, 0x3d, 0x30, 0x20, 0x62, 0x66, 0x72, 0x61,
    0x6d, 0x65, 0x73, 0x3d, 0x30, 0x20, 0x77, 0x65, 0x69, 0x67, 0x68, 0x74, 0x70, 0x3d, 0x30, 0x20,
    0x6b, 0x65, 0x79, 0x69, 0x6e, 0x74, 0x3d, 0x31, 0x20, 0x6b, 0x65, 0x79, 0x69, 0x6e, 0x74, 0x5f,
    0x6d, 0x69, 0x6e, 0x3d, 0x31, 0x20, 0x73, 0x63, 0x65, 0x6e, 0x65, 0x63, 0x75, 0x74, 0x3d, 0x30,
    0x20, 0x69, 0x6e, 0x74, 0x72, 0x61, 0x5f, 0x72, 0x65, 0x66, 0x72, 0x65, 0x73, 0x68, 0x3d, 0x30,
    0x20, 0x72, 0x63, 0x3d, 0x63, 0x72, 0x66, 0x20, 0x6d, 0x62, 0x74, 0x72, 0x65, 0x65, 0x3d, 0x30,
    0x20, 0x63, 0x72, 0x66, 0x3d, 0x32, 0x33, 0x2e, 0x30, 0x20, 0x71, 0x63, 0x6f, 0x6d, 0x70, 0x3d,
    0x30, 0x2e, 0x36, 0x30, 0x20, 0x71, 0x70, 0x6d, 0x69, 0x6e, 0x3d, 0x30, 0x20, 0x71, 0x70, 0x6d,
    0x61, 0x78, 0x3d, 0x36, 0x39, 0x20, 0x71, 0x70, 0x73, 0x74, 0x65, 0x70, 0x3d, 0x34, 0x20, 0x69,
    0x70, 0x5f, 0x72, 0x61, 0x74, 0x69, 0x6f, 0x3d, 0x31, 0x2e, 0x34, 0x30, 0x20, 0x61, 0x71, 0x3d,
    0x30, 0x00, 0x80, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x3a, 0x26, 0x28, 0x00, 0x08, 0x6f, 0x49,
    0xc9, 0xc9, 0xc9, 0xc9, 0xc9, 0xc9, 0xc9, 0xc9, 0xc9, 0xc9, 0xc3, 0x18, 0x0e, 0x04, 0xa4, 0x2a,
    0x67, 0xc1, 0xd0, 0x98, 0x83, 0xa1, 0x31, 0xf0, 0x74, 0x26, 0x20, 0xe8, 0x4c, 0x08, 0x00, 0x06,
    0x00, 0xb1, 0x15, 0x81, 0xc0, 0x02, 0x05, 0x08, 0xb9, 0x0e, 0x00, 0x10, 0x28, 0x45, 0xc8, 0x36,
    0x77, 0x25, 0x67, 0x70, 0x99, 0x60, 0x32, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72,
    0x72, 0x71, 0x98, 0x0e, 0x00, 0x02, 0x00, 0x80, 0x0a, 0x18, 0x55, 0x30, 0x40, 0x00, 0x10, 0x23,
    0x00, 0x01, 0x00, 0x68, 0x80, 0x00, 0x20, 0x34, 0x00, 0x07, 0xc1, 0xc0, 0x00, 0xa0, 0x00, 0x08,
    0x02, 0xb1, 0x07, 0x00, 0x02, 0x80, 0x00, 0x20, 0x0a, 0xc4, 0x1c, 0x00, 0x09, 0x80, 0x01, 0x18,
    0x83, 0x80, 0x01, 0x30, 0x00, 0x23, 0x02, 0x38, 0xff, 0x27, 0x27, 0x27, 0x27, 0x27, 0x27, 0x27,
    0x27, 0x27, 0x27, 0x27, 0x0c, 0x60, 0x38, 0x04, 0xe0, 0x10, 0x25, 0x33, 0xc1, 0xd0, 0x4c, 0x60,
    0xe8, 0x26, 0x3e, 0x0e, 0x82, 0x62, 0x0e, 0x82, 0x62, 0x20, 0x00, 0x08, 0x16, 0x00, 0x00, 0x80,
    0x8c, 0x40, 0x04, 0xd8, 0x1c, 0x00, 0x20, 0x40, 0x8b, 0x90, 0xe0, 0x01, 0x02, 0x04, 0x5c, 0x83,
    0x53, 0xb9, 0x2a, 0x9d, 0xc2, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72,
    0x71, 0x18, 0x38, 0x00, 0x08, 0x11, 0x00, 0x00, 0x80, 0x3f, 0x10, 0x00, 0x04, 0x1a, 0x40, 0x00,
    0x41, 0x32, 0x20, 0x00, 0x08, 0x45, 0x80, 0x00, 0x83, 0x74, 0x9c, 0x9c, 0x9c, 0x9c, 0x9c, 0x9c,
    0x9c, 0x9c, 0x9c, 0x9c, 0x9c, 0x9c, 0x31, 0x80, 0xe0, 0x13, 0x00, 0x40, 0x12, 0x99, 0x07, 0x41,
    0x31, 0x07, 0x41, 0x31, 0xf8, 0x3a, 0x09, 0x88, 0x3a, 0x09, 0x8f, 0x10, 0x00, 0x04, 0x0b, 0x00,
    0x00, 0x41, 0x0e, 0x20, 0x02, 0x09, 0x03, 0x80, 0x04, 0x0a, 0x11, 0x73, 0x0e, 0x00, 0x10, 0x28,
    0x45, 0xcc, 0x1b, 0x3b, 0x99, 0x59, 0xdc, 0xc9, 0xc9, 0xc9, 0xc9, 0xc9, 0xc9, 0xc9, 0xc9, 0xc9,
    0xc9, 0xc9, 0xc9, 0xc6, 0x60, 0x38, 0x00, 0x08, 0x01, 0x00, 0x60, 0xa0, 0x3a, 0x98, 0x20, 0x00,
    0x08, 0x11, 0x80, 0x00, 0x84, 0x84, 0x40, 0x00, 0x10, 0x1a, 0x00, 0x01, 0x07, 0x78, 0x38, 0x00,
    0x14, 0x00, 0x01, 0x00, 0x56, 0x30, 0x70, 0x00, 0x28, 0x00, 0x02, 0x00, 0xac, 0x41, 0xc0, 0x00,
    0x98, 0x00, 0x11, 0x8c, 0x1c, 0x00, 0x09, 0x80, 0x01, 0x18, 0x88, 0xf7, 0x93, 0x93, 0x93, 0x93,
    0x93, 0x93, 0x93, 0x93, 0x93, 0x93, 0x93, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e,
    0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9,
    0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a,
    0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7,
    0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e,
    0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0x9b, 0x14, 0x00, 0x04, 0xaa, 0x63, 0x80,
    0x00, 0x85, 0x64, 0x70, 0x00, 0x10, 0x01, 0xb5, 0xb5, 0xb5, 0xb5, 0xb5, 0xb5, 0xb5, 0xb5, 0xb5,
    0xb5, 0xb5, 0x85, 0xd4, 0x07, 0x02, 0x52, 0x15, 0x33, 0xe2, 0x40, 0xb1, 0x12, 0x05, 0x8f, 0x89,
    0x02, 0xc4, 0x48, 0x16, 0x04, 0x00, 0x03, 0x00, 0x58, 0x8a, 0xc0, 0xe0, 0x01, 0x02, 0x84, 0x5c,
    0x87, 0x00, 0x08, 0x14, 0x22, 0xe4, 0x1b, 0x3b, 0x92, 0xb3, 0xb8, 0xd4, 0x5d, 0xad, 0xad, 0xad,
    0xad, 0xad, 0xad, 0xad, 0xad, 0xad, 0xad, 0xac, 0x5a, 0x80, 0xe0, 0x00, 0x20, 0x5e, 0x00, 0x02,
    0x02, 0x40, 0x0f, 0x0f, 0x26, 0x08, 0x00, 0x02, 0x00, 0x20, 0x12, 0x20, 0x00, 0x08, 0x04, 0x80,
    0x13, 0x07, 0x02, 0x01, 0x58, 0x83, 0x81, 0x00, 0xac, 0x41, 0xc0, 0x08, 0x01, 0x58, 0x83, 0x80,
    0x10, 0x02, 0xb0, 0x75, 0xfa, 0xd6, 0xd6, 0xd6, 0xd6, 0xd6, 0xd6, 0xd6, 0xd6, 0xd6, 0xd6, 0xd6,
    0x17, 0x50, 0x1c, 0x00, 0x04, 0x01, 0x80, 0x1c, 0x00, 0x0e, 0x01, 0x74, 0xcf, 0x07, 0x00, 0x40,
    0x11, 0x88, 0x38, 0x02, 0x00, 0x8c, 0x7c, 0x1c, 0x01, 0x00, 0x46, 0x20, 0xe0, 0x08, 0x02, 0x31,
    0x10, 0x00, 0x04, 0x04, 0x80, 0x03, 0xc4, 0x00, 0x01, 0x01, 0xe0, 0x00, 0x10, 0x03, 0xc0, 0xe0,
    0x46, 0x32, 0xe4, 0x38, 0x11, 0x8c, 0xb9, 0x03, 0x80, 0x10, 0x41, 0x57, 0x21, 0xc0, 0x08, 0x20,
    0xab, 0x87, 0x5b, 0xda, 0xda, 0xda, 0xda, 0xda, 0xda, 0xda, 0xda, 0xda, 0xda, 0xda, 0xce, 0xa0,
    0xe0, 0x00, 0x21, 0xe6, 0x00, 0x02, 0x1a, 0xdc, 0x40, 0x00, 0x10, 0x01, 0x00, 0x91, 0x00, 0x00,
    0x41, 0x18, 0x00, 0x04, 0x0a, 0xed, 0x6d, 0x6d, 0x6d, 0x6d, 0x6d, 0x6d, 0x6d, 0x6d, 0x6d, 0x6d,
    0x6d, 0x61, 0x6c, 0x07, 0x00, 0x01, 0x01, 0x60, 0x00, 0x60, 0x00, 0x10, 0x32, 0x15, 0x4c, 0x83,
    0x80, 0x01, 0x10, 0x00, 0x46, 0x20, 0xe0, 0x00, 0x44, 0x00, 0x11, 0x8f, 0x83, 0x80, 0x01, 0x10,
    0x00, 0x46, 0x20, 0xe0, 0x00, 0x44, 0x00, 0x11, 0x8f, 0x08, 0x00, 0x09, 0x88, 0x2e, 0x80, 0x60,
    0x00, 0x10, 0x43, 0x03, 0x00, 0x24, 0x0e, 0x46, 0x4b, 0x98, 0x72, 0x32, 0x5c, 0xc0, 0xe0, 0x00,
    0x81, 0x02, 0x6e, 0x61, 0xc0, 0x01, 0x02, 0x04, 0xdc, 0xda, 0xda, 0xda, 0xda, 0xda, 0xda, 0xda,
    0xda, 0xda, 0xda, 0xda, 0xda, 0xc8, 0xa0, 0x38, 0x00, 0x08, 0x52, 0x80, 0x00, 0x84, 0x48, 0x00,
    0x08, 0x26, 0x80, 0x00, 0x89, 0x22, 0x63, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b,
    0x5b, 0x5b, 0x5a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0x9e, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0x9e, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xa7, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0x7a, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xb8, 0x5b, 0x01, 0xc0, 0x04, 0x40, 0xf2, 0xd2, 0xdf,
    0xe0, 0xf0, 0x66, 0x41, 0xe0, 0xcc, 0xf0, 0x78, 0x33, 0x20, 0xf0, 0x66, 0x71, 0x00, 0x00, 0x40,
    0x48, 0x00, 0x3a, 0x10, 0x00, 0x23, 0xac, 0x0e, 0x04, 0x63, 0x25, 0x87, 0x02, 0x31, 0x92, 0xf0,
    0x3d, 0x14, 0xb0, 0xf4, 0x52, 0xc5, 0xad, 0x7f, 0xc4, 0x93, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b,
    0x5b, 0x5b, 0x5b, 0x58, 0x5d, 0x40, 0x11, 0x64, 0x69, 0x91, 0xc7, 0xbe, 0x24, 0x0b, 0x11, 0x20,
    0x58, 0xf8, 0x13, 0x28, 0xd7, 0x6a, 0xf8, 0x40, 0x4a, 0x33, 0xc5, 0xc4, 0x0e, 0x00, 0x10, 0x28,
    0x45, 0xc8, 0x01, 0x0d, 0x11, 0x96, 0x27, 0xca, 0x4e, 0xed, 0x06, 0xce, 0xe4, 0xd7, 0xfd, 0x0b,
    0x50, 0x38, 0x92, 0x6a, 0x55, 0x78, 0x34, 0xd7, 0x81, 0x20, 0x9a, 0xda, 0xc2, 0xee, 0x00, 0x08,
    0x08, 0x46, 0x87, 0x77, 0x80, 0xfd, 0xa9, 0x93, 0xa7, 0x4c, 0x7c, 0x01, 0xee, 0x70, 0xb9, 0xfe,
    0x00, 0x82, 0x03, 0x1d, 0xc4, 0x01, 0x02, 0xad, 0x4d, 0xb5, 0x16, 0x00, 0x02, 0x00, 0x00, 0x03,
    0x00, 0x20, 0x5e, 0x64, 0xb0, 0x00, 0x10, 0x02, 0x00, 0x01, 0x02, 0xd6, 0x30, 0x70, 0x00, 0x10,
    0x00, 0x00, 0x03, 0x01, 0x02, 0xf3, 0x20, 0xe0, 0x00, 0x20, 0x00, 0x00, 0x03, 0x02, 0x05, 0xe6,
    0x70, 0x1a, 0x15, 0x37, 0x80, 0x08, 0xef, 0xfa, 0x27, 0xe2, 0x3f, 0x00, 0x10, 0x35, 0x4c, 0xd5,
    0x0c, 0xf7, 0x9b, 0x1f, 0x7d, 0xf7, 0xdf, 0x7d, 0xf0, 0xbb, 0x80, 0x02, 0x0c, 0x84, 0x01, 0x52,
    0x94, 0x20, 0x60, 0x8b, 0x0f, 0x69, 0xf1, 0x8b, 0x0f, 0xff, 0x83, 0x80, 0x20, 0x08, 0x67, 0x08,
    0x01, 0x31, 0x8e, 0x10, 0x00, 0x23, 0x31, 0xbc, 0x00, 0x92, 0x32, 0x1a, 0x95, 0x88, 0x04, 0xdd,
    0xae, 0x00, 0x39, 0x23, 0x20, 0xca, 0x2a, 0x18, 0x3b, 0x76, 0x85, 0xaf, 0xff, 0x8d, 0x3f, 0x43,
    0x44, 0x34, 0xd6, 0xd6, 0xd6, 0xd6, 0xd6, 0x16, 0x50, 0x00, 0x40, 0x00, 0x60, 0x28, 0xc0, 0x5f,
    0xcf, 0x63, 0xf0, 0xdc, 0xd8, 0xd8, 0xde, 0x2b, 0x4d, 0xac, 0xff, 0x07, 0x00, 0x03, 0x80, 0x00,
    0x20, 0x3a, 0x64, 0x1c, 0x10, 0x63, 0x38, 0x38, 0x20, 0xc6, 0x41, 0xc1, 0x06, 0x33, 0x84, 0x04,
    0x05, 0x48, 0xc0, 0xa0, 0x7c, 0x4c, 0x00, 0xce, 0x59, 0x10, 0x95, 0xc3, 0xee, 0xd1, 0x00, 0x27,
    0x1e, 0x5e, 0x02, 0x2a, 0xd8, 0xc3, 0xa2, 0x13, 0x1c, 0xb6, 0xa6, 0x24, 0xd6, 0xd6, 0xd6, 0xd6,
    0x16, 0x70, 0x00, 0x49, 0xb0, 0x2c, 0x22, 0x1a, 0xd7, 0xb8, 0x15, 0x96, 0x8d, 0xbb, 0xfe, 0x0e,
    0x08, 0x31, 0x90, 0x70, 0x41, 0x8c, 0xe0, 0x0a, 0x09, 0xe4, 0x01, 0x60, 0xa6, 0xda, 0x8b, 0x81,
    0x99, 0x2c, 0x02, 0x00, 0xac, 0x61, 0x00, 0x01, 0x27, 0x0f, 0xc1, 0x00, 0x01, 0x60, 0x43, 0xcf,
    0xc1, 0x95, 0x2c, 0x00, 0x20, 0xa4, 0x64, 0x46, 0x0d, 0x1c, 0xe3, 0xe0, 0x70, 0x23, 0x15, 0x2c,
    0x01, 0xc9, 0x22, 0x44, 0x41, 0x8f, 0xc5, 0xff, 0xfb, 0xc1, 0x6a, 0x1d, 0xcb, 0x2e, 0x32, 0x64,
    0xa6, 0x7d, 0xcd, 0x1c, 0xd3, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b, 0x5b, 0x58, 0x59, 0xc0, 0x02,
    0x30, 0x31, 0xb2, 0x32, 0x20, 0x07, 0x85, 0x29, 0x9f, 0xe0, 0xf0, 0x33, 0x20, 0x40, 0x8d, 0x5b,
    0xb5, 0x4b, 0x10, 0x13, 0x1c, 0x69, 0xf0, 0x80, 0x04, 0x56, 0x30, 0x21, 0x32, 0x2c, 0x00, 0x32,
    0xab, 0x36, 0x88, 0x35, 0x29, 0xcc, 0x1e, 0x00, 0xc7, 0x9e, 0xcc, 0x80, 0xf7, 0xdf, 0x0b, 0x60,
    0x08, 0x00, 0x01, 0x00, 0x10, 0x0c, 0x10, 0x05, 0xd1, 0x8a, 0x99, 0x9a, 0xdf, 0x9f, 0xe9, 0xa7,
    0x83, 0x80, 0x01, 0x50, 0x00, 0x10, 0x06, 0x32, 0x0e, 0x00, 0x05, 0x40, 0x00, 0x40, 0x18, 0xce,
    0x12, 0x93, 0x08, 0x02, 0x73, 0x9b, 0x81, 0xc8, 0x89, 0x2f, 0x81, 0xc0, 0x01, 0x02, 0x84, 0xcb,
    0x3a, 0xd3, 0x26, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb6, 0xb0, 0xb3, 0x80,
    0x02, 0x13, 0x38, 0x37, 0x9c, 0x31, 0x75, 0x97, 0x5c, 0x29, 0xe9, 0xe1, 0x29, 0xef, 0xf8, 0x38,
    0x00, 0x15, 0x00, 0x01, 0x00, 0x63, 0x20, 0x0a, 0x00, 0x94, 0xe4, 0x01, 0x03, 0x1d, 0x36, 0xd5,
    0x2c, 0x00, 0x09, 0x00, 0x01, 0xd8, 0x7c, 0x99, 0x12, 0x4c, 0xf0, 0x80, 0x90, 0xa5, 0x08, 0x00,
    0x0d, 0x81, 0xc5, 0x35, 0x80, 0x08, 0x8c, 0xad, 0x92, 0x21, 0x29, 0xf8, 0x00, 0x56, 0x66, 0x46,
    0x0d, 0xd8, 0xc1, 0xd2, 0x59, 0xe2, 0x03, 0x7d, 0xf7, 0xc7, 0xe0, 0x0c, 0x2f, 0x10, 0xd5, 0xb9,
    0xf7, 0xff, 0x8d, 0xf1, 0xc9, 0x93, 0x85, 0x8d, 0xe6, 0x24, 0xfb, 0xe3, 0xf0, 0x47, 0xb4, 0xff,
    0x7f, 0xfe, 0x37, 0xd3, 0x96, 0x1e, 0x03, 0xab, 0xa5, 0x9f, 0x7d, 0xf1, 0xd8, 0x00, 0x20, 0x00,
    0xc0, 0xa2, 0x03, 0x7c, 0x72, 0x55, 0xc1, 0x59, 0x51, 0x51, 0x59, 0x58, 0x08, 0x12, 0x86, 0x1f,
    0xf3, 0x50, 0x1c, 0x00, 0x0f, 0x80, 0x00, 0x81, 0x21, 0x91, 0x36, 0x30, 0x70, 0x00, 0x3e, 0x00,
    0x02, 0x04, 0x86, 0x41, 0xc0, 0x00, 0xf8, 0x00, 0x08, 0x12, 0x19, 0xdf, 0x7d, 0xf7, 0xdf, 0x7d,
    0xf7, 0xdf, 0x7d, 0xf7, 0xcd, 0xda, 0x96, 0x96, 0x96, 0x96, 0x96, 0x96, 0x96, 0x96, 0x96, 0x96,
    0x96, 0xd6, 0x96, 0x96, 0x96, 0x29, 0xc5, 0xc9, 0x7f, 0xee, 0xf9, 0xdf, 0x5d, 0x75, 0xd7, 0x5d,
    0x75, 0xd7, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x14, 0xe2, 0xe4, 0xbf, 0xfc, 0x1e, 0x87,
    0x5d, 0x75, 0xd7, 0x5d, 0xad, 0x2d, 0x2d, 0x2d, 0x2d, 0x2d, 0x2d, 0x2d, 0x2d, 0x2c, 0x53, 0xc4,
    0xaa, 0x1f, 0xe0, 0xe8, 0x75, 0xd7, 0x6b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b, 0x4b,
    0x4b, 0x4b, 0x4b, 0x4b, 0x5d, 0x75, 0xd6, 0x65, 0xd7, 0x5d, 0x71, 0xf8, 0x0e, 0xa6, 0x93, 0x3e,
    0x21, 0x62, 0x21, 0x63, 0xe2, 0x16, 0x22, 0x16, 0x16, 0x2e, 0xfb, 0xef, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xe9, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae,
    0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0x7a, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0x9e, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xa7, 0xae, 0xba, 0xeb, 0xae, 0xba,
    0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb,
    0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xae, 0xba, 0xeb, 0xaf
};

typedef struct {
    uint16_t offset;
    uint16_t length;
    uint8_t type;
} AvcFixtureNal;

static const AvcFixtureNal avc_idr_nals[] = {
    { 0, 6, 9 },
    { 6, 32, 7 },
    { 38, 8, 8 },
    { 46, 597, 6 },
    { 643, 5991, 5 }
};

#include "cxd90014_sa_avcenc.c.inc"

/* One request and one report for each frame, for 60i for each field. */
static void sa_publish_avc_picture(CxdSaState *s, uint32_t input,
                                   uint32_t ring, uint32_t capacity,
                                   uint32_t reports)
{
    uint32_t index = R(0x118) - 1;
    g_autoptr(GByteArray) unit = g_byte_array_new();
    uint8_t report[0x120] = { 0 };

    uint64_t slot = zj_pa(input) + SA_AVCE_SLOTS +
                    (index % 8) * SA_AVCE_SLOT_SIZE;
    bool scene = s->avc_scene && s->avc_mp4_spans &&
                 sa_avce_scene_applies(s, slot);
    bool encoded = scene ? sa_avce_scene(s, slot, index, unit, report) :
                   sa_avce_access_unit(s, slot, unit, report);

    if (!encoded || unit->len > capacity) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-sa0: avc picture %u not encoded\n",
                      index);
        return;
    }
    if (!index || s->avc_ring_at >= capacity) {
        s->avc_ring_at = 0;
    }

    uint32_t at = s->avc_ring_at, first = MIN(unit->len, capacity - at);

    cpu_physical_memory_write(zj_pa(ring) + at, unit->data, first);
    cpu_physical_memory_write(zj_pa(ring), unit->data + first,
                              unit->len - first);
    s->avc_ring_at = (at + unit->len) % capacity;
    stl_le_p(report, ring + at);
    stl_le_p(report + 4, unit->len);
    for (unsigned i = 0; i < ldl_le_p(report + 0xf8); i++) {
        uint8_t *entry = report + 8 + i * 12;

        stl_le_p(entry, ring + (at + ldl_le_p(entry)) % capacity);
    }
    stl_le_p(report + 0xfc, 2 * index);
    stl_le_p(report + 0x108, unit->len);
    cpu_physical_memory_write(zj_pa(reports) + (index & 15) * sizeof(report),
                              report, sizeof(report));
    s->avc_report_count = index + 1;
}

static void sa_publish_idr_avc_report(CxdSaState *s)
{
    uint32_t input_base = R(0x114);
    uint32_t report_base = R(0x11c);
    uint32_t sequence = R(0x118);
    uint32_t output;
    uint32_t cursor;
    uint32_t offset;
    uint8_t report[0x120] = { 0 };
    const AvcFixtureNal *nals = avc_idr_nals;
    unsigned count = ARRAY_SIZE(avc_idr_nals);
    uint32_t size = sizeof(avc_idr_fixture);

    if (!s->avc_idr_report || sequence != s->avc_report_count + 1 ||
        input_base < 0x10000000 || input_base >= 0x1fff0000 ||
        report_base != input_base + 0x7120) {
        return;
    }
    output = sa_rd32(zj_pa(input_base) + 0x28);
    uint32_t capacity = sa_rd32(zj_pa(input_base) + 0x2c);
    if (output < 0x10000000 || capacity > 0x1000000 ||
        output >= 0x20000000 - capacity || capacity < size) {
        return;
    }
    if (s->avc_interlaced_fixture || s->avc_mp4_spans) {
        sa_publish_avc_picture(s, input_base, output, capacity, report_base);
        return;
    }
    offset = ((sequence - 1) % (capacity / size)) *
             size;
    cursor = output + offset;
    cpu_physical_memory_write(zj_pa(cursor), avc_idr_fixture, size);

    stl_le_p(report, cursor);
    stl_le_p(report + 4, size);
    for (unsigned i = 0; i < count; i++) {
        uint8_t *entry = report + 8 + i * 12;
        uint32_t length = nals[i].length;
        uint32_t type = nals[i].type;

        if (s->avc_parameter_metadata && (type == 7 || type == 8)) {
            /* Mojito's AUGI builder uses codes 0/1 and bit lengths. */
            type -= 7;
            length *= 8;
        }
        stl_le_p(entry, cursor + nals[i].offset);
        stl_le_p(entry + 4, length);
        stl_le_p(entry + 8, type);
        if (s->avc_idr_sync_metadata && nals[i].type == 5) {
            stw_le_p(report + 0x100, 2);
        }
    }
    stl_le_p(report + 0xf8, count);
    stl_le_p(report + 0xfc, 2 * (sequence - 1));
    /* Match the established diagnostic report statistics. */
    stl_le_p(report + 0x108, size);
    cpu_physical_memory_write(zj_pa(report_base) + ((sequence - 1) & 15) * 0x120,
                              report, sizeof(report));
    s->avc_report_count = sequence;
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

        trace_cxd_sa_wr(s->index, (uint32_t)w, v, m);

        R(w) = (R(w) & ~m) | nv;
        if ((m & 0xFF) && (nv & 0xFF) == 1) {
            /* Stock posts the vertical stitch continuation on source B. */
            if (s->stitch_stage == APOLLO_STITCH_READY &&
                R(0x150) == 0 && R(0x154) == 1) {
                s->stitch_stage = APOLLO_STITCH_SUBMITTED;
                trace_cxd_sa_cmd(s->index, 0, R(0x150), R(0x154), 0);
                timer_mod(s->done, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
                          (int64_t)s->delay_us * SCALE_US);
            } else if (s->stitch_stage != APOLLO_STITCH_SUBMITTED) {
                zj_ring(s, 0);
            }
        } else if ((m & 0xFF) && (nv & 0xFF) == 2) {
            zj_ring(s, 2);
        }
        if ((m & 0xFF0000) && ((nv >> 16) & 0xFF) == 1) {
            zj_ring(s, 1);
        }
        return;
    }
    case SA_RUN:
        R(w) = (R(w) & ~m) | (v & m);
        if ((m & 1) && !(v & 1)) {
            sa_avcd_reset(s);
        }
        return;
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
            if (s->avc_initialized && w == 0x110 && R(w) == 2) {
                sa_trace_avc_input(s);
                sa_publish_idr_avc_report(s);
            }
            /* End of a recording, docs/RE/movie/0004 section 8.5. */
            if (s->avc_initialized && w == 0x110 && R(w) == 3) {
                s->avc_drained = true;
            }
            if (s->avc_initialized && w == 0x110 && R(w) == 6) {
                s->avc_initialized = s->avc_drained = false;
                s->avc_report_count = 0;
            }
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

    if (s->avc_initialized &&
        R(0x110) == 2 && off >= 0x120 && off < 0x130) {
        trace_cxd_sa_avc_rd((uint32_t)off, size, v);
    }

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
    g_clear_pointer(&s->mosaic, g_free);
    s->stitch_stage = APOLLO_STITCH_IDLE;
    memset(s->r, 0, sizeof(s->r));
    memset(s->factor, 0, sizeof(s->factor));
    memset(s->mask, 0, sizeof(s->mask));
    s->running = false;
    s->avc_program = false;
    s->avc_initialized = false;
    s->avc_report_count = 0;
    g_clear_pointer(&s->avc_scene_input, g_bytes_unref);
    g_clear_pointer(&s->avc_scene_key, g_bytes_unref);
    g_clear_pointer(&s->avc_scene_group, g_bytes_unref);
    s->avc_drained = false;
    s->sa3_aac_shared = 0;
    s->aac_setup = (CxdSaAacSetup) { 0 };
    s->aac_last_poll = 0;
    s->aac_heartbeat = 0;
    s->aac_pcm_read = 0;
    s->aac_es_write = 0;
    s->aac_report_write = 0;
    s->aac_sample_count = 0;
    s->aac_status_index = 0;
    s->audio_ac3_active = false;
    sa_avcd_reset(s);
    sa_aacd_reset(s);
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

    CxdAifScene scene;
    if (s->apollo_jpeg_scene && !s->apollo_motion) {
        error_setg(errp, "cxd90014-sa: apollo-jpeg-scene requires apollo-motion");
        return;
    }
    if (s->jpeg_pipeline && !s->pipeline_aif) {
        error_setg(errp, "cxd90014-sa: jpeg-pipeline requires ccnr-gray=on");
        return;
    }
    if (s->jpeg_scene && !cxd_aif_still_scene(s->still_aif, &scene)) {
        error_setg(errp, "cxd90014-sa: jpeg-scene requires a still AIF raw-source");
        return;
    }
    /*
     * The opt-in codec models run the host's ffmpeg (and ffprobe for the
     * decoders) through PATH.  Without it every encode fails: SA0 logs
     * "avc picture N not encoded", the firmware gets no picture or AAC
     * report, the clip is lost and power-off can stall (movie/0003,
     * "Current-overlay MP4 verification").  Warn once at start-up; the
     * models themselves are unchanged.
     */
    if (s->avc_scene || s->sa3_aac_encode || s->sa3_ac3_encode ||
        s->avc_decode || s->aac_decode) {
        static bool warned;
        bool decode = s->avc_decode || s->aac_decode;
        g_autofree char *ffmpeg = g_find_program_in_path("ffmpeg");
        g_autofree char *ffprobe = decode ?
                                   g_find_program_in_path("ffprobe") : NULL;

        if (!warned && (!ffmpeg || (decode && !ffprobe))) {
            warned = true;
            warn_report("cxd90014-sa: host %s not found in PATH; the opt-in "
                        "movie codec models (x-avc-scene, sa3-aac-encode, "
                        "sa3-ac3-encode, avc-decode, aac-decode) cannot "
                        "produce or play pictures and sound",
                        !ffmpeg ? "ffmpeg" : "ffprobe");
        }
    }

    /* Native 0x16 MPF previews use SA index 0 and the same RC group. */
    if (s->index == 0 && s->sweep_aif && s->jpeg_scene && !s->jpeg_pipeline) {
        cxd_aif_set_review_scene(s->sweep_aif, &scene);
    }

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
    s->avcdec.timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, sa_avcd_poll, s);
}

static void sa_finalize(Object *obj)
{
    CxdSaState *s = CXD_SA(obj);
    g_free(s->mosaic);
    g_clear_pointer(&s->avc_scene_input, g_bytes_unref);
    g_clear_pointer(&s->avc_scene_key, g_bytes_unref);
    g_clear_pointer(&s->avc_scene_group, g_bytes_unref);
    sa_avcd_reset(s);
    sa_aacd_reset(s);
    timer_free(s->avcdec.timer);
}

static const Property sa_props[] = {
    DEFINE_PROP_UINT32("index", CxdSaState, index, 0),
    DEFINE_PROP_UINT64("base", CxdSaState, base, 0),    /* log only */
    DEFINE_PROP_STRING("core-id", CxdSaState, core_id),
    DEFINE_PROP_LINK("still-aif", CxdSaState, still_aif, "cxd90014-aif",
                     DeviceState *),
    DEFINE_PROP_LINK("apollo-source", CxdSaState, apollo_source, "cxd90014-sa",
                     DeviceState *),
    DEFINE_PROP_LINK("sweep-aif", CxdSaState, sweep_aif, "cxd90014-aif",
                     DeviceState *),
    DEFINE_PROP_BOOL("apollo-jpeg-scene", CxdSaState, apollo_jpeg_scene, false),
    DEFINE_PROP_BOOL("apollo-motion", CxdSaState, apollo_motion, false),
    DEFINE_PROP_BOOL("apollo-vertical", CxdSaState, apollo_vertical, false),
    DEFINE_PROP_BOOL("jpeg-scene", CxdSaState, jpeg_scene, false),
    DEFINE_PROP_LINK("pipeline-aif", CxdSaState, pipeline_aif, "cxd90014-aif",
                     DeviceState *),
    /* needs -M ccnr-gray=on; falls back to the choice above without a frame */
    DEFINE_PROP_BOOL("jpeg-pipeline", CxdSaState, jpeg_pipeline, false),
    /* plain encodes read the YC input the command names (movie THM) */
    DEFINE_PROP_BOOL("jpeg-input", CxdSaState, jpeg_input, false),
    /* hypothesis: real SA run time unknown (RE_SA_DSP §7 q1) */
    DEFINE_PROP_UINT32("delay-us", CxdSaState, delay_us, 100),
    DEFINE_PROP_UINT32("strip-delay-us", CxdSaState, strip_delay_us, 8000),
    DEFINE_PROP_BOOL("avc-boot-version", CxdSaState, avc_boot_version, false),
    DEFINE_PROP_BOOL("avc-idr-report", CxdSaState, avc_idr_report, false),
    DEFINE_PROP_BOOL("avc-release-watermark", CxdSaState, avc_release_watermark, false),
    DEFINE_PROP_UINT32("avc-release-delay", CxdSaState, avc_release_delay, 0),
    DEFINE_PROP_BOOL("avc-idr-sync-metadata", CxdSaState, avc_idr_sync_metadata, false),
    DEFINE_PROP_BOOL("avc-parameter-metadata", CxdSaState, avc_parameter_metadata, false),
    DEFINE_PROP_BOOL("avc-interlaced-fixture", CxdSaState,
                     avc_interlaced_fixture, false),
    DEFINE_PROP_BOOL("avc-mp4-spans", CxdSaState, avc_mp4_spans, false),
    DEFINE_PROP_BOOL("x-avc-scene", CxdSaState, avc_scene, false),
    DEFINE_PROP_BOOL("x-avc-scene-vga", CxdSaState, avc_scene_vga, false),
    DEFINE_PROP_BOOL("avc-decode", CxdSaState, avc_decode, false),
    DEFINE_PROP_BOOL("aac-decode", CxdSaState, aac_decode, false),
    DEFINE_PROP_BOOL("sa3-install-source-c", CxdSaState,
                     sa3_install_source_c, false),
    DEFINE_PROP_BOOL("sa3-aac-setup", CxdSaState, sa3_aac_setup, false),
    DEFINE_PROP_BOOL("sa3-aac-heartbeat", CxdSaState,
                     sa3_aac_heartbeat, false),
    DEFINE_PROP_BOOL("sa3-aac-encode", CxdSaState, sa3_aac_encode, false),
    DEFINE_PROP_BOOL("sa3-ac3-encode", CxdSaState, sa3_ac3_encode, false),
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
    .instance_finalize = sa_finalize,
    .class_init = sa_class_init,
};

#include "cxd90014_scs.c.inc"

static const TypeInfo scs_info = {
    .name = TYPE_CXD_SCS,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CxdScsState),
    .instance_init = scs_init,
    .class_init = scs_class_init,
};

static void sa_register(void)
{
    type_register_static(&sa_info);
    type_register_static(&scs_info);
}
type_init(sa_register)
