/*
 * Catch-all register file for not-yet-modelled CXD90014 I/O.
 *
 * Plain config registers read back what was last written, which is what
 * most Sony drivers expect (e.g. grm_gles BUG()s unless the GPU clock gate
 * 0xF3400080 reads back 0x15).  Unwritten registers read 0.  Every access is
 * logged under -d unimp so unmodelled blocks remain visible; blocks that need
 * real behaviour get their own model mapped on top (this device is mapped at
 * priority -1000, like unimplemented-device).
 *
 * Storage is sparse (hash of 32-bit words) so huge windows are cheap.
 */

#include "qemu/osdep.h"
#include "audio/audio.h"
#include "hw/qdev-properties-system.h"
#include "qapi/error.h"
#include "hw/sysbus.h"
#include "hw/qdev-properties.h"
#include "qemu/log.h"
#include "qemu/cutils.h"
#include "qemu/timer.h"
#include "qemu/bswap.h"
#include "system/address-spaces.h"
#include "qemu/module.h"
#include "qom/object.h"
#include "trace.h"

#define TYPE_CXD_REGFILE "cxd90014-regfile"

/* AudioIp DMA channels in the main I/O region. */
#define AUDIOIP_PLAYBACK_CH2 0x03421800
#define AUDIOIP_PLAYBACK_RUN 0x7d
#define AUDIOIP_CAPTURE_CH0 0x03421000
#define AUDIOIP_CAPTURE_CH1 0x03421400
#define AUDIOIP_CAPTURE_RUN 0x7c
#define AUDIOIP_MONITOR_START 0x7c
#define AUDIOIP_MONITOR_FEED 0x55
#define AUDIOIP_FRAMES_PER_MS 48
#define AUDIOIP_FRAME_BYTES 4
OBJECT_DECLARE_SIMPLE_TYPE(CXDRegfileState, CXD_REGFILE)

struct CXDRegfileState {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    GHashTable *regs;
    uint64_t size;
    uint64_t base;          /* for log messages only */
    char *name;
    bool clkgen;        /* PLL/clock-generator semantics, see below */
    char *init;         /* "off=val,..." reset values */
    char *autoclear;    /* "off=mask,...": bits that self-clear on write */
    GHashTable *acl;
    bool audioip_capture;
    QEMUTimer *audioip_timer;
    uint32_t audioip_base;
    uint32_t audioip_size;
    uint32_t audioip_offset;
    unsigned int audioip_phase;
    int64_t audioip_deadline_ms;
    bool audioip_playback;
    QEMUSoundCard playback_card;
    SWVoiceOut *playback_voice;
    QEMUTimer *playback_timer;
    uint32_t playback_base;
    uint32_t playback_size;
    uint32_t playback_offset;
    int64_t playback_deadline_ms;
    bool audioip_monitor;
    SWVoiceOut *monitor_voice;
    QEMUTimer *monitor_timer;
    uint32_t monitor_base;
    uint32_t monitor_size;
    uint32_t monitor_offset;
    uint32_t monitor_limit;
    int64_t monitor_deadline_ms;
};

static void parse_pairs(const char *spec, GHashTable *h)
{
    if (!spec) {
        return;
    }
    g_auto(GStrv) it = g_strsplit(spec, ",", -1);
    for (int i = 0; it[i]; i++) {
        uint64_t o, v;
        char *eq = strchr(it[i], '=');
        if (!eq) {
            continue;
        }
        *eq = 0;
        if (qemu_strtou64(it[i], NULL, 0, &o) < 0 ||
            qemu_strtou64(eq + 1, NULL, 0, &v) < 0) {
            continue;
        }
        g_hash_table_insert(h, GUINT_TO_POINTER((guint)(o & ~3ULL)),
                            GUINT_TO_POINTER((guint)v));
    }
}

static uint32_t rf_word(CXDRegfileState *s, hwaddr offset)
{
    return GPOINTER_TO_UINT(g_hash_table_lookup(s->regs,
                           GUINT_TO_POINTER((guint)offset)));
}

/* 1 kHz fixture at the stock 48 kHz stereo capture cadence. */
static const int16_t audioip_sine[] = {
    0, 783, 1553, 2296, 3000, 3653, 4243, 4760,
    5196, 5543, 5796, 5949, 6000, 5949, 5796, 5543,
    5196, 4760, 4243, 3653, 3000, 2296, 1553, 783,
    0, -783, -1553, -2296, -3000, -3653, -4243, -4760,
    -5196, -5543, -5796, -5949, -6000, -5949, -5796, -5543,
    -5196, -4760, -4243, -3653, -3000, -2296, -1553, -783,
};

static void audioip_capture_stop(CXDRegfileState *s)
{
    timer_del(s->audioip_timer);
    s->audioip_size = 0;
}

static void audioip_capture_tick(void *opaque)
{
    CXDRegfileState *s = opaque;
    uint8_t pcm[AUDIOIP_FRAMES_PER_MS * AUDIOIP_FRAME_BYTES];
    size_t produced = 0;

    if (!s->audioip_size) {
        return;
    }

    for (unsigned int i = 0; i < AUDIOIP_FRAMES_PER_MS; i++) {
        int16_t sample = audioip_sine[s->audioip_phase];

        stw_le_p(pcm + 4 * i, sample);
        stw_le_p(pcm + 4 * i + 2, sample);
        s->audioip_phase = (s->audioip_phase + 1) % ARRAY_SIZE(audioip_sine);
    }

    while (produced < sizeof(pcm)) {
        size_t count = MIN(sizeof(pcm) - produced,
                           s->audioip_size - s->audioip_offset);
        MemTxResult result = address_space_write(
            &address_space_memory, s->audioip_base + s->audioip_offset,
            MEMTXATTRS_UNSPECIFIED, pcm + produced, count);

        if (result != MEMTX_OK) {
            audioip_capture_stop(s);
            return;
        }
        produced += count;
        s->audioip_offset = (s->audioip_offset + count) % s->audioip_size;
    }
    timer_mod(s->audioip_timer, ++s->audioip_deadline_ms);
}

static void audioip_capture_mode(CXDRegfileState *s, uint32_t mode)
{
    uint32_t base = rf_word(s, AUDIOIP_CAPTURE_CH0);
    uint32_t size = rf_word(s, AUDIOIP_CAPTURE_CH0 + 4);
    uint32_t start = rf_word(s, AUDIOIP_CAPTURE_CH0 + 0x0c);

    if (mode != AUDIOIP_CAPTURE_RUN) {
        audioip_capture_stop(s);
        return;
    }
    if (s->audioip_size) {
        return;
    }
    if (base < 0x80000000 || base >= 0xa0000000 ||
        size < 64 || size > 0xa0000000 - base ||
        (base | start | size) & 63 ||
        start < base || start - base >= size) {
        return;
    }

    s->audioip_base = base;
    s->audioip_size = size;
    s->audioip_offset = start - base;
    s->audioip_phase = 0;
    s->audioip_deadline_ms = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 1;
    timer_mod(s->audioip_timer, s->audioip_deadline_ms);
}

/*
 * AIP captures one ring shared by channels 0 and 1 (438B9510..952A).
 * 438B1BA6 compares the current address + 4 with the configured end.
 * Publish the next DMA byte address after the samples become visible.
 */
static uint32_t audioip_capture_position(CXDRegfileState *s, hwaddr offset,
                                         uint32_t fallback)
{
    if (offset == AUDIOIP_CAPTURE_CH0 + 0x14 ||
        (offset == AUDIOIP_CAPTURE_CH1 + 0x14 &&
         rf_word(s, AUDIOIP_CAPTURE_CH1) == s->audioip_base &&
         rf_word(s, AUDIOIP_CAPTURE_CH1 + 4) == s->audioip_size &&
         rf_word(s, AUDIOIP_CAPTURE_CH1 + 0x30) == AUDIOIP_CAPTURE_RUN)) {
        return s->audioip_base + s->audioip_offset;
    }
    return fallback;
}

/*
 * AudioIp ch2 writes absolute ring addresses. +0x0C is the firmware
 * producer and +0x14 is the hardware consumer. Stop deactivates output.
 */
static void audioip_output_ready(void *opaque, int free_bytes)
{
    /* The DMA timer supplies frames at the programmed hardware rate. */
}

static void audioip_playback_stop(CXDRegfileState *s)
{
    timer_del(s->playback_timer);
    AUD_set_active_out(s->playback_voice, false);
    s->playback_size = 0;
}

static void audioip_playback_tick(void *opaque)
{
    CXDRegfileState *s = opaque;
    uint8_t samples[AUDIOIP_FRAMES_PER_MS * AUDIOIP_FRAME_BYTES];
    uint32_t producer = rf_word(s, AUDIOIP_PLAYBACK_CH2 + 0x0c);
    uint32_t ready, size, tail;
    size_t written;

    timer_mod(s->playback_timer, ++s->playback_deadline_ms);
    if (producer < s->playback_base || (producer & 63) ||
        producer - s->playback_base >= s->playback_size) {
        return;
    }

    producer -= s->playback_base;
    ready = (producer + s->playback_size - s->playback_offset) %
            s->playback_size;
    size = MIN(ready, sizeof(samples));
    tail = MIN(size, s->playback_size - s->playback_offset);
    if (!size) {
        return;
    }

    if (address_space_read(&address_space_memory,
                           s->playback_base + s->playback_offset,
                           MEMTXATTRS_UNSPECIFIED, samples, tail) != MEMTX_OK ||
        (tail < size &&
         address_space_read(&address_space_memory, s->playback_base,
                            MEMTXATTRS_UNSPECIFIED, samples + tail,
                            size - tail) != MEMTX_OK)) {
        audioip_playback_stop(s);
        return;
    }

    written = AUD_write(s->playback_voice, samples, size);
    s->playback_offset = (s->playback_offset + written) % s->playback_size;
}

static void audioip_playback_start(CXDRegfileState *s)
{
    uint32_t base = rf_word(s, AUDIOIP_PLAYBACK_CH2);
    uint32_t size = rf_word(s, AUDIOIP_PLAYBACK_CH2 + 4);

    if (s->playback_size ||
        rf_word(s, AUDIOIP_PLAYBACK_CH2 + 0x30) != AUDIOIP_PLAYBACK_RUN ||
        base < 0x80000000 || base >= 0xa0000000 || size < 64 ||
        size > 0xa0000000 - base || (base | size) & 63) {
        return;
    }

    s->playback_base = base;
    s->playback_size = size;
    s->playback_offset = 0;
    AUD_set_active_out(s->playback_voice, true);
    s->playback_deadline_ms = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 1;
    timer_mod(s->playback_timer, s->playback_deadline_ms);
}

/*
 * Stock MP4 playback programs channel 1 independently of the capture ring.
 * The configured start is +0x0c. +0x18 carries an exclusive producer limit
 * once the native driver replaces its initial 0xc0000000 flag value.
 */
static void audioip_monitor_stop(CXDRegfileState *s)
{
    timer_del(s->monitor_timer);
    AUD_set_active_out(s->monitor_voice, false);
    s->monitor_size = 0;
    s->monitor_limit = 0;
}

static void audioip_monitor_limit(CXDRegfileState *s)
{
    uint32_t address = rf_word(s, AUDIOIP_CAPTURE_CH1 + 0x18);

    if (address >= s->monitor_base && !(address & 63) &&
        address - s->monitor_base < s->monitor_size) {
        s->monitor_limit = address - s->monitor_base;
    }
}

static void audioip_monitor_tick(void *opaque)
{
    CXDRegfileState *s = opaque;
    uint8_t samples[AUDIOIP_FRAMES_PER_MS * AUDIOIP_FRAME_BYTES];
    uint32_t ready, length, tail;
    size_t written;

    timer_mod(s->monitor_timer, ++s->monitor_deadline_ms);
    ready = (s->monitor_limit + s->monitor_size - s->monitor_offset) %
            s->monitor_size;
    length = MIN(ready, sizeof(samples));
    if (!length) {
        return;
    }

    tail = MIN(length, s->monitor_size - s->monitor_offset);
    if (address_space_read(&address_space_memory,
                           s->monitor_base + s->monitor_offset,
                           MEMTXATTRS_UNSPECIFIED, samples, tail) != MEMTX_OK ||
        (tail < length &&
         address_space_read(&address_space_memory, s->monitor_base,
                            MEMTXATTRS_UNSPECIFIED, samples + tail,
                            length - tail) != MEMTX_OK)) {
        audioip_monitor_stop(s);
        return;
    }

    written = AUD_write(s->monitor_voice, samples, length);
    s->monitor_offset = (s->monitor_offset + written) % s->monitor_size;
}

static void audioip_monitor_start(CXDRegfileState *s)
{
    uint32_t base = rf_word(s, AUDIOIP_CAPTURE_CH1);
    uint32_t size = rf_word(s, AUDIOIP_CAPTURE_CH1 + 4);
    uint32_t start = rf_word(s, AUDIOIP_CAPTURE_CH1 + 0x0c);

    /* Channel 1 can mirror the microphone ring while channel 0 captures. */
    if (s->monitor_size ||
        rf_word(s, AUDIOIP_CAPTURE_CH0 + 0x30) == AUDIOIP_CAPTURE_RUN ||
        rf_word(s, AUDIOIP_CAPTURE_CH1 + 0x30) != AUDIOIP_MONITOR_START ||
        base < 0x80000000 || base >= 0xa0000000 || size < 64 ||
        size > 0xa0000000 - base || (base | size | start) & 63 ||
        start < base || start - base >= size) {
        return;
    }

    s->monitor_base = base;
    s->monitor_size = size;
    s->monitor_offset = start - base;
    s->monitor_limit = s->monitor_offset;
    audioip_monitor_limit(s);
    AUD_set_active_out(s->monitor_voice, true);
    s->monitor_deadline_ms = qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + 1;
    timer_mod(s->monitor_timer, s->monitor_deadline_ms);
}

static void audioip_monitor_write(CXDRegfileState *s, hwaddr reg,
                                  uint32_t value)
{
    uint32_t mode = rf_word(s, AUDIOIP_CAPTURE_CH1 + 0x30);

    if (reg == AUDIOIP_CAPTURE_CH1 + 0x30 &&
        mode != AUDIOIP_MONITOR_START && mode != AUDIOIP_MONITOR_FEED) {
        audioip_monitor_stop(s);
    } else if (reg == AUDIOIP_CAPTURE_CH1 + 0x38 && (value & 1)) {
        audioip_monitor_start(s);
    } else if (s->monitor_size &&
               ((reg == AUDIOIP_CAPTURE_CH1 + 0x18 &&
                 mode == AUDIOIP_MONITOR_START) ||
                (reg == AUDIOIP_CAPTURE_CH1 + 0x2c && (value & 1) &&
                 mode == AUDIOIP_MONITOR_FEED))) {
        audioip_monitor_limit(s);
    }
}

static uint64_t rf_read(void *opaque, hwaddr off, unsigned size)
{
    CXDRegfileState *s = opaque;
    hwaddr w = off & ~3ULL;
    uint32_t v = GPOINTER_TO_UINT(g_hash_table_lookup(s->regs,
                                  GUINT_TO_POINTER((guint)w)));
    /*
     * clkgen: CXD90014 clock generator blocks (kernel clk table
     * 0xF2A01000/02000/11000/12000/21000/22000, 0xF2901000, 0xF2A31000/
     * 32000).  av-cam.bin @0x438bccd4: write +0x160 = 3, poll +0x004 bit0,
     * write +0x030 = 1, poll +0x030 == 0.  Model: lock bit always set,
     * update request self-clears (hypothesis consistent with that code).
     */
    if (s->clkgen && w == 0x004) {
        v |= 1;
    } else if (s->clkgen && w == 0x030) {
        v = 0;
    }
    if (s->audioip_size) {
        v = audioip_capture_position(s, w, v);
    }
    if (s->monitor_size && w == AUDIOIP_CAPTURE_CH1 + 0x14) {
        v = s->monitor_base + s->monitor_offset;
    }
    if (s->playback_size && w == AUDIOIP_PLAYBACK_CH2 + 0x14) {
        v = s->playback_base + s->playback_offset;
    }
    if (s->audioip_timer && w == AUDIOIP_CAPTURE_CH0 + 0x14 &&
        trace_event_get_state_backends(TRACE_CXD_AUDIOIP_CAPTURE_POSITION)) {
        trace_cxd_audioip_capture_position(g_get_real_time(),
                                            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                            s->audioip_size, v);
    }
    v >>= (off & 3) * 8;
    if (size < 4) {
        v &= (1u << (size * 8)) - 1;
    }
    qemu_log_mask(LOG_UNIMP, "%s: rd%u 0x%08" HWADDR_PRIx " -> 0x%x\n",
                  s->name, size, s->base + off, v);
    return v;
}

static void rf_write(void *opaque, hwaddr off, uint64_t v, unsigned size)
{
    CXDRegfileState *s = opaque;
    hwaddr w = off & ~3ULL;
    uint32_t old = GPOINTER_TO_UINT(g_hash_table_lookup(s->regs,
                                    GUINT_TO_POINTER((guint)w)));
    unsigned sh = (off & 3) * 8;
    uint32_t mask = size >= 4 ? 0xffffffffu : ((1u << (size * 8)) - 1) << sh;
    uint32_t nv = (old & ~mask) | (((uint32_t)v << sh) & mask);
    nv &= ~GPOINTER_TO_UINT(g_hash_table_lookup(s->acl,
                            GUINT_TO_POINTER((guint)w)));
    g_hash_table_insert(s->regs, GUINT_TO_POINTER((guint)w),
                        GUINT_TO_POINTER(nv));
    if (s->monitor_timer && w >= AUDIOIP_CAPTURE_CH1 &&
        w < AUDIOIP_CAPTURE_CH1 + 0x40) {
        audioip_monitor_write(s, w, nv);
    }
    if (s->playback_timer) {
        if (w == AUDIOIP_PLAYBACK_CH2 + 0x30 && nv != AUDIOIP_PLAYBACK_RUN) {
            audioip_playback_stop(s);
        } else if (w == AUDIOIP_PLAYBACK_CH2 + 0x38 && (nv & 1)) {
            audioip_playback_start(s);
        }
    }
    if (s->audioip_timer && w == AUDIOIP_CAPTURE_CH0 + 0x30) {
        if (nv == AUDIOIP_CAPTURE_RUN && s->monitor_size) {
            audioip_monitor_stop(s);
        }
        audioip_capture_mode(s, nv);
        if (trace_event_get_state_backends(TRACE_CXD_AUDIOIP_CAPTURE_MODE)) {
            trace_cxd_audioip_capture_mode(g_get_real_time(),
                                            qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL),
                                            nv, s->audioip_base, s->audioip_size);
        }
    }
    qemu_log_mask(LOG_UNIMP, "%s: wr%u 0x%08" HWADDR_PRIx " = 0x%" PRIx64
                  "\n", s->name, size, s->base + off, v);
}

static const MemoryRegionOps rf_ops = {
    .read = rf_read, .write = rf_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

static void rf_reset(DeviceState *dev)
{
    CXDRegfileState *s = CXD_REGFILE(dev);
    if (s->audioip_timer) {
        audioip_capture_stop(s);
    }
    if (s->playback_timer) {
        audioip_playback_stop(s);
    }
    if (s->monitor_timer) {
        audioip_monitor_stop(s);
    }
    g_hash_table_remove_all(s->regs);
    parse_pairs(s->init, s->regs);
}

static void rf_realize(DeviceState *dev, Error **errp)
{
    CXDRegfileState *s = CXD_REGFILE(dev);
    if (s->audioip_capture && s->base == 0xf0000000) {
        s->audioip_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL,
                                      audioip_capture_tick, s);
    }
    if ((s->audioip_playback || s->audioip_monitor) &&
        s->base == 0xf0000000) {
        struct audsettings format = {
            .freq = 48000, .nchannels = 2, .fmt = AUDIO_FORMAT_S16,
            .endianness = 0,
        };
        if (!AUD_register_card("A5000 AudioIp", &s->playback_card, errp)) {
            return;
        }
        if (s->audioip_playback) {
            s->playback_voice = AUD_open_out(&s->playback_card, NULL,
                                            "AudioIp ch2", s,
                                            audioip_output_ready, &format);
            if (!s->playback_voice) {
                error_setg(errp, "cannot open AudioIp channel 2 output");
                return;
            }
            s->playback_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL,
                                            audioip_playback_tick, s);
        }
        if (s->audioip_monitor) {
            s->monitor_voice = AUD_open_out(&s->playback_card, NULL,
                                           "AudioIp ch1", s,
                                           audioip_output_ready, &format);
            if (!s->monitor_voice) {
                error_setg(errp, "cannot open AudioIp channel 1 output");
                return;
            }
            s->monitor_timer = timer_new_ms(QEMU_CLOCK_VIRTUAL,
                                           audioip_monitor_tick, s);
        }
    }
    s->regs = g_hash_table_new(g_direct_hash, g_direct_equal);
    s->acl = g_hash_table_new(g_direct_hash, g_direct_equal);
    parse_pairs(s->autoclear, s->acl);
    memory_region_init_io(&s->mr, OBJECT(dev), &rf_ops, s,
                          s->name ? s->name : "regfile", s->size);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->mr);
}

static const Property rf_props[] = {
    DEFINE_PROP_UINT64("size", CXDRegfileState, size, 0x1000),
    DEFINE_PROP_UINT64("base", CXDRegfileState, base, 0),
    DEFINE_PROP_STRING("name", CXDRegfileState, name),
    DEFINE_PROP_BOOL("clkgen", CXDRegfileState, clkgen, false),
    DEFINE_AUDIO_PROPERTIES(CXDRegfileState, playback_card),
    DEFINE_PROP_BOOL("audioip-playback", CXDRegfileState, audioip_playback, false),
    DEFINE_PROP_BOOL("audioip-monitor-playback", CXDRegfileState,
                     audioip_monitor, false),
    DEFINE_PROP_BOOL("audioip-capture", CXDRegfileState, audioip_capture, false),
    DEFINE_PROP_STRING("init", CXDRegfileState, init),
    DEFINE_PROP_STRING("autoclear", CXDRegfileState, autoclear),
};

static void rf_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    dc->realize = rf_realize;
    device_class_set_legacy_reset(dc, rf_reset);
    device_class_set_props(dc, rf_props);
}

static void rf_finalize(Object *obj)
{
    CXDRegfileState *s = CXD_REGFILE(obj);

    if (s->audioip_timer) {
        timer_free(s->audioip_timer);
    }
    if (s->playback_timer) {
        timer_free(s->playback_timer);
    }
    if (s->monitor_timer) {
        timer_del(s->monitor_timer);
        timer_free(s->monitor_timer);
    }
    if (s->monitor_voice) {
        AUD_close_out(&s->playback_card, s->monitor_voice);
    }
    if (s->playback_voice) {
        AUD_close_out(&s->playback_card, s->playback_voice);
    }
    if (s->playback_card.name) {
        AUD_remove_card(&s->playback_card);
    }
}

static const TypeInfo rf_info = {
    .name = TYPE_CXD_REGFILE,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(CXDRegfileState),
    .instance_finalize = rf_finalize,
    .class_init = rf_class_init,
};

static void rf_register(void)
{
    type_register_static(&rf_info);
}
type_init(rf_register)
