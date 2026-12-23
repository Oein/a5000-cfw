/*
 * a5k-lens: HLE of an E-mount lens MCU on the a5000 mount (lens=ekit).
 *
 * Reason for HLE: no lens firmware is available.  The boundary is the
 * mount: the handshake GPIOs and the UART1 byte stream (750 kbaud) that
 * av-cam moves with the 0xF0102000 memory DMA (docs/RE/emulator/RE_LENS_EMOUNT.md
 * sections 2.4, 9.2-9.7).  No MMIO of its own.
 *
 * Lines (wired by hw/arm/sony_a5000.c):
 *   in  0  P5.4  output latch, body "H1" (handshake, then high while the
 *              body transmits; av-cam 43993AD4)
 *   in  1  P2.11 output latch, body "H2" (handshake; later UART1 TXD)
 *   in  2  lens supply (sub-micro slot-B power ack, TLV 0x03 data[3] bit0)
 *   out 0  P0.5  "H1 echo" = every P5.4 edge, 1 ms later in the
 *              handshake, LENS_TURN_NS later in UART mode, where the
 *              falling edge also waits until the reply has left the lens
 *              [hypothesis: delays].  A delay line, not a level sampled
 *              after 1 ms: a short body frame holds P5.4 high for less
 *              than 1 ms, and av-cam polls its RX ring on the P0.5 edge
 *              interrupt (GIC 126 -> 43a4a730 -> 43993840); a swallowed
 *              pulse left the reply unread and the body gave up after
 *              block 07
 *   out 1  P2.10 "H2 echo" = P2.11 after 1 ms, only in the handshake
 *              (9.2); in UART mode the pin is UART1 RXD and idles high
 * Serial side: a cxd90014-mdma peer (cxd90014_mdma_set_periph): body frames
 * arrive from the TX channel (dst = UART1 DR, ch1), replies go into the
 * armed RX ring channel (src = UART1 DR, ch0) with
 * cxd90014_mdma_periph_rx.
 *
 * States: OFF (no supply) -> HS (echo both lines) -> UART (after P5.4
 * falls with P2.10 echoed high = handshake step 2 -> 3, 2.4 / 9.2).
 *
 * Frame (9.5, parser av-cam 436B61D8):
 *   F0 | u16 len LE | type | b4 | blocks | u16 sum LE | 55
 *   sum = sum of bytes[1 .. len-4]; blocks = {id, data}, total length per
 *   id from the block table (9.5: A = body->lens, B = lens->body, id byte
 *   included).  Each body request (type 2) is answered with one type-2
 *   frame that carries, in order, one block per requested id with that
 *   id's B length (the body checks byte 5 == pending command id), b4
 *   echoed [hypothesis: b4 unchecked for type 2].
 *
 * Reply contents (9.3 / 9.5):
 *   01 capability bitmap: bit (id-1) = supported (436CC6B0).  Supported:
 *      1, 5, 6, 7, 8, 9, 0x0A, 0x0B, 0x0D, 0x10 (9.6 minimal set; no 0x0C =
 *      stay at 750 kbaud, no 0x32 / 0x3D = skip sub-states 30/31).
 *   07 lens info (35 B -> lensInfo+33): [1] = power class 1, [2] bit1 = 0
 *      (no 1.5 Mbaud), [5] = 0 (no firmware error).  Rest 0 [hypothesis:
 *      lens id, focal length and F-number layout undecoded].
 *   09 startup info (12 B): [8] = [9] = 0 (436B7EF8).
 *   10 (2 B): [1] bit0 = 0 (436B7C60).
 *   all others (08, 0A, 0B, 0D, any later id): zero-filled [hypothesis:
 *      only presence is checked, 9.5].
 * Timing: the reply starts LENS_TURN_NS after the body's P5.4 falls (the body
 * holds it high for its TX + 450 us, 9.3) [hypothesis] and streams at the
 * line rate; never while P5.4 is high (P5.4 acts as the body's "request
 * to send" [hypothesis]).  The bytes that have arrived are copied into
 * the ring at the body's reads of the RX channel's +0x04 (lens_rx_pull).
 * A new body frame replaces a reply that was never taken.  A body frame that
 * comes while the lens still sends is answered after that (lens_late_cb).
 *
 * Open: periodic type-1 traffic (blocks 5/6, focus/zoom/aperture state),
 * the content of blocks 7/8/0A, the 1.5 Mbaud switch.
 *
 * Aperture / F-number not yet reported (RE_LENS_EMOUNT.md sections 11.7 /
 * 11.8, measured 2026-11-16): the live F-number shown on the OSD comes from
 * the periodic type-1 Info frames (blocks 5/6), which av-cam requests only
 * under live-view VD.  In the emulator av-cam asks for the eight startup
 * blocks (01 07 08 09 0a 0b 0d 10) once per power-up and never a periodic
 * frame (confirmed idle / MENU / shutter half+full), so a pushed 5/6 frame
 * would never be read.  Block 8 (requested at startup) does feed av-cam's
 * capability table at 0x43CC5B30 (mapped: block8[150] -> table[64], the
 * class-1 word read by 436B7E5C as 100*value), but populating it does not
 * light the OSD F-number either (stays "F--").
 *
 * Decoded trigger (section 11.8, IDA + a5ktrace, 2026-11-16): the 5/6
 * request is built by sub_436CFB70 -> sub_43A4C60E -> sub_436B5188, reached
 * only from sub_4380C5A8 (the AE-result -> lens-aperture driver), which runs
 * only via the AE "control/apply" job sub_43853DA8.  That job is dispatched
 * by the per-VD AE job-slot handlers sub_43A89734 / 43A89824 / 43A898A6
 * ONLY when the AE job-context state byte [ctx+35] (sub_43A6EAFC) == 1.
 * Trace of a lens=ekit boot: AE metering runs hard (4372A38C x360,
 * 437737D4 x195), the lens is fully recognised (BL state 0x07, all 8
 * startup blocks answered), and sub_4380C5A8's own gate byte is already set
 * ([0x43E44162] == 0x01) -- yet sub_43A89734/824/8A6, sub_43853DA8 and
 * sub_4380C5A8 are NEVER executed, so block 5/6 is never enqueued.  So the
 * block is NOT a lens-reply byte (candidate "a" refuted) and NOT S1/S2
 * (candidate "b" as half-press refuted): it is av-cam's AE control/apply
 * job never being scheduled in the emulator's live-view state (the AE
 * sequencer, a separate layer).  No faithful lens-model byte can unblock
 * it; the aperture/focal-length props above stay the inert knob for that
 * later work.
 */
#include "qemu/osdep.h"
#include <math.h>
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qom/object.h"
#include "hw/dma/cxd90014_mdma.h"
#include "hw/misc/cxd90014_lens.h"
#include "chardev/char.h"
#include "trace.h"

#define TYPE_A5K_LENS "a5k-lens"
OBJECT_DECLARE_SIMPLE_TYPE(LensState, A5K_LENS)

#define LENS_UART_DR        0xF2001000u     /* UART1 DR (1.2) */
#define LENS_NS_PER_BYTE    13333           /* 10 bits at 750 kbaud */
#define LENS_ECHO_NS        (1 * SCALE_MS)  /* hypothesis */
/*
 * P5.4 fall -> start bit [hypothesis: the value; the lower bound is not].
 * av-cam starts a 300 us one-shot on timer channel 10 right before it drops
 * P5.4 (43993c9c, callback 43a4a52b) and uses the same channel, with the
 * busy result ignored, for the next step of the power-off sequence
 * (436b97ce, 436b7c1a).  A lens that answered within the 300 us would make
 * the body lose that step, so the reply starts after it.  The earlier
 * 50 us let the 10-byte block 16 reply end about 180 us after the edge and
 * stalled some power-offs (docs/RE/emulator/RE_LENS_EMOUNT.md).
 */
#define LENS_TURN_NS        (350 * SCALE_US)
/*
 * Power-off notice 16: a SEL2870 took 549 ms to answer it [V, LexOptical
 * capture]; an early answer can collide with the body's 300 us TX tail timer
 * (docs/RE/emulator/RE_INTERMITTENT_FAULTS.md section 1a).
 */
#define LENS_POFF_TURN_NS   (549 * (int64_t)SCALE_MS)
#define LENS_RX_BURST       8               /* UART1 IFLS RX 1/2 = 8 B */
#define LENS_MAXF           1024
#define LENS_LATE           4
#define LENS_STALE_NS       (5 * SCALE_MS)  /* reply not taken [H] */
/* blocks 05 / 06 incl. id, stock field bitmap (lens_sync) */
#define LENS_B05_LEN        97
#define LENS_CS_LEAD_NS     (300 * SCALE_US)
#define LENS_B06_LEN        40
#define LENS_PHASE_FIELD_LEN 45

enum { LENS_OFF, LENS_HS, LENS_UART };

struct LensState {
    SysBusDevice parent_obj;
    DeviceState *mdma;
    qemu_irq out[2];
    int in[3];                  /* P5.4, P2.11, supply */
    int echo[2];                /* level being driven on P0.5 / P2.10 */
    int state;
    bool h2_seen;               /* P2.10 echoed high in this handshake */
    QEMUTimer *echo_t;
    QEMUTimer *p05_t;           /* P0.5 delay line */
    int64_t p05_at[8];
    int p05_lv[8];
    int p05_n;
    uint8_t reply[LENS_MAXF];
    size_t reply_len;
    size_t reply_pos;
    int64_t reply_start;        /* first byte's start bit (0 = not yet) */
    size_t reply_dma;           /* bytes the RX DMA moves; rest stay in FIFO */
    bool tail_sent;             /* FIFO residue written to the UART */
    QEMUTimer *tail_t;
    Chardev *uart;              /* UART1's chardev (machine) */
    uint32_t frames;
    uint8_t next[LENS_MAXF];    /* second sync frame (block 06), queued */
    size_t next_len;
    QEMUTimer *next_t;
    struct {
        uint8_t data[LENS_MAXF];
        size_t len;
        bool poff;
    } late[LENS_LATE];          /* answers that wait for the line */
    int late_n;
    QEMUTimer *late_t;
    bool overlap;               /* this body frame came while we were sending */
    int64_t p54_fall;
    uint32_t sync_frames;
    bool stabilization_support;
    uint8_t power_class;        /* property: block 7 [1] bits1:0 */
    uint8_t drive_mode;         /* property: block 9 [1] bits1:0 */
    bool adapter_mode_confirmed;
    bool phase_field_requested;
    uint16_t aperture;          /* property: desired F-number x100 (0 = off) */
    uint16_t focal_length;      /* property: desired focal length mm (0 = off) */
    bool poff_notice;           /* block 16 shutdown reply still on the wire */
    bool released;              /* TX line (P2.10) released after block 16 */
    bool autofocus;             /* property: AF class 1 and the focus blocks */
    uint16_t focus;             /* focus position, larger = nearer */
    uint16_t focus_past[2];     /* focus one and two V ago */
    uint16_t focus_target;
    uint16_t focus_rate;        /* position units per V, 0 = stopped */
    uint8_t scan;               /* LENS_SCAN_* */
    uint16_t scan_end, scan_step;
    uint8_t scan_v, scan_phase; /* V per sample, V since the last sample */
    uint8_t drive_status;       /* block 06 +0x1A bits 6:4 for this V */
    uint8_t ack_id, ack_wait;   /* "id 00" to send, exchanges before it */
    uint8_t ring;               /* x-ring: signed focus ring steps per V */
    bool drive_ended;
    uint16_t iris_av;           /* last accepted Info1 aperture request */
    uint16_t lens_id;           /* property: block 07 lens ID (0 = none) */
    bool zoom;                  /* property: report the zoom (needs the fixture) */
    uint16_t zoom_fl;           /* x-focal-length: current focal length, mm x 10 */
    bool power_zoom;            /* property: SELP1650 power zoom (block 1E) */
    uint16_t pz_pos;            /* zoom position, 0 wide .. LENS_ZOOM_TELE */
    uint16_t pz_fl_seen;        /* zoom_fl as last derived from pz_pos */
    uint16_t pz_target;
    uint16_t pz_speed;          /* 1E speed operand, 0 = stopped */
    uint32_t pz_frac;           /* travel not yet applied, units x 2^16 */
    int64_t pz_last;            /* virtual ns of the last travel step */
    bool pz_ack;                /* "1E 00" ahead of the next block 06 */
    bool pz_ack_on;             /* x-pz-ack: send "1E 00" at all */
    uint32_t poff_turn_us;      /* x-poff-turn-us: 0 = LENS_POFF_TURN_NS */
    bool optics;                /* property: SELP1650 optical rows */
    uint8_t rows[2][2];         /* 2F requests, newest first */
    uint8_t rows_req;           /* 2F requests seen (max 2) */
};

/* block table at 0x43ED86E0 (3.2): {A body->lens, B lens->body}, id incl. */
static const uint16_t lens_blk[0x3e][2] = {
    [0x01] = { 0x021, 0x021 }, [0x02] = { 0x000, 0x008 },
    [0x03] = { 0x015, 0x000 }, [0x04] = { 0x00e, 0x000 },
    [0x05] = { 0x000, 0x0ff }, [0x06] = { 0x000, 0x0ff },
    [0x07] = { 0x002, 0x023 }, [0x08] = { 0x009, 0x0ca },
    [0x09] = { 0x005, 0x00c }, [0x0a] = { 0x011, 0x011 },
    [0x0b] = { 0x003, 0x003 }, [0x0c] = { 0x002, 0x002 },
    [0x0d] = { 0x002, 0x002 }, [0x0e] = { 0x002, 0x002 },
    [0x0f] = { 0x002, 0x002 }, [0x10] = { 0x002, 0x002 },
    [0x11] = { 0x005, 0x005 }, [0x12] = { 0x103, 0x103 },
    [0x13] = { 0x002, 0x021 }, [0x14] = { 0x010, 0x002 },
    [0x15] = { 0x408, 0x002 }, [0x16] = { 0x002, 0x002 },
    [0x17] = { 0x000, 0x003 }, [0x18] = { 0x00b, 0x009 },
    [0x19] = { 0x002, 0x002 }, [0x1a] = { 0x003, 0x000 },
    [0x1b] = { 0x006, 0x00b }, [0x1c] = { 0x001, 0x002 },
    [0x1d] = { 0x005, 0x002 }, [0x1e] = { 0x005, 0x002 },
    [0x1f] = { 0x00e, 0x002 }, [0x20] = { 0x002, 0x000 },
    [0x21] = { 0x003, 0x002 }, [0x22] = { 0x003, 0x003 },
    [0x23] = { 0x00f, 0x002 }, [0x24] = { 0x011, 0x008 },
    [0x25] = { 0x002, 0x011 }, [0x26] = { 0x002, 0x005 },
    [0x27] = { 0x006, 0x006 }, [0x28] = { 0x002, 0x024 },
    [0x29] = { 0x001, 0x000 }, [0x2a] = { 0x001, 0x000 },
    [0x2b] = { 0x002, 0x002 }, [0x2c] = { 0x001, 0x041 },
    [0x2d] = { 0x001, 0x002 }, [0x2e] = { 0x003, 0x003 },
    [0x2f] = { 0x003, 0x000 }, [0x30] = { 0x00f, 0x007 },
    [0x31] = { 0x1c2, 0x19a }, [0x32] = { 0x008, 0x008 },
    [0x33] = { 0x015, 0x000 }, [0x34] = { 0x018, 0x018 },
    [0x35] = { 0x002, 0x028 }, [0x36] = { 0x008, 0x008 },
    [0x37] = { 0x008, 0x008 }, [0x38] = { 0x00c, 0x00c },
    [0x39] = { 0x008, 0x010 }, [0x3a] = { 0x018, 0x018 },
    [0x3b] = { 0x008, 0x1ec }, [0x3c] = { 0x008, 0x004 },
    [0x3d] = { 0x018, 0x040 },
};

static const uint8_t lens_caps[] = {
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0d,
    0x10,
    /*
     * 0x16: at power-off a real lens gets 0A (all zero) and then 16 01, and
     * answers 16 00 (LexOptical capture, SEL2870 on a NEX-7) [V]; its
     * bitmap declares 0x16 (init01 byte 2 = 0x78) [V].  Without it the
     * a5000's power-off sequence stops after 0A [V, run] [H: that 0x16 is
     * what it waits for].
     */
    0x16,
};

static void lens_echo_cb(void *opaque)
{
    LensState *s = opaque;
    int e1;

    if (s->state == LENS_HS) {
        e1 = s->in[1];
        if (e1) {
            s->h2_seen = true;
        }
    } else {
        /* UART line idles high, until the lens lets go of it (16 01) */
        e1 = s->state == LENS_UART && !s->released;
    }
    if (e1 != s->echo[1]) {
        s->echo[1] = e1;
        qemu_set_irq(s->out[1], e1);
    }
}

static void lens_p05_cb(void *opaque)
{
    LensState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    while (s->p05_n && s->p05_at[0] <= now) {
        int e0 = s->state != LENS_OFF && s->p05_lv[0];

        if (e0 != s->echo[0]) {
            s->echo[0] = e0;
            qemu_set_irq(s->out[0], e0);
        }
        s->p05_n--;
        memmove(s->p05_at, s->p05_at + 1, s->p05_n * sizeof(s->p05_at[0]));
        memmove(s->p05_lv, s->p05_lv + 1, s->p05_n * sizeof(s->p05_lv[0]));
    }
    if (s->p05_n) {
        timer_mod(s->p05_t, s->p05_at[0]);
    }
}

static void lens_p05_push(LensState *s, int64_t at, int level)
{
    if (s->p05_n == ARRAY_SIZE(s->p05_at)) {
        qemu_log_mask(LOG_GUEST_ERROR, "a5k-lens: P5.4 toggles faster than "
                      "the P0.5 delay line holds\n");
        return;
    }
    if (s->p05_n && at < s->p05_at[s->p05_n - 1]) {
        at = s->p05_at[s->p05_n - 1];
    }
    s->p05_at[s->p05_n] = at;
    s->p05_lv[s->p05_n] = level;
    s->p05_n++;
    timer_mod(s->p05_t, s->p05_at[0]);
}

static void lens_set_state(LensState *s, int st)
{
    if (s->state != st) {
        trace_a5k_lens_state(s->state, st);
        s->state = st;
    }
}

/*
 * The reply goes out on the wire from LENS_TURN_NS after the body's P5.4
 * falls, one byte per LENS_NS_PER_BYTE, into UART1 (RX FIFO trigger 1/2 =
 * 8 bytes, DMACR RXDMAE).  The RX DMA takes the bytes in bursts of
 * LENS_RX_BURST; the last len % 8 stay in the FIFO, and the UART raises its
 * receive timeout 32 bit periods after the last byte.  av-cam's UART1
 * interrupt (liro-151) then runs the RX poll 43993840: received = ch0 +0x04
 * progress + up to 16 bytes read from the FIFO by PIO (RE_LENS_EMOUNT.md
 * 9.3 step 4).  [hypothesis: a reply of a multiple of 8 bytes would leave
 * the FIFO empty and raise no timeout; the last burst is kept in the FIFO
 * then, no startup reply has that length.]
 *
 * The DMA part is handed to the RX ring when the body reads ch0 +0x04
 * (lens_rx_pull), in the vCPU's own MMIO order: 43993840 reads +0x04 and
 * then stops and re-arms ch0, so bytes written in between from a timer
 * would be lost ("[BL]SYNC TIMEOUT" at random init steps).
 *
 * Before (reply copied at the first +0x04 read 0.6 ms after P5.4 fell, no
 * UART interrupt) the body only saw a reply when some unrelated poll
 * happened to read +0x04 late enough; once the timers kept exact time it
 * gave up after block 07.
 */
static void lens_rx_pull(void *opaque)
{
    LensState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    size_t arrived, n;

    if (!s->reply_start || !s->reply_len || s->state != LENS_UART ||
        now < s->reply_start) {
        return;
    }
    arrived = (now - s->reply_start) / LENS_NS_PER_BYTE;
    arrived = MIN(s->reply_dma, arrived - arrived % LENS_RX_BURST);
    if (arrived <= s->reply_pos) {
        return;
    }
    n = cxd90014_mdma_periph_rx(s->mdma, s->reply + s->reply_pos,
                                arrived - s->reply_pos);
    trace_a5k_lens_reply(s->reply_len, s->reply_pos, n, s->reply[5],
                         qemu_clock_get_us(QEMU_CLOCK_VIRTUAL));
    s->reply_pos += n;
    if (s->reply_pos >= s->reply_dma && s->tail_sent) {
        s->reply_len = 0;
        s->reply_start = 0;
    }
}

/* the last byte is on the wire: the FIFO residue goes into UART1 */
static void lens_tail_cb(void *opaque)
{
    LensState *s = opaque;
    size_t r;

    if (!s->reply_len || s->state != LENS_UART || s->tail_sent) {
        return;
    }
    r = s->reply_len - s->reply_dma;
    if (s->uart && qemu_chr_be_can_write(s->uart) >= r) {
        qemu_chr_be_write(s->uart, s->reply + s->reply_dma, r);
    } else {
        qemu_log_mask(LOG_GUEST_ERROR, "a5k-lens: UART1 cannot take the "
                      "%zu-byte reply tail\n", r);
    }
    s->tail_sent = true;
    if (s->poff_notice) {
        /*
         * Power-off notice answered: the lens lets its TX line (P2.10)
         * fall.  av-cam's power-off wait 436B7BCC polls exactly that pin
         * (43993D30, Backup F9050A/0B) every 5 ms, up to 6000 times
         * ("[BL][HS]POWER OFF SEQ TIME OUT" after 30 s), and only then
         * clears P2.11 (43993CB0) [V: code; run: P2.11 falls 2 ms after
         * the 16 reply].  When
         * a real lens drops the line is not captured [H: at the end of
         * its 16 reply].  With the line left high every lens power-off
         * took the full 30 s.
         */
        s->poff_notice = false;
        s->released = true;
        if (s->echo[1]) {
            s->echo[1] = 0;
            qemu_set_irq(s->out[1], 0);
        }
    }
    if (s->reply_pos >= s->reply_dma) {
        s->reply_len = 0;
        s->reply_start = 0;
    }
}

/*
 * Diagnostic only (x-poff-turn-us, default 0 = the measured 549 ms): a short
 * block 16 turnaround reopens the channel 10 window of
 * docs/RE/emulator/RE_INTERMITTENT_FAULTS.md section 1a, so that window can
 * be targeted in a loop.  Not a model of any lens.
 */
static int64_t lens_poff_turn_ns(LensState *s)
{
    return s->poff_turn_us ? (int64_t)s->poff_turn_us * SCALE_US
                           : LENS_POFF_TURN_NS;
}

static int64_t lens_turn_ns(LensState *s)
{
    return s->poff_notice ? lens_poff_turn_ns(s) : LENS_TURN_NS;
}

static bool lens_sending(const LensState *s, int64_t now);

static void lens_in(void *opaque, int n, int level)
{
    LensState *s = opaque;
    int old = s->in[n];
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (level == old) {
        return;
    }
    trace_a5k_lens_in(n, level, now / 1000);
    s->in[n] = level;
    if (n == 2) {
        /* the supply: the lens MCU starts in the handshake state */
        if (level && s->state == LENS_OFF) {
            s->h2_seen = false;
            s->poff_notice = s->released = false;
            lens_set_state(s, LENS_HS);
        } else if (!level) {
            lens_set_state(s, LENS_OFF);
            s->adapter_mode_confirmed = false;
            s->phase_field_requested = false;
            s->iris_av = 0;
            s->pz_speed = 0;
            s->pz_ack = false;
            s->reply_len = 0;
            s->reply_start = 0;
            timer_del(s->tail_t);
            s->p05_n = 0;
            timer_del(s->p05_t);
            s->next_len = 0;
            timer_del(s->next_t);
            s->late_n = 0;
            timer_del(s->late_t);
            s->overlap = false;
            if (s->echo[0]) {
                s->echo[0] = 0;
                qemu_set_irq(s->out[0], 0);
            }
            /*
             * An unpowered lens no longer drives its TX line (P2.10)
             * [H: no decay time].  Normally the line is already low here
             * (released after block 16, lens_tail_cb).
             */
            if (s->echo[1]) {
                s->echo[1] = 0;
                qemu_set_irq(s->out[1], 0);
            }
        }
    } else if (n == 0 && level) {
        s->overlap = s->state == LENS_UART && lens_sending(s, now);
    } else if (n == 0 && old && !level) {
        s->p54_fall = now;
        /* P5.4 falls: end of handshake step 2, or end of a body frame */
        if (s->state == LENS_HS && s->h2_seen) {
            lens_set_state(s, LENS_UART);
        } else if (s->state == LENS_UART && s->reply_len && !s->overlap) {
            s->reply_start = now + lens_turn_ns(s);
            /* last stop bit, then the UART's own 32-bit timeout follows */
            timer_mod(s->tail_t, s->reply_start +
                      (int64_t)s->reply_len * LENS_NS_PER_BYTE);
            if (s->next_len) {
                /* 10 us after LENS_CS dropped for the first frame */
                timer_mod(s->next_t, s->reply_start +
                          (int64_t)(s->reply_len + 4) * LENS_NS_PER_BYTE +
                          10 * SCALE_US);
            }
        }
    }
    if (n == 0 && !(s->state == LENS_UART && s->overlap)) {
        int64_t at = now + LENS_ECHO_NS;

        if (s->state == LENS_UART) {
            /*
             * UART mode: P0.5 follows P5.4 after the lens' turnaround, and
             * its fall waits for the reply plus the UART's receive timeout
             * (32 bits) [hypothesis].  Every P0.5 edge makes av-cam poll
             * its RX ring for ~1 ms (GIC 126, held by the GPIO model), so
             * an edge while the reply is still on the wire hands the body
             * a partial packet (DATASIZE_NG); the 1 ms handshake echo did
             * exactly that on block 08 (202 bytes, 2.8 ms).
             */
            at = now + lens_turn_ns(s);
            if (!level && s->reply_len && s->reply_start) {
                at = MAX(at, s->reply_start +
                             (int64_t)(s->reply_len + 4) * LENS_NS_PER_BYTE);
            }
        }
        lens_p05_push(s, at, level);
    }
    timer_mod(s->echo_t, now + LENS_ECHO_NS);
}

/*
 * Periodic blocks 05 / 06 of an AF lens (only with the aperture and
 * focal-length properties set).  Field split by av-cam's field tables
 * (05: sizes 8,1,8,3,10,28,2,6,1,2,8,6,6,6,1; 06: 2,11,9,4,6,7, ids 0x40..),
 * meanings from av-cam's consumers 436CF33C / 436BEF5C and the public
 * LexOptical captures of a SEL2870 on a NEX-7 (RE_LENS_EMOUNT.md 15):
 *   05 f00 [0..1] [2..3] aperture (Av + 16) x 256 [V capture: f/5.6 = 0x150B]
 *   05 f04 [0..1] distance code (0x0110 near .. 0x0700 inf), [2] 0x84 =
 *          AF lens, [3] distance code, [4..5] [6..7] focal length x 10
 *   06 f40 0x81 = AF lens; f42 [7..8] focus encoder around 0x4000
 * Constant fields are the SEL2870's [H: the kit lens's own values].
 */
#define LENS_AV_OPEN        0x13db
/*
 * Zoom (property "zoom", SELP1650 fixture only).  Block 06 pl[11..12] (+0x0C
 * with the id) is the zoom position, 0 at the wide end to 0x4000 at the tele
 * end [V: av-cam 0x437ACC0C stores it as rec+0x3218, the SHD zoom axis
 * (rec+0x3218 >> 4, imaging/0018 2.1) and MakerNote LensZoomPosition
 * (/ 16 / 10.24 %); the SEL2870 capture near 70 mm has 0x3F05; the public
 * SELP1650 reference at 16 mm has 0, github weiziqian/E-mount-protocol-RE
 * docs/msg_0x06.md].  Linear in the focal length [H: the real cam curve is
 * not known].  The open aperture moves from f/3.5 at 16 mm to f/5.6 at 50 mm
 * (Sony specification); 0x150B is f/5.6 in the SEL2870 capture.  In between
 * it follows lens_av_knots (RE_EMULATOR_FIDELITY.md 20.16).
 */
#define LENS_FL_WIDE        160         /* mm x 10 */
#define LENS_FL_TELE        500
#define LENS_AV_OPEN_TELE   0x150b
#define LENS_ZOOM_TELE      0x4000
/*
 * Power zoom (property "power-zoom", docs/RE/emulator/RE_EMULATOR_FIDELITY.md
 * 20.15).  av-cam 1.10, static:
 *  - PZ flag: block 08 byte 9 (lensInfo +0x4D, the public notes' pl[8]) low
 *    nibble 1.  0x436BAD48 maps it to zoom status 0, which 0x4374E3D0 sends
 *    in NID_LENS_ZOOM_INFO 0x206A byte 8; libObj turns that into
 *    PARAMID_LENS_ZOOM_STATUS 0x422 and UI param 0x403 = 0 (power zoom).
 *    Low nibble 0 with a non-zero tele focal word (block 08 bytes 0x13..0x14)
 *    is status 1, a zoom without body drive (the earlier fixture).
 *  - Drive: block 1E (A 5) = id | u16 target | u16 speed, built by
 *    0x436BC528 from 0x436BE8AC <- 0x436D7284 (the lever job): target 0xFFFF
 *    toward tele, 0 toward wide; speed 0 stops.  The speed is
 *    lower + (upper - lower) x level / 7 with the bounds from block 07
 *    pl[19..20] (upper) and pl[21..22] (lower), lensInfo +0x35 / +0x37 (the
 *    public notes read the same bounds as the operand of record 1E).
 *  - The capability bitmap must declare 0x1E (the public SELP1650 bitmap
 *    does; the SEL55210's does not).
 * The body repeats the 1E block in every Info2 exchange while the lever is
 * held (every V, 16.7 ms in the emulator's live view) and sends 1E 0000 0000
 * when it is released [observed].  The bounds and the travel time are [H]: no
 * SELP1650 capture has them.  The travel is timed on the virtual clock: the
 * whole range takes LENS_PZ_FULL_MS at the upper bound and four times as long
 * at the lower one, which the T / W lever's slow band selects.
 */
#define LENS_PZ_SPEED_UPPER 0x0100
#define LENS_PZ_SPEED_LOWER 0x0040
#define LENS_PZ_FULL_MS     1600
#define LENS_FOCUS_INF      0x3ee7      /* position limits, SEL2870 [V] */
#define LENS_FOCUS_NEAR     0x5010
#define LENS_STEP_UNIT      0x14
#define LENS_FAST_RATE      0x400       /* travel to a scan start per V [H] */
#define LENS_CODE_NEAR      0x0110      /* block 05 distance codes */
#define LENS_CODE_INF       0x0700

enum { LENS_SCAN_NONE, LENS_SCAN_APPROACH, LENS_SCAN_RUN };

static const uint8_t lens_sel2870_05[96] = {
    0x0b, 0x15, 0x0b, 0x15, 0x00, 0x28, 0x00, 0x00,             /* f00 */
    0x07,                                                       /* f01 */
    0x2a, 0x00, 0x2a, 0x00, 0x54, 0x01, 0x54, 0x01,             /* f02 */
    0x00, 0x00, 0x00,                                           /* f03 */
    0x00, 0x07, 0x84, 0xd9, 0xa8, 0x02, 0xbc, 0x02, 0x38, 0x01, /* f04 */
    0x59, 0x01, 0xb0, 0x7f, 0x2f, 0x1d, 0x17, 0x12, 0x36, 0x88, /* f05 */
    0x20, 0x10, 0x08, 0x08, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0x00, 0x00,                                                 /* f06 */
    0x00, 0x00, 0x01, 0x00, 0x00, 0x00,                         /* f07 */
    0x00,                                                       /* f08 */
    0x02, 0x00,                                                 /* f09 */
    0, 0, 0, 0, 0, 0, 0, 0,                                     /* f0a */
    0x17, 0x17, 0x00, 0x00, 0x00, 0x00,                         /* f0b */
    0xff, 0x59, 0x2e, 0x21, 0x43, 0x45,                         /* f0c */
    0x36, 0x88, 0x20, 0x10, 0x08, 0x08,                         /* f0d */
    0x11,                                                       /* f0e */
};
static const uint8_t lens_sel2870_06[39] = {
    0x81, 0x00,                                                 /* f40 */
    0xfe, 0x3f, 0x05, 0x4f, 0x10, 0xe7, 0x3e, 0x10, 0x50, 0x05, 0x3f,
    0x14, 0x00, 0x19, 0x47, 0x47, 0xf9, 0x08, 0xfe, 0x3f,       /* f42 */
    0x00, 0x00, 0x32, 0x00,                                     /* f43 */
    0x53, 0x03, 0x00, 0x00, 0x00, 0x00,                         /* f44 */
    0, 0, 0, 0, 0, 0, 0,                                        /* f45 */
};

static uint16_t lens_focus_code(LensState *s)
{
    return LENS_CODE_INF - (s->focus - LENS_FOCUS_INF) *
           (LENS_CODE_INF - LENS_CODE_NEAR) /
           (LENS_FOCUS_NEAR - LENS_FOCUS_INF);
}

static bool lens_zooms(const LensState *s)
{
    return s->zoom && s->aperture && s->focal_length;
}

static uint16_t lens_fl10(const LensState *s)
{
    if (lens_zooms(s) && s->power_zoom) {
        return LENS_FL_WIDE + (s->pz_pos * (LENS_FL_TELE - LENS_FL_WIDE) +
                               LENS_ZOOM_TELE / 2) / LENS_ZOOM_TELE;
    }
    if (lens_zooms(s)) {
        return CLAMP(s->zoom_fl, LENS_FL_WIDE, LENS_FL_TELE);
    }
    return s->focal_length * 10;
}

static uint16_t lens_zoom_pos(const LensState *s)
{
    if (s->power_zoom) {
        return s->pz_pos;
    }
    return (lens_fl10(s) - LENS_FL_WIDE) * 0x4000 /
           (LENS_FL_TELE - LENS_FL_WIDE);
}

/*
 * Widest stop against the focal length (RE_EMULATOR_FIDELITY.md 20.16).  The
 * published SELP1650 table of the 1/3-stop maximum aperture that the camera
 * reports (the-digital-picture.com review: 16-17 mm f/3.5, 18-22 mm f/4.0,
 * 23-28 mm f/4.5, 29-34 mm f/5.0, 35-50 mm f/5.6) is met by an Av code that
 * reaches each 1/3-stop grid value (0x1400 = Av 4, + 0x55 per 1/3 stop) at
 * the first focal length of its range, one code past it.  Interpolated
 * linearly in log2(focal length) between the knots [H: the curve between the
 * knots, and that the body truncates the code to the 1/3-stop grid; the end
 * codes 0x13DB / 0x150B are the captured ones].
 */
static const struct { uint16_t fl10, av; } lens_av_knots[] = {
    { 160, LENS_AV_OPEN }, { 180, 0x1401 }, { 230, 0x1456 },
    { 290, 0x14ab }, { 350, 0x1501 }, { 500, LENS_AV_OPEN_TELE },
};

/* widest stop at the current zoom (Av code, larger = smaller opening) */
static uint16_t lens_av_open(const LensState *s)
{
    int fl;

    if (!lens_zooms(s)) {
        return LENS_AV_OPEN;
    }
    fl = CLAMP(lens_fl10(s), LENS_FL_WIDE, LENS_FL_TELE);
    for (int i = 1; i < ARRAY_SIZE(lens_av_knots); i++) {
        int f0 = lens_av_knots[i - 1].fl10, f1 = lens_av_knots[i].fl10;
        int a0 = lens_av_knots[i - 1].av, a1 = lens_av_knots[i].av;

        if (fl <= f1) {
            return a0 + (uint16_t)lrint((a1 - a0) * log2((double)fl / f0) /
                                        log2((double)f1 / f0));
        }
    }
    return LENS_AV_OPEN_TELE;
}

/*
 * SELP1650 optical data (property "optics"), from the public A6000 capture at
 * 16 mm (github weiziqian/E-mount-protocol-RE docs/optical_data.md, msg_0x05,
 * msg_0x06; RE_EMULATOR_FIDELITY.md 20.16).  Block 05: slot A (pl[32..37],
 * shading) is one row; slot B (pl[38..43]) alternates between a type-0 row
 * (byte 0 bit 7 clear, pupil curve) and a type-1 row; slots C / D
 * (pl[83..88] / pl[89..94]) carry the rows the body named in its 2F block two
 * cycles earlier, echoed in pl[77..78], with pl[80] looked up from pl[78].
 * On the a5000 the decoded rows are the MakerNote VignettingCorrParams (slot
 * A), DistortionCorrParams (row 0x15) and ChromaticAberrationCorrParams (rows
 * 0x16, 0x17) [V: the SEL2870 template's rows in earlier files].  Only the
 * 16 mm rows are public; every focal length uses them [H].
 */
static const uint8_t selp1650_slot_a[6] = {
    0xa0, 0xea, 0x70, 0x49, 0x1e, 0x0f,
};
static const uint8_t selp1650_slot_b[2][6] = {
    { 0x14, 0x0a, 0xe0, 0xfe, 0x18, 0x04 },     /* type 0 */
    { 0xe1, 0xb9, 0x12, 0xa6, 0xe1, 0xf6 },     /* type 1 */
};
static const struct { uint8_t row, d[6]; } selp1650_rows[] = {
    { 0x13, { 0x90, 0x08, 0xb6, 0x0d, 0xf1, 0xe5 } },
    { 0x14, { 0xa0, 0x00, 0xce, 0xdf, 0xd0, 0xa4 } },
    { 0x15, { 0xde, 0xf2, 0xb6, 0xb9, 0xc2, 0xd3 } },   /* distortion */
    { 0x16, { 0xd0, 0xf3, 0x5a, 0x54, 0x33, 0x13 } },   /* lateral colour */
    { 0x17, { 0xdf, 0x7e, 0x82, 0xc7, 0xac, 0xdc } },
};
/* pl[80] = table[pl[78] - 7] for row tags 7..0x14, else 0 (msg_0x05) */
static const uint8_t lens_row_pl80[14] = {
    0x06, 0x06, 0x0c, 0x0c, 0x12, 0x12, 0x0a, 0x0a, 0x14, 0x14, 0x1e, 0x1e,
    0x32, 0x32,
};

static void lens_put_row(uint8_t *o, uint8_t row)
{
    memset(o, 0, 6);
    for (int i = 0; i < ARRAY_SIZE(selp1650_rows); i++) {
        if (selp1650_rows[i].row == row) {
            memcpy(o, selp1650_rows[i].d, 6);
        }
    }
}

/* 2F rowC rowD: the rows the body wants in slots C / D (msg_0x03) */
static void lens_row_request(LensState *s, const uint8_t *b, size_t n,
                             size_t pos)
{
    while (pos + 3 <= n - 3) {
        uint8_t id = b[pos];
        size_t len = id < ARRAY_SIZE(lens_blk) ? lens_blk[id][0] : 0;

        if (!len || pos + len > n - 3) {
            return;
        }
        if (id == 0x2f) {
            s->rows[1][0] = s->rows[0][0];
            s->rows[1][1] = s->rows[0][1];
            s->rows[0][0] = b[pos + 1];
            s->rows[0][1] = b[pos + 2];
            s->rows_req = MIN(s->rows_req + 1, 2);
        }
        pos += len;
    }
}

/* focal length as the lens's first focal word (pl[24..25]) */
static uint16_t lens_fl10_actual(const LensState *s)
{
    /* SELP1650 at 16 mm: 165 against the nominal 160 [V]; scaled [H] */
    return s->optics ? (lens_fl10(s) * 33 + 16) / 32 : lens_fl10(s);
}

static void lens_fill_optics_05(LensState *s, uint8_t *o)
{
    uint8_t *pl = o + 1;
    uint8_t c, d;

    pl[5] = 0x1e;                       /* SELP1650 value, meaning unknown */
    pl[22] = 0x98;
    stw_le_p(pl + 28, 0x0100);          /* minimum focus 0.25 m, code 256 */
    stw_le_p(pl + 30, 0);
    memcpy(pl + 32, selp1650_slot_a, 6);
    memcpy(pl + 38, selp1650_slot_b[s->sync_frames & 1], 6);
    if (s->rows_req >= 2) {
        c = s->rows[1][0];
        d = s->rows[1][1];
    } else if (s->sync_frames) {
        c = 0x13;                       /* the lens's own tag before a request */
        d = 0x14;
    } else {
        c = d = 0;
    }
    pl[77] = c;
    pl[78] = d;
    pl[79] = 0;
    pl[80] = d >= 7 && d - 7 < sizeof(lens_row_pl80) ? lens_row_pl80[d - 7] : 0;
    lens_put_row(pl + 83, c);
    lens_put_row(pl + 89, d);
    pl[95] = 0x11;
}

static void lens_fill_05(LensState *s, uint8_t *o)
{
    uint16_t code = lens_focus_code(s);
    /* Av = 2 log2(N); (Av + 16) * 256 */
    uint16_t av = (uint16_t)lrint((2.0 * log2(s->aperture / 100.0) + 16.0) *
                                  256.0);
    uint16_t fl = lens_fl10(s);

    memcpy(o + 1, lens_sel2870_05, sizeof(lens_sel2870_05));
    if (s->iris_av) {
        av = MAX(s->iris_av, lens_av_open(s));
    } else if (lens_zooms(s)) {
        av = MAX(av, lens_av_open(s));
    }
    stw_le_p(o + 1 + 0, av);
    stw_le_p(o + 1 + 2, av);
    stw_le_p(o + 1 + 20, code);
    /* distance code 0x93 (0.3 m) .. 0xFF (inf), linear in the position [H] */
    o[1 + 23] = 0x93 + (code - LENS_CODE_NEAR) * (0xFF - 0x93) /
                (LENS_CODE_INF - LENS_CODE_NEAR);
    stw_le_p(o + 1 + 24, lens_fl10_actual(s));
    stw_le_p(o + 1 + 26, fl);
    o[0x3d] = s->ring;          /* docs/RE/focus/0004 section 4.2 */
    if (s->optics) {
        lens_fill_optics_05(s, o);
    }
}

static void lens_fill_06(LensState *s, uint8_t *o)
{
    memcpy(o + 1, lens_sel2870_06, sizeof(lens_sel2870_06));
    stw_le_p(o + 0x03, s->focus);
    stw_le_p(o + 0x15, s->focus);
    if (lens_zooms(s)) {
        stw_le_p(o + 0x0c, lens_zoom_pos(s));
    }
    if (s->power_zoom) {
        /* pl[4..5] = pl[11..12] + 0x1000 on the Sony captures [V] */
        stw_le_p(o + 0x05, lens_zoom_pos(s) + 0x1000);
    }
    if (s->optics) {
        /*
         * SELP1650 at 16 mm (msg_0x06): pl[15..19], pl[24] and pl[26..27]
         * (510); meanings unknown.  The focus limits and the defocus scale
         * stay the AF model's.
         */
        static const uint8_t f15[5] = { 0x14, 0x47, 0x47, 0xeb, 0x08 };

        memcpy(o + 1 + 15, f15, sizeof(f15));
        o[1 + 24] = 0x27;
        stw_le_p(o + 1 + 26, 510);
    }
    if (s->focus_rate) {
        o[0x02] = 0x02;                 /* 02 while driven [H] */
    }
    if (s->autofocus) {
        o[0x01] |= (s->focus == LENS_FOCUS_NEAR) << 3 |
                   (s->focus == LENS_FOCUS_INF) << 4 | s->drive_ended << 6;
        o[0x1a] = s->drive_status << 4;
    }
}

double a5k_lens_transmission(DeviceState *dev)
{
    LensState *s = A5K_LENS(dev);

    return s->iris_av ? exp2((LENS_AV_OPEN - MAX(s->iris_av, lens_av_open(s))) /
                             256.0) : 1.0;
}

/*
 * The aperture the lens reports now (block 05 pl[0..1], Info1 Av code), or 0
 * when the lens reports none.  The release's CaptureDataComm uses it.
 */
uint16_t a5k_lens_av(DeviceState *dev)
{
    LensState *s = A5K_LENS(dev);

    if (!s->aperture || !s->focal_length) {
        return 0;
    }
    if (s->iris_av) {
        return MAX(s->iris_av, lens_av_open(s));
    }
    return MAX((uint16_t)lrint((2.0 * log2(s->aperture / 100.0) + 16.0) *
                               256.0), lens_zooms(s) ? lens_av_open(s) : 0);
}

/*
 * The evaluated image was exposed two V before the body reads it.  Without
 * the delay the body's peak lagged the scan by one sample [observed].
 */
double a5k_lens_contrast(DeviceState *dev, uint16_t subject)
{
    LensState *s = A5K_LENS(dev);
    double d = (s->focus_past[1] - subject) / 384.0;

    return 1.0 / (1.0 + d * d);
}

static uint16_t lens_focus_limit(int v)
{
    return CLAMP(v, LENS_FOCUS_INF, LENS_FOCUS_NEAR);
}

static void lens_focus_stop(LensState *s)
{
    s->focus_rate = 0;
    s->scan = LENS_SCAN_NONE;
    s->drive_status = 0;
}

/*
 * One V of focus travel.  A scan (block 1F) reports drive status 1 at the
 * start bound, 2 for every later sample and 3 at the end bound, each for
 * scan_v exchanges.  "1F 00" means that the scan has finished: the body
 * aborts when it sees that answer before status 3 (docs/RE/focus/0003
 * section 11).
 */
static void lens_focus_step(LensState *s)
{
    int d;

    s->focus_past[1] = s->focus_past[0];
    s->focus_past[0] = s->focus;
    if (s->scan == LENS_SCAN_RUN) {
        if (++s->scan_phase < s->scan_v) {
            return;
        }
        s->scan_phase = 0;
        if (s->drive_status == 3) {
            lens_focus_stop(s);
            s->drive_ended = true;
        }
    }
    if (!s->focus_rate) {
        /* The ring moves the group itself; sign and step size are [H]. */
        s->focus = lens_focus_limit(s->focus + (int8_t)s->ring * LENS_STEP_UNIT);
        return;
    }
    if (s->scan == LENS_SCAN_APPROACH && s->focus == s->focus_target) {
        s->scan = LENS_SCAN_RUN;
        s->drive_status = 1;
        s->focus_target = s->scan_end;
        s->focus_rate = s->scan_step;
        return;
    }
    d = s->focus_target - s->focus;
    s->focus += CLAMP(d, -s->focus_rate, s->focus_rate);
    if (s->scan == LENS_SCAN_RUN) {
        s->drive_status = 2;
        if (s->focus == s->focus_target) {
            s->drive_status = 3;
            s->ack_id = 0x1f;
            s->ack_wait = 0;
        }
    } else if (s->scan == LENS_SCAN_NONE && s->focus == s->focus_target) {
        s->focus_rate = 0;
        s->drive_ended = true;
    }
}

/* A scan bound in units: 0 position, 2 multiples of the step, 3 distance code. */
static int lens_scan_bound(uint16_t v, unsigned unit)
{
    if (unit == 3) {
        return LENS_FOCUS_INF + (LENS_CODE_INF - v) *
               (LENS_FOCUS_NEAR - LENS_FOCUS_INF) /
               (LENS_CODE_INF - LENS_CODE_NEAR);
    }
    return unit == 2 ? v * LENS_STEP_UNIT : v;
}

static void lens_focus_scan(LensState *s, const uint8_t *d)
{
    unsigned mode = d[1] & 3, dir = (d[1] >> 2) & 3;
    int near = lens_scan_bound(lduw_le_p(d + 5), (d[3] >> 2) & 3);
    int inf = lens_scan_bound(lduw_le_p(d + 7), (d[3] >> 4) & 3);
    int reference = lduw_le_p(d + 12);

    if (mode == 3) {
        near = reference + near;
        inf = reference - inf;
    } else if (mode != 2) {
        near = LENS_FOCUS_NEAR;
        inf = LENS_FOCUS_INF;
    }
    near = lens_focus_limit(near);
    inf = lens_focus_limit(inf);
    s->scan = LENS_SCAN_APPROACH;
    /* Byte 2 is V per sample [H]; the body evaluates every second V. */
    s->scan_v = MAX(d[2], 2);
    s->scan_phase = 0;
    s->scan_step = MAX(d[4] & 0x3f, 1) * LENS_STEP_UNIT;
    s->focus_target = dir == 1 ? inf : near;
    s->scan_end = dir == 1 ? near : inf;
    s->focus_rate = LENS_FAST_RATE;
    s->drive_status = 0;
    s->drive_ended = false;
}

/* 1D | s16 amount | speed | flags: bit 2 relative, bit 3 continuous. */
static void lens_focus_drive(LensState *s, const uint8_t *d)
{
    int amount = (int16_t)lduw_le_p(d + 1);

    lens_focus_stop(s);
    if (d[4] & 8) {
        s->focus_target = amount < 0 ? LENS_FOCUS_INF : LENS_FOCUS_NEAR;
    } else if (d[4] & 4) {
        s->focus_target = lens_focus_limit(s->focus + amount);
    } else {
        s->focus_target = lens_focus_limit(lduw_le_p(d + 1));
    }
    if ((d[4] & 12) && !amount) {
        lens_focus_stop(s);
        return;
    }
    s->focus_rate = d[3] ? d[3] * LENS_STEP_UNIT : LENS_FAST_RATE; /* [H] */
    s->drive_ended = false;
}

/*
 * 22 | u16 position: how AF-C goes to the peak of a scan (docs/RE/focus/0004
 * section 2).  No capture has this block, so the motion and the missing
 * answer are [H].
 */
static void lens_focus_peak(LensState *s, const uint8_t *d)
{
    lens_focus_stop(s);
    s->focus_target = lens_focus_limit(lduw_le_p(d + 1));
    s->focus_rate = LENS_FAST_RATE;
    s->drive_ended = false;
}

/* x-focal-length written from the monitor: the zoom ring moved the group */
static void lens_pz_follow(LensState *s)
{
    if (s->zoom_fl != s->pz_fl_seen) {
        int fl = CLAMP(s->zoom_fl, LENS_FL_WIDE, LENS_FL_TELE);

        s->pz_pos = (fl - LENS_FL_WIDE) * LENS_ZOOM_TELE /
                    (LENS_FL_TELE - LENS_FL_WIDE);
        s->pz_fl_seen = s->zoom_fl;
    }
}

static void lens_pz_publish(LensState *s)
{
    s->zoom_fl = s->pz_fl_seen = lens_fl10(s);
}

/* 1E | u16 target | u16 speed (see LENS_PZ_SPEED_UPPER) */
static void lens_zoom_drive(LensState *s, const uint8_t *d)
{
    uint16_t target = lduw_le_p(d + 1), speed = lduw_le_p(d + 3);

    qemu_log_mask(LOG_UNIMP, "a5k-lens: t=%" PRId64 " ms zoom 1E target 0x%04x "
                  "speed 0x%04x at 0x%04x\n",
                  qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL), target, speed,
                  s->pz_pos);
    if (!s->pz_speed && speed) {
        s->pz_last = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        s->pz_frac = 0;
    }
    s->pz_target = MIN(target, LENS_ZOOM_TELE);     /* 0xFFFF = tele end */
    s->pz_speed = speed;
    if (!speed || s->pz_pos == s->pz_target) {
        s->pz_speed = 0;
        s->pz_ack = s->pz_ack_on;       /* [H: the answer to a stop] */
    }
}

/* One V of zoom travel; stops at the target or an end. */
static void lens_zoom_step(LensState *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t dt = MIN(now - s->pz_last, 100 * SCALE_MS);
    uint64_t move;
    int d;

    if (!s->pz_speed) {
        return;
    }
    s->pz_last = now;
    /* units x 2^16 = speed / upper * range * dt / full time */
    move = s->pz_frac + (uint64_t)s->pz_speed * LENS_ZOOM_TELE * 65536 /
           LENS_PZ_SPEED_UPPER * MAX(dt, 0) / (LENS_PZ_FULL_MS * SCALE_MS);
    s->pz_frac = move & 0xffff;
    move >>= 16;
    d = s->pz_target - s->pz_pos;
    s->pz_pos += CLAMP(d, -(int64_t)move, (int64_t)move);
    if (s->pz_pos == s->pz_target) {
        s->pz_speed = 0;
        s->pz_ack = s->pz_ack_on;       /* "1E 00" like 1D [H] */
        qemu_log_mask(LOG_UNIMP, "a5k-lens: t=%" PRId64 " ms zoom stopped at "
                      "0x%04x\n", qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL),
                      s->pz_pos);
    }
    lens_pz_publish(s);
}

/* Focus blocks after block 04 in the Info2 frame. */
static void lens_focus_commands(LensState *s, const uint8_t *b, size_t n)
{
    for (size_t pos = 5 + 14; pos < n - 3; ) {
        uint8_t id = b[pos];
        size_t len = id < ARRAY_SIZE(lens_blk) ? lens_blk[id][0] : 0;

        if (!len || pos + len > n - 3) {
            break;
        }
        if (id != 0x2f && id != 0x1e) {
            qemu_log_mask(LOG_UNIMP, "a5k-lens: t=%" PRId64 " ms focus block %02x "
                          "%02x %02x %02x %02x %02x %02x %02x %02x at 0x%04x\n",
                          qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL),
                          id, len > 1 ? b[pos + 1] : 0, len > 2 ? b[pos + 2] : 0,
                          len > 3 ? b[pos + 3] : 0, len > 4 ? b[pos + 4] : 0,
                          len > 5 ? b[pos + 5] : 0, len > 6 ? b[pos + 6] : 0,
                          len > 7 ? b[pos + 7] : 0, len > 8 ? b[pos + 8] : 0,
                          s->focus);
        }
        switch (id) {
        case 0x1c:
            lens_focus_stop(s);
            break;
        case 0x1d:
            lens_focus_drive(s, b + pos);
            break;
        case 0x1f:
            lens_focus_scan(s, b + pos);
            break;
        case 0x22:
            lens_focus_peak(s, b + pos);
            break;
        case 0x1e:
            if (s->power_zoom) {
                lens_zoom_drive(s, b + pos);
            }
            break;
        }
        if (id == 0x1c || id == 0x1d || id == 0x1f) {
            s->ack_id = id == 0x1f ? 0 : id;
            s->ack_wait = 2;    /* 1D: two exchanges later [V SEL2870] */
        }
        pos += len;
    }
}

/* Synthetic class-2 fixture for the AF Micro Adjustment menu (boot/0029). */
static bool lens_adapter_fixture(const LensState *s)
{
    return s->power_class == 2 && s->drive_mode == 1;
}

static size_t lens_put_block(LensState *s, uint8_t *o, uint8_t id)
{
    size_t len = id == 0x05 ? LENS_B05_LEN : id == 0x06 ? LENS_B06_LEN :
                 lens_blk[id][1];

    if (id == 0x06 && s->phase_field_requested) {
        /* Field 0x46 is zero-filled. Only its transport is modeled. */
        len += LENS_PHASE_FIELD_LEN;
    }

    memset(o, 0, len);
    o[0] = id;
    switch (id) {
    case 0x01:
        for (int i = 0; i < ARRAY_SIZE(lens_caps); i++) {
            int b = lens_caps[i] - 1;
            o[1 + b / 8] |= 1 << (b % 8);
        }
        if (s->aperture && s->focal_length) {
            /* The exposure-time lens snapshot uses the same focal units as 05. */
            o[1 + (0x28 - 1) / 8] |= 1 << ((0x28 - 1) % 8);
        }
        if (s->power_zoom) {
            o[1 + (0x1e - 1) / 8] |= 1 << ((0x1e - 1) % 8);
        }
        if (s->optics) {
            /* row select 2F (the public SELP1650 bitmap declares it) */
            o[1 + (0x2f - 1) / 8] |= 1 << ((0x2f - 1) % 8);
        }
        if (s->autofocus) {
            static const uint8_t focus[] = { 0x1c, 0x1d, 0x1f, 0x22, 0x2f };

            for (int i = 0; i < ARRAY_SIZE(focus); i++) {
                o[1 + (focus[i] - 1) / 8] |= 1 << ((focus[i] - 1) % 8);
            }
        }
        if (lens_adapter_fixture(s)) {
            /* The fixture supports the adapter mode confirmation. */
            o[1 + (0x2b - 1) / 8] |= 1 << ((0x2b - 1) % 8);
        }
        break;
    case 0x07:
        o[1] = s->power_class;  /* lensInfo[34] bits1:0 (436B7E5C) */
        if (s->lens_id) {
            /*
             * Public SELP1650 reply (docs/msg_0x07.md in the reference
             * above): pl[2..3] protocol 0x0120, pl[8] 0xA0 (every lens
             * measured), pl[9..10] lens ID (0x8019 = E PZ 16-50mm).  pl[1]
             * (UART speeds) stays 0: the model has no 1.5 Mbaud switch.
             */
            stw_le_p(o + 3, 0x0120);
            o[9] = 0xa0;
            stw_le_p(o + 10, s->lens_id);
        }
        if (s->power_zoom) {
            /* pl[19..20] upper, pl[21..22] lower zoom speed bound [H] */
            stw_le_p(o + 20, LENS_PZ_SPEED_UPPER);
            stw_le_p(o + 22, LENS_PZ_SPEED_LOWER);
        }
        if (lens_adapter_fixture(s)) {
            stw_le_p(o + 3, 0x0108);
        }
        break;
    case 0x08:
        /* lensInfo +0x50 feeds Lens Information uc_AS_Support. */
        o[0x0c] = s->stabilization_support;
        o[0x0a] = s->autofocus;         /* AF class, docs/RE/focus/0003 */
        if (s->aperture && s->focal_length) {
            /* Approximate the kit lens at 16 mm using known protocol fields. */
            stw_le_p(o + 0x01, 0x13bd);
            stw_le_p(o + 0x03, 0x1900);
            o[0x12] = 0x16;
            o[0x14] = 0x50;
            o[0x15] = 0x35;
            o[0x16] = 0x56;
        }
        if (s->power_zoom) {
            o[0x09] = 0x01;     /* lensInfo +0x4D low nibble 1 = power zoom */
        }
        if (lens_adapter_fixture(s)) {
            o[0x0a] = 1;
            o[0x56] = 0x41;
            o[0xc2] = 1;
        }
        break;
    case 0x09:
        o[1] = s->drive_mode;   /* class 2 only: 1 -> mode 5, 2 -> 2 */
        break;
    case 0x05:
        if (s->aperture && s->focal_length) {
            lens_fill_05(s, o);
        }
        if (s->adapter_mode_confirmed) {
            /* Field 6 byte 1 reports the negotiated mode. */
            o[1 + 58 + 1] = 1;
        }
        break;
    case 0x06:
        if (s->aperture && s->focal_length) {
            lens_fill_06(s, o);
        }
        break;
    case 0x28:
        if (s->aperture && s->focal_length) {
            uint16_t focal_tenths = lens_fl10(s);

            stw_le_p(o + 5, focal_tenths);
            stw_le_p(o + 7, focal_tenths);
            if (s->optics) {
                /*
                 * msg_0x28: pl[0..1] / pl[3] the 05 distance fields, pl[11..16]
                 * slot A, pl[17..22] the type-0 slot B row (a zero row would
                 * replace the body's slot B table at each capture).
                 */
                uint16_t code = lens_focus_code(s);

                stw_le_p(o + 1, code);
                o[4] = 0x93 + (code - LENS_CODE_NEAR) * (0xFF - 0x93) /
                       (LENS_CODE_INF - LENS_CODE_NEAR);
                memcpy(o + 12, selp1650_slot_a, 6);
                memcpy(o + 18, selp1650_slot_b[0], 6);
            }
        }
        break;
    }
    return len;
}

/* frame a reply of `o` bytes already in r[5..]: header, sum, footer */
static size_t lens_frame(uint8_t *r, size_t o, uint8_t type, uint8_t b4)
{
    uint16_t sum = 0;

    r[0] = 0xF0;
    o += 3;
    r[1] = o;
    r[2] = o >> 8;
    r[3] = type;
    r[4] = b4;
    for (size_t i = 1; i <= o - 4; i++) {
        sum += r[i];
    }
    r[o - 3] = sum;
    r[o - 2] = sum >> 8;
    r[o - 1] = 0x55;
    return o;
}

static void lens_set_reply(LensState *s, size_t o)
{
    s->reply_len = o;
    s->reply_pos = 0;
    s->reply_start = 0;
    s->reply_dma = o - (o % LENS_RX_BURST ? o % LENS_RX_BURST : LENS_RX_BURST);
    s->tail_sent = false;
    timer_del(s->tail_t);
}

/* A frame with its own LENS_CS pulse, not tied to a body frame. */
static void lens_send_own(LensState *s, const uint8_t *d, size_t len,
                          int64_t now)
{
    memcpy(s->reply, d, len);
    lens_set_reply(s, len);
    s->reply_start = now + LENS_CS_LEAD_NS;
    timer_mod(s->tail_t, s->reply_start + (int64_t)len * LENS_NS_PER_BYTE);
    lens_p05_push(s, now, 1);
    lens_p05_push(s, s->reply_start + (int64_t)(len + 4) * LENS_NS_PER_BYTE,
                  0);
}

/*
 * Second frame of a sync answer (block 06): the lens drops LENS_CS after
 * the 05 frame, waits ~10 us, raises it again and sends 06 LENS_CS_LEAD_NS
 * later (LexOptical E-Mount lens emulator, startMessage / finishMessage,
 * which convinces a NEX-7, uses 40 us).  av-cam takes the RX ring once per
 * LENS_CS edge (43a4a730) and treats what it finds as one frame, so the
 * rising-edge interrupt must be served before the first byte is in: 40 us
 * is shorter than the emulator's interrupt latency (the round-robin
 * quantum in det mode; about 1 in 5 frames was cut in two), so the lead is
 * 300 us [hypothesis].  Waits until the body has taken the 05 frame.
 */
static void lens_next_cb(void *opaque)
{
    LensState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);

    if (!s->next_len || s->state != LENS_UART) {
        s->next_len = 0;
        return;
    }
    if (s->reply_len) {
        timer_mod(s->next_t, now + 20 * SCALE_US);
        return;
    }
    lens_send_own(s, s->next, s->next_len, now);
    s->next_len = 0;
}

static bool lens_sending(const LensState *s, int64_t now)
{
    return s->next_len || s->late_n ||
        (s->reply_len && s->reply_start &&
         now < s->reply_start + (int64_t)s->reply_len * LENS_NS_PER_BYTE +
               LENS_STALE_NS);
}

/*
 * Answer to a body frame that came while the lens was still sending.  The
 * body sends block 0A and 0B at every release, at any point of the V, so it
 * can meet the 05 / 06 pair.  The line is full duplex: the pair goes on, and
 * the answer follows with its own LENS_CS pulse [H: the order].  Dropping the
 * pair left the body with the last byte of 05 ("[BL]HEADER_NG"), and the body
 * then cut the lens supply and cancelled the exposure
 * (docs/RE/emulator/RE_LENS_EMOUNT.md section 16).
 */
static void lens_late_cb(void *opaque)
{
    LensState *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), at;

    if (s->state != LENS_UART) {
        s->late_n = 0;
    }
    if (!s->late_n) {
        return;
    }
    if (s->reply_len && s->reply_start && now > s->reply_start +
        (int64_t)s->reply_len * LENS_NS_PER_BYTE + LENS_STALE_NS) {
        s->reply_len = 0;       /* never taken: as for a new body frame */
        s->reply_start = 0;
        s->next_len = 0;
    }
    at = s->p54_fall + (s->late[0].poff ? lens_poff_turn_ns(s) : LENS_TURN_NS);
    if (s->reply_len || s->next_len || s->p05_n || s->in[0] || now < at) {
        timer_mod(s->late_t, MAX(at, now + 20 * SCALE_US));
        return;
    }
    if (s->late[0].poff) {
        s->poff_notice = true;
    }
    lens_send_own(s, s->late[0].data, s->late[0].len, now);
    s->late_n--;
    memmove(&s->late[0], &s->late[1], s->late_n * sizeof(s->late[0]));
    if (s->late_n) {
        timer_mod(s->late_t, now + SCALE_MS);
    }
}

static void lens_late_put(LensState *s, const uint8_t *d, size_t len,
                          bool poff)
{
    if (s->late_n == LENS_LATE) {
        qemu_log_mask(LOG_GUEST_ERROR, "a5k-lens: too many answers wait\n");
        return;
    }
    memcpy(s->late[s->late_n].data, d, len);
    s->late[s->late_n].len = len;
    s->late[s->late_n].poff = poff;
    s->late_n++;
    timer_mod(s->late_t, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              20 * SCALE_US);
}

/*
 * Sync exchange (class 1, every V once the startup blocks are done): the
 * body sends Info1 (block 03, 21 B) and then Info2 (block 04, 14 B), each
 * in its own class-1 frame (436B5EC8 via the BL event 0 / 1, 43A4AA0C).
 * The lens answers Info2 with two class-1 frames, block 05 then block 06,
 * sequence = body sequence + 1, and Info1 with nothing (LexOptical E-Mount
 * Message05/processMessage).  av-cam stamps each received 05 / 06 with the
 * VD count and detaches the lens after 239 V without both in the current
 * V (436B57D0, RE_LENS_EMOUNT.md 13).  Blocks 05 / 06 are laid out by
 * av-cam's field tables 0x43EDA3C0 / 0x43EDA442 filtered by the field
 * bitmap the body keeps at 0x43E633D3 (436B6F74): fields 0..14 = 96 B and
 * fields 64..69 = 39 B after the id byte with the stock bitmap
 * FF 7F 00.. 3F.  Contents: lens_sync_05 / lens_sync_06.
 */
static void lens_sync(LensState *s, const uint8_t *b, size_t n)
{
    uint8_t first_frame[LENS_MAXF];
    uint8_t *r = s->overlap ? first_frame : s->reply;
    size_t o;

    if (b[5] == 0x03 && n >= 29 && s->aperture && s->focal_length) {
        uint16_t first = lduw_le_p(b + 9);
        uint16_t second = lduw_le_p(b + 11);

        /* Diagnostic model: apply matching Info1 targets at the next poll. */
        if (first == second && first >= 0x1000 && first <= 0x1d00 &&
            (b[13] & 0x18) == 0x18) {
            /* Public 16 mm capture reports 0x13db at the wide-open stop. */
            uint16_t applied = CLAMP(first, lens_av_open(s), 0x1900);

            if (s->iris_av != applied) {
                qemu_log_mask(LOG_UNIMP, "a5k-lens: iris 0x%04x -> 0x%04x\n",
                              s->iris_av, applied);
                s->iris_av = applied;
            }
        }
    }
    if (s->optics && (b[5] == 0x03 || b[5] == 0x04)) {
        lens_row_request(s, b, n, 5 + lens_blk[b[5]][0]);
    }
    if (b[5] != 0x04) {
        return;             /* Info1: no answer */
    }
    /*
     * Focus commands ride in the Info2 frame after block 04 (A = 14).  The
     * lens answers "id 00" ahead of block 06 in its second frame when the
     * command is done [V capture SEL2870: 04 .. 1D FF FF 10 2C, later a
     * lens frame 1D 00 06 ..].
     */
    if (s->power_zoom) {
        lens_pz_follow(s);
    }
    if (s->autofocus || s->power_zoom) {
        lens_focus_commands(s, b, n);
    }
    lens_focus_step(s);
    lens_zoom_step(s);
    if (s->drive_status) {
        qemu_log_mask(LOG_UNIMP, "a5k-lens: focus 0x%04x status %d t=%" PRId64
                      " ms\n", s->focus, s->drive_status,
                      qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL));
    }
    o = 5 + lens_put_block(s, r + 5, 0x05);
    o = lens_frame(r, o, 1, b[4] + 1);
    if (s->overlap) {
        lens_late_put(s, r, o, false);
        r = first_frame;
    } else {
        lens_set_reply(s, o);
        r = s->next;
    }
    o = 5;
    if (s->ack_wait) {
        s->ack_wait--;
    } else if (s->ack_id && (s->ack_id != 0x1d || !s->focus_rate)) {
        r[o++] = s->ack_id;
        r[o++] = 0x00;
        s->ack_id = 0;
    }
    if (s->pz_ack) {
        r[o++] = 0x1e;
        r[o++] = 0x00;
        s->pz_ack = false;
    }
    o += lens_put_block(s, r + o, 0x06);
    o = lens_frame(r, o, 1, b[4] + 1);
    if (s->overlap) {
        lens_late_put(s, r, o, false);
    } else {
        s->next_len = o;
    }
    s->sync_frames++;
}

/* body frame from the TX DMA channel (count rounded up to whole words) */
static void lens_rx_frame(void *opaque, const uint8_t *b, size_t len)
{
    LensState *s = opaque;
    size_t n, pos, o = 5;
    uint16_t sum = 0;
    uint8_t late[LENS_MAXF];
    uint8_t *r = s->overlap ? late : s->reply;
    bool poff = false;

    if (s->state != LENS_UART) {
        qemu_log_mask(LOG_GUEST_ERROR, "a5k-lens: %zu bytes while not in "
                      "UART mode (state %d)\n", len, s->state);
        return;
    }
    if (len < 8 || b[0] != 0xF0) {
        qemu_log_mask(LOG_GUEST_ERROR, "a5k-lens: bad header\n");
        return;
    }
    n = b[1] | b[2] << 8;
    if (n < 8 || n > len || b[n - 1] != 0x55) {
        qemu_log_mask(LOG_GUEST_ERROR, "a5k-lens: bad length/footer "
                      "(len %zu, got %zu)\n", n, len);
        return;
    }
    for (size_t i = 1; i <= n - 4; i++) {
        sum += b[i];
    }
    if (sum != (b[n - 3] | b[n - 2] << 8)) {
        qemu_log_mask(LOG_GUEST_ERROR, "a5k-lens: checksum NG\n");
        return;
    }
    s->frames++;
    trace_a5k_lens_frame(n, b[3], b[4], b[5],
                         qemu_clock_get_us(QEMU_CLOCK_VIRTUAL));
    if ((b[3] & 7) == 1) {
        lens_sync(s, b, n);
        return;
    }
    if ((b[3] & 7) != 2) {
        qemu_log_mask(LOG_UNIMP, "a5k-lens: body frame type %d, id 0x%02x "
                      "not answered\n", b[3] & 7, b[5]);
        return;
    }

    /* answer every requested block in order */
    for (pos = 5; pos < n - 3;) {
        uint8_t id = b[pos];
        size_t a = id < ARRAY_SIZE(lens_blk) ? lens_blk[id][0] : 0;
        size_t bl = id < ARRAY_SIZE(lens_blk) ? lens_blk[id][1] : 0;

        if (!a || pos + a > n - 3) {
            qemu_log_mask(LOG_UNIMP, "a5k-lens: request block 0x%02x "
                          "(A %zu) at %zu: cannot parse\n", id, a, pos);
            break;
        }
        trace_a5k_lens_block(id, a, bl);
        if (id == 0x2b && lens_adapter_fixture(s) &&
            bl == a && o + bl + 3 <= LENS_MAXF) {
            r[o++] = id;
            r[o++] = 1;
            s->adapter_mode_confirmed = (b[pos + 1] & 3) == 1;
        } else if (id == 0x0a && bl == a && o + bl + 3 <= LENS_MAXF) {
            if (lens_adapter_fixture(s) && b[pos + 1]) {
                s->phase_field_requested = (b[pos + 9] & 0x40) != 0;
            }
            /*
             * Block 0A (the body's field bitmap for the periodic blocks
             * 05/06) is echoed back unchanged: LexOptical bus captures of
             * Sony lenses on a NEX-7 (init and a later re-send) [V].  A
             * zero reply left the body's power-off exchange waiting
             * after its last 0A (docs/RE/emulator/RE_ENGINE_START.md).
             */
            memcpy(r + o, b + pos, a);
            o += a;
        } else if (bl && o + bl + 3 <= LENS_MAXF) {
            if (id == 0x16 && (b[pos + 1] == 0x01 || b[pos + 1] == 0x03)) {
                /* Stock uses 03 for C05 and 01 for the other off route. */
                poff = true;
            }
            o += lens_put_block(s, r + o, id);
        } else if (!bl) {
            qemu_log_mask(LOG_UNIMP, "a5k-lens: block 0x%02x has no lens "
                          "reply length\n", id);
        }
        pos += a;
    }
    if (o == 5) {
        return;
    }
    o = lens_frame(r, o, 2, b[4]);
    if (s->overlap) {
        lens_late_put(s, r, o, poff);
        return;
    }
    s->poff_notice |= poff;
    lens_set_reply(s, o);
    /*
     * Sent from LENS_TURN_NS after P5.4 falls (lens_in): P5.4 is the
     * body's "request to send" [hypothesis]; the body holds it for its TX
     * + 450 us.
     */
}

static void lens_realize(DeviceState *dev, Error **errp)
{
    LensState *s = A5K_LENS(dev);

    if (s->power_zoom) {
        /* the SELP1650 fixture that the drive needs */
        s->zoom = true;
        s->lens_id = s->lens_id ? s->lens_id : 0x8019;
        s->aperture = s->aperture ? s->aperture : 350;
        s->focal_length = s->focal_length ? s->focal_length : 16;
    }
    s->zoom_fl = s->focal_length * 10;
    s->pz_fl_seen = s->zoom_fl + 1;     /* lens_pz_follow takes it */
    if (s->power_zoom) {
        lens_pz_follow(s);
    }
    if (s->mdma) {
        cxd90014_mdma_set_periph(s->mdma, LENS_UART_DR, LENS_NS_PER_BYTE,
                                 lens_rx_frame, lens_rx_pull, s);
    }
}

static void lens_reset(DeviceState *dev)
{
    LensState *s = A5K_LENS(dev);

    memset(s->in, 0, sizeof(s->in));
    memset(s->echo, 0, sizeof(s->echo));
    s->state = LENS_OFF;
    s->adapter_mode_confirmed = false;
    s->phase_field_requested = false;
    s->h2_seen = false;
    s->poff_notice = s->released = false;
    s->reply_len = 0;
    s->reply_start = 0;
    timer_del(s->echo_t);
    timer_del(s->tail_t);
    timer_del(s->p05_t);
    s->p05_n = 0;
    timer_del(s->next_t);
    s->next_len = 0;
    timer_del(s->late_t);
    s->late_n = 0;
    s->overlap = false;
    s->p54_fall = 0;
    lens_focus_stop(s);         /* the focus group itself stays where it is */
    s->drive_ended = false;
    s->ack_id = 0;
    s->iris_av = 0;
    s->pz_speed = 0;            /* the zoom group stays where it is */
    s->pz_ack = false;
    s->rows_req = 0;
    memset(s->rows, 0, sizeof(s->rows));
}

static void lens_init(Object *obj)
{
    LensState *s = A5K_LENS(obj);

    s->focus = 0x4700;          /* mid range at power-up [H] */
    s->focus_past[0] = s->focus_past[1] = s->focus;
    object_property_add_uint8_ptr(obj, "x-ring", &s->ring,
                                  OBJ_PROP_FLAG_READWRITE);
    /* zoom=on: the zoom ring, focal length in mm x 10 (160..500) */
    object_property_add_uint16_ptr(obj, "x-focal-length", &s->zoom_fl,
                                   OBJ_PROP_FLAG_READWRITE);

    qdev_init_gpio_in(DEVICE(obj), lens_in, 3);
    qdev_init_gpio_out(DEVICE(obj), s->out, 2);
    s->echo_t = timer_new_ns(QEMU_CLOCK_VIRTUAL, lens_echo_cb, s);
    s->tail_t = timer_new_ns(QEMU_CLOCK_VIRTUAL, lens_tail_cb, s);
    s->p05_t = timer_new_ns(QEMU_CLOCK_VIRTUAL, lens_p05_cb, s);
    s->next_t = timer_new_ns(QEMU_CLOCK_VIRTUAL, lens_next_cb, s);
    s->late_t = timer_new_ns(QEMU_CLOCK_VIRTUAL, lens_late_cb, s);
}

static const Property lens_props[] = {
    DEFINE_PROP_LINK("mdma", LensState, mdma, TYPE_DEVICE, DeviceState *),
    DEFINE_PROP_LINK("uart", LensState, uart, TYPE_CHARDEV, Chardev *),
    DEFINE_PROP_BOOL("stabilization-support", LensState,
                     stabilization_support, false),
    DEFINE_PROP_UINT8("power-class", LensState, power_class, 1),
    DEFINE_PROP_UINT8("drive-mode", LensState, drive_mode, 0),
    /*
     * Aperture / focal length the lens should report (0 = not reported,
     * current behaviour).  Declared as the stable knob for a future
     * live-view integration; NOT emitted on the wire yet, see the
     * "Aperture not yet reported" note in the file header and
     * docs/RE/emulator/RE_LENS_EMOUNT.md section 11.7.  Setting them today has no
     * effect because av-cam never polls the virtual lens for the live
     * aperture in the emulator (no live-view VD; measured 2026-11-16).
     */
    DEFINE_PROP_BOOL("autofocus", LensState, autofocus, false),
    DEFINE_PROP_UINT16("aperture", LensState, aperture, 0),
    DEFINE_PROP_UINT16("focal-length", LensState, focal_length, 0),
    /* block 07 lens ID, e.g. 32793 = 0x8019 SELP1650 (0 = current) */
    DEFINE_PROP_UINT16("lens-id", LensState, lens_id, 0),
    /* report the zoom position; the focal length moves with x-focal-length */
    DEFINE_PROP_BOOL("zoom", LensState, zoom, false),
    /* power zoom drive (block 1E); implies zoom, lens-id 0x8019, f/3.5, 16 mm */
    DEFINE_PROP_BOOL("power-zoom", LensState, power_zoom, false),
    /* diagnostic: answer 1E with "1E 00" when the drive ends [H] */
    DEFINE_PROP_BOOL("x-pz-ack", LensState, pz_ack_on, true),
    /* SELP1650 optical rows of the public 16 mm capture (needs the fixture) */
    DEFINE_PROP_BOOL("optics", LensState, optics, false),
    DEFINE_PROP_UINT32("x-poff-turn-us", LensState, poff_turn_us, 0),
};

static void lens_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = lens_realize;
    device_class_set_legacy_reset(dc, lens_reset);
    device_class_set_props(dc, lens_props);
}

static const TypeInfo lens_info = {
    .name = TYPE_A5K_LENS,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(LensState),
    .instance_init = lens_init,
    .class_init = lens_class_init,
};

static void lens_register(void)
{
    type_register_static(&lens_info);
}
type_init(lens_register)
