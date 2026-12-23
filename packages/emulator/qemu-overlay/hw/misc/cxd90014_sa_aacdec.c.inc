/*
 * CXD90014 SA3 AAC playback decoder, program "D701", and AC-3 decoder,
 * program "D601" (opt-in: aac-decode=on).
 *
 * Models the shared workspace contract of sa_aaclcdec.bin, which the ARM
 * also uses for sa_ac3dec.bin (AVCHD).  The decoding itself is done by the
 * host's ffmpeg [H]; cursors, samples and replies are the guest's.
 * Reports: docs/RE/playback/0001 section 8, 0004 section 4 and 0005.
 * "DSP" offsets below are file offsets in that program.
 *
 * Workspace (mailbox C):
 *   ARM cursors  +0x04 PCM read, +0x0C stream write, +0x14 report write
 *   DSP cursors  +0x24 PCM write, +0x2C stream read, +0x34 report read
 *   +0x100 command batch busy, +0x104 poll, +0x108 count, +0x10C commands
 *   +0x200 ten 32-byte replies: +0x00 valid, +0x08 opcode, +0x0C length,
 *          +0x10 argument
 *   +0x42C heartbeat
 * Input report (32 bytes): word 0 bit 31 end of stream, bit 29 access unit,
 *   +0x14 access unit bytes.
 * Commands: 0x61 start, and at a given sample: 0x69 cut to silence, 0x71
 *   resume from the cut or from a muted start, 0x65 stop.  The targets must
 *   lie ahead, but a late 0x71 acts at once (DSP 0x6718..0x679C).  0x73 drops
 *   that many samples of the stream; 0x71 waits for it (DSP 0x647C, 0x671C).
 * Replies:  0x24 ready, 0x70 cut done, 0x72 resume done, 0x66 stop done,
 *   0x68 end of stream, 0x74 samples dropped (the ARM ignores it).
 * Sample numbers count stereo frames from the start command.
 *
 * Idle (event 3, callback 0x10A0): every stop of the decoder (0x4F30 0x68,
 * 0x4DE2 0x66) or of the silence worker (0x6700 0x68, 0x6740 0x66) queues
 * event 3.  Entered from decoding or silence, it calls 0x52FC on each loop
 * pass: memset 0 (0x84F0) of the PCM ring from the write cursor up to one
 * byte before the ARM's reader, advancing +0x24, until one ring size has been
 * written; then it clears its state and posts [0x77, 8] (0x6A04).  So the
 * reader plays silence, not old ring data, between the last sample and the
 * ARM's 0x65 target.  0x65 in this state is dropped without a reply
 * (0x6E3C..0x6E44).  Batch command 0x07 (0x7050) zeroes the whole PCM ring
 * (0x21A0) and replies [0x08, 8].  The ARM ignores 0x08 and 0x77 (default
 * case 0x4389E588).  D601 has the same 0x77 sender (0x5C64) [H: its fill was
 * not traced].  docs/RE/movie/0010 section 1.
 */
#define SA_AACD_UNIT        1024        /* frames per access unit */
#define SA_AACD_UNIT_AC3    1536
#define SA_AACD_BATCH       14          /* access units per host call [H] */
/*
 * Samples kept ahead of the reader.  The ARM gives each target as six to
 * eight vsyncs (4800 to 6408 samples) after its read cursor and the DSP only
 * answers a target that still lies ahead, so the lead must be smaller [H].
 */
#define SA_AACD_LEAD        4096
/*
 * After a muted start the ARM gives 0x71 about 3200 samples, counted from the
 * start, while its reader still stands.  Keep the silence shorter [H].
 */
#define SA_AACD_LEAD_MUTED  1024
#define SA_AACD_UNIT_MAX    8184        /* ADTS frame limit less header */
#define SA_AACD_REPLIES     10

static bool sa_aacd_offset(const CxdSaAacRing *ring, uint32_t address,
                           uint32_t *offset)
{
    *offset = address - ring->base;
    return address >= ring->base && *offset < ring->size;
}

static void sa_aacd_write_pcm(SaAacDec *d, const uint8_t *pcm, uint32_t frames)
{
    const CxdSaAacRing *ring = &d->rings.pcm;
    uint32_t bytes = frames * 4;

    while (bytes) {
        uint32_t n = MIN(bytes, ring->size - d->pcm_write);

        cpu_physical_memory_write(ring->base + d->pcm_write, pcm, n);
        d->pcm_write = (d->pcm_write + n) % ring->size;
        pcm += n;
        bytes -= n;
    }
    d->progress += frames;
    sa_aac_write_word(d->workspace + 0x24, ring->base + d->pcm_write);
}

/* Post a reply in the next slot.  The valid word goes last. */
static bool sa_aacd_reply(SaAacDec *d, uint32_t opcode, uint32_t argument)
{
    uint32_t slot = d->workspace + 0x200 + 32 * d->reply;
    uint8_t reply[32] = { 0 };

    if (sa_rd32(slot)) {
        return false;
    }
    stl_le_p(reply + 8, opcode);
    if (opcode != 0x24) {
        stl_le_p(reply + 0x0c, opcode == 0x68 ? 0x0c : 8);
    }
    stl_le_p(reply + 0x10, argument);
    cpu_physical_memory_write(slot, reply, sizeof(reply));
    sa_aac_write_word(slot, 1);
    d->reply = (d->reply + 1) % SA_AACD_REPLIES;
    qemu_log_mask(LOG_UNIMP, "cxd90014-sa3: aac reply %02x argument %u at "
                  "sample %u, read %u\n", opcode, argument, d->progress,
                  d->consumed);
    return true;
}

/* Follow the ARM's read cursor since the start command. */
static bool sa_aacd_consume(SaAacDec *d)
{
    const CxdSaAacRing *ring = &d->rings.pcm;
    uint32_t offset, delta;

    if (!sa_aacd_offset(ring, sa_rd32(d->workspace + 4), &offset)) {
        return false;
    }
    delta = (offset + ring->size - d->pcm_read) % ring->size;
    if (delta < ring->size / 2) {
        d->consumed += delta / 4;
        d->pcm_read = (d->pcm_read + delta / 4 * 4) % ring->size;
    }
    return true;
}

/* Batch command 0x07 (DSP 0x7050 -> 0x21A0): zero the whole PCM ring. */
static void sa_aacd_clear_ring(SaAacDec *d)
{
    static const uint8_t zero[4096];
    const CxdSaAacRing *ring = &d->rings.pcm;

    for (uint32_t at = 0; at < ring->size; at += sizeof(zero)) {
        cpu_physical_memory_write(ring->base + at, zero,
                                  MIN(sizeof(zero), ring->size - at));
    }
}

/*
 * Idle state 3 (DSP 0x10A0 -> 0x52FC): zero what the reader has played, from
 * the write cursor up to just before the read cursor.  The DSP leaves one
 * byte; four keep +0x24 on a frame [H].  The first pass runs at once, so the
 * zeros are in place before the reader passes the last sample.
 */
static void sa_aacd_fill(SaAacDec *d)
{
    static const uint8_t zero[4096];
    const CxdSaAacRing *ring = &d->rings.pcm;
    uint32_t read, free, n;

    if (!sa_aacd_offset(ring, sa_rd32(d->workspace + 4), &read)) {
        return;
    }
    free = (read + ring->size - d->pcm_write) % ring->size;
    if (!free) {
        free = ring->size;      /* nothing unread is left */
    }
    n = MIN(free - MIN(free, 4), ring->size - d->filled) & ~3u;
    while (n) {
        uint32_t part = MIN(MIN(n, ring->size - d->pcm_write), sizeof(zero));

        cpu_physical_memory_write(ring->base + d->pcm_write, zero, part);
        d->pcm_write = (d->pcm_write + part) % ring->size;
        d->filled += part;
        n -= part;
    }
    sa_aac_write_word(d->workspace + 0x24, ring->base + d->pcm_write);
    if (d->filled >= ring->size) {
        /*
         * 0x54C8: state cleared, [0x77, 8].  The reader must play a whole
         * ring first, so this is rare; not posted, since a stale slot could
         * hold back the next 0x24 [H].
         */
        d->filling = false;
    }
}

/* A stop reply (0x66 or 0x68) queues event 3. */
static void sa_aacd_idle(SaAacDec *d)
{
    d->playing = d->cut = d->resume = d->stop = false;
    d->filling = true;
    d->filled = 0;
    sa_aacd_fill(d);
}

static void sa_aacd_start(SaAacDec *d, const uint8_t *command)
{
    uint32_t offset;

    if (!sa_aacd_offset(&d->rings.pcm, ldl_le_p(command + 8), &offset) ||
        (offset & 3)) {
        return;
    }
    /* The first sample goes to the requested address, not the ring base. */
    d->pcm_write = d->pcm_read = offset;
    d->progress = d->consumed = 0;
    d->playing = true;
    d->silent = !ldl_le_p(command + 0x14);
    d->cut = d->resume = d->stop = d->ended = d->dropping = false;
    d->filling = false;
    d->drop = 0;
    g_byte_array_set_size(d->history, 0);
    g_byte_array_set_size(d->held, 0);
    sa_aac_write_word(d->workspace + 0x24, d->rings.pcm.base + offset);
}

static bool sa_aacd_setup(SaAacDec *d, const uint8_t *command, uint32_t opcode)
{
    CxdSaAacRing ring = { ldl_le_p(command + 0x10), ldl_le_p(command + 0x14) };

    if (!sa_aac_ddr_range(ring.base, ring.size) || (ring.size & 31)) {
        return false;
    }
    if (opcode == 1) {
        d->rings.pcm = ring;
    } else if (opcode == 3) {
        d->rings.es = ring;
    } else {
        d->rings.reports = ring;
    }
    return true;
}

/* Command batch dispatcher, DSP 0x77EC..0x7878. */
static void sa_aacd_commands(SaAacDec *d)
{
    uint8_t batch[0xf4];
    uint32_t count = sa_rd32(d->workspace + 0x108), at = 0;
    bool setup = false;

    if (sa_rd32(d->workspace + 0x100) != 1) {
        return;
    }
    cpu_physical_memory_read(d->workspace + 0x10c, batch, sizeof(batch));
    for (; count; count--) {
        const uint8_t *command = batch + at;
        uint32_t opcode, length, value;

        if (at > sizeof(batch) - 8) {
            break;
        }
        opcode = ldl_le_p(command);
        length = ldl_le_p(command + 4);
        if (length < 8 || (length & 3) || length > sizeof(batch) - at) {
            break;
        }
        value = length >= 12 ? ldl_le_p(command + 8) : 0;
        if (opcode == 0x23) {
            memset(&d->rings, 0, sizeof(d->rings));
            d->playing = d->filling = false;
            setup = true;
        } else if ((opcode == 1 || opcode == 3 || opcode == 5) &&
                   length == 24) {
            setup &= sa_aacd_setup(d, command, opcode);
        } else if (opcode == 0x07 && length == 8 && d->rings.pcm.size) {
            sa_aacd_clear_ring(d);
            sa_aacd_reply(d, 0x08, 0);  /* ignored by the ARM; best effort */
        } else if (opcode == 0x61 && length == 0x38 && d->rings.pcm.size) {
            sa_aacd_start(d, command);
        } else if (d->filling && (opcode == 0x65 || opcode == 0x69)) {
            /* state 3: no target, no reply */
        } else if (opcode == 0x69 && length == 0x10) {
            d->cut = true;
            d->cut_at = value;
        } else if (opcode == 0x71 && length == 0x0c) {
            d->resume = true;
            d->resume_at = value;
        } else if (opcode == 0x73 && length == 0x0c) {
            d->dropping = true;
            d->drop += value;
        } else if (opcode == 0x65 && length == 0x0c) {
            d->stop = true;
            d->stop_at = value;
        }
        if (opcode > 0x53) {
            qemu_log_mask(LOG_UNIMP, "cxd90014-sa3: aac command %02x/%x %08x "
                          "%08x %08x %08x at sample %u, read %u\n", opcode,
                          length, value, ldl_le_p(command + 12),
                          ldl_le_p(command + 16), ldl_le_p(command + 20),
                          d->progress, d->consumed);
        }
        at += length;
    }
    if (setup && d->rings.pcm.size && d->rings.es.size &&
        d->rings.reports.size && !sa_aacd_reply(d, 0x24, 0)) {
        return;
    }
    sa_aac_write_word(d->workspace + 0x100, 0);
}

/*
 * Both codecs need one access unit of overlap, so each host call repeats the
 * last two units of the call before it and drops their samples.
 */
static uint8_t *sa_aacd_host_decode(const SaAacDec *d, uint32_t units,
                                    char **buffer)
{
    const char *const decode[] = {
        "ffmpeg", "-nostdin", "-v", "error", "-xerror", "-threads", "1",
        "-f", d->ac3 ? "ac3" : "aac", "-i", "@in", "-ac", "2", "-ar", "48000",
        "-f", "s16le", "@out", NULL,
    };
    gsize length = 0;

    *buffer = sa_host_tool(decode, d->history, &length);
    if (!*buffer || length < units * d->unit * 4) {
        return NULL;
    }
    return (uint8_t *)*buffer + length - units * d->unit * 4;
}

/*
 * Decode up to @units access units into the held samples.  Sets the end flag
 * at the end record.
 */
static void sa_aacd_decode(SaAacDec *d, uint32_t units)
{
    const CxdSaAacRing *es = &d->rings.es, *reports = &d->rings.reports;
    uint32_t es_read, es_write, report_read, report_write, taken = 0, kept;
    g_autofree char *buffer = NULL;

    if (!sa_aacd_offset(es, sa_rd32(d->workspace + 0x0c), &es_write) ||
        !sa_aacd_offset(es, sa_rd32(d->workspace + 0x2c), &es_read) ||
        !sa_aacd_offset(reports, sa_rd32(d->workspace + 0x14),
                        &report_write) ||
        !sa_aacd_offset(reports, sa_rd32(d->workspace + 0x34),
                        &report_read) || ((report_write | report_read) & 31)) {
        return;
    }
    while (report_read != report_write && taken < units && !d->ended) {
        uint8_t report[32];
        uint32_t size, flags;
        uint32_t available = (es_write + es->size - es_read) % es->size;

        cpu_physical_memory_read(reports->base + report_read, report,
                                 sizeof(report));
        flags = ldl_le_p(report);
        size = ldl_le_p(report + 0x14);
        if (size > SA_AACD_UNIT_MAX || size > available ||
            !(flags & 0xa0000000)) {
            break;
        }
        if (size) {
            uint32_t head = d->ac3 ? 0 : 7;     /* ADTS header for AAC */
            uint32_t frame = size + head, at = d->history->len;
            uint8_t header[7] = {
                0xff, 0xf1, 0x4c, 0x80 | frame >> 11, frame >> 3,
                (frame & 7) << 5 | 0x1f, 0xfc,
            };

            g_byte_array_append(d->history, header, head);
            g_byte_array_set_size(d->history, at + frame);
            sa_aac_read_pcm(es, es_read, d->history->data + at + head, size);
            es_read = (es_read + size) % es->size;
            d->last[0] = d->last[1];
            d->last[1] = frame;
            taken++;
        }
        d->ended = flags >> 31;
        report_read = (report_read + sizeof(report)) % reports->size;
    }
    sa_aac_write_word(d->workspace + 0x2c, es->base + es_read);
    sa_aac_write_word(d->workspace + 0x34, reports->base + report_read);
    if (!taken) {
        return;
    }
    uint8_t *pcm = sa_aacd_host_decode(d, taken, &buffer);
    if (!pcm) {
        qemu_log_mask(LOG_UNIMP, "cxd90014-sa3: aac host decode failed\n");
        buffer = g_malloc0(taken * d->unit * 4);
        pcm = (uint8_t *)buffer;
    }
    g_byte_array_append(d->held, pcm, taken * d->unit * 4);
    kept = MIN(d->last[0] + d->last[1], d->history->len);
    g_byte_array_remove_range(d->history, 0, d->history->len - kept);
}

/* Publish up to @frames samples: silence, or decoded ones. */
static void sa_aacd_publish(SaAacDec *d, uint32_t frames)
{
    static const uint8_t zero[SA_AACD_LEAD * 4];

    if (d->silent) {
        sa_aacd_write_pcm(d, zero, frames);
        return;
    }
    if (d->held->len / 4 < frames && !d->ended) {
        sa_aacd_decode(d, SA_AACD_BATCH);
    }
    frames = MIN(frames, d->held->len / 4);
    if (frames) {
        sa_aacd_write_pcm(d, d->held->data, frames);
        g_byte_array_remove_range(d->held, 0, frames * 4);
    }
}

/* Command 0x73: drop decoded samples.  The stream may arrive later. */
static void sa_aacd_drop(SaAacDec *d)
{
    while (d->drop) {
        if (!d->held->len && !d->ended) {
            sa_aacd_decode(d, SA_AACD_BATCH);
        }
        uint32_t frames = MIN(d->drop, d->held->len / 4);

        if (!frames) {
            break;
        }
        g_byte_array_remove_range(d->held, 0, frames * 4);
        d->drop -= frames;
    }
    if ((!d->drop || d->ended) && sa_aacd_reply(d, 0x74, 0)) {
        d->dropping = false;
        d->drop = 0;
    }
}

/* Produce samples up to the next target and answer it there. */
static void sa_aacd_produce(SaAacDec *d)
{
    uint32_t target = 0, opcode = 0, limit;
    uint32_t lead = d->silent && !d->consumed ? SA_AACD_LEAD_MUTED :
                    SA_AACD_LEAD;
    bool *request = NULL;

    if (d->filling) {
        sa_aacd_fill(d);
        return;
    }
    if (!d->playing || !sa_aacd_consume(d)) {
        return;
    }
    if (d->silent && d->dropping) {
        sa_aacd_drop(d);
    }
    if (d->cut) {
        request = &d->cut;
        target = d->cut_at;
        opcode = 0x70;
    } else if (d->silent && d->resume && !d->dropping) {
        request = &d->resume;
        target = MAX(d->resume_at, d->progress);
        opcode = 0x72;
    } else if (d->stop) {
        request = &d->stop;
        target = d->stop_at;
        opcode = 0x66;
    }
    if (request && target < d->progress) {
        *request = false;       /* already played: the DSP does not answer */
        return;
    }

    limit = d->consumed + MIN(lead, d->rings.pcm.size / 4 - 1);
    if (request) {
        limit = MIN(limit, target);
    }
    if (limit > d->progress) {
        /* A reader that ran ahead gets the missed samples first. */
        sa_aacd_publish(d, MIN(limit - d->progress, SA_AACD_LEAD));
    }

    if (request && d->progress == target) {
        if (sa_aacd_reply(d, opcode, 0)) {
            *request = false;
            d->silent = opcode == 0x70;
            if (opcode == 0x66) {
                sa_aacd_idle(d);
            }
        }
    } else if (d->ended && !d->silent && !d->held->len) {
        /* DSP 0x5D3E..0x5D8A: the decoder stops itself at the end mark. */
        if (sa_aacd_reply(d, 0x68, d->progress)) {
            sa_aacd_idle(d);
        }
    }
}

/* Doorbell C: one service pass.  Returns false if no decoder is running. */
static bool sa_aacd_service(CxdSaState *s)
{
    SaAacDec *d = &s->aacdec;
    uint32_t poll;

    if (!d->workspace) {
        return false;
    }
    poll = sa_rd32(d->workspace + 0x104);
    if (poll != d->last_poll) {
        d->last_poll = poll;
        sa_aac_write_word(d->workspace + 0x42c, ++d->heartbeat);
    }
    sa_aacd_commands(d);
    sa_aacd_produce(d);
    return true;
}

static void sa_aacd_reset(CxdSaState *s)
{
    g_clear_pointer(&s->aacdec.history, g_byte_array_unref);
    g_clear_pointer(&s->aacdec.held, g_byte_array_unref);
    memset(&s->aacdec, 0, sizeof(s->aacdec));
}

/*
 * The D701 and D601 installs arm factors A and C (0x80 each) and leaves the
 * second word of mailbox C zero.  Recognise the program by its image header;
 * factor C then reports the core ready.
 */
static bool sa_aacd_boot(CxdSaState *s)
{
    uint32_t program = R(0x150), workspace = R(0x210), id;

    sa_aacd_reset(s);
    id = program && program <= 0x1fffffd0 ? sa_rd32(zj_pa(program) + 4) : 0;
    if (!s->aac_decode || s->index != 3 || R(SA_PROG) != 0x80000000 ||
        s->mask[0] != 0x80 || s->mask[2] != 0x80 || !program ||
        program > 0x1fffffd0 || R(0x214) || (workspace & 31) ||
        !sa_aac_ddr_range(workspace, 0x440) ||
        sa_rd32(zj_pa(program)) != UINT32_MAX ||
        (id != 0x00d700ff && id != 0x00d600ff)) {
        return false;
    }
    s->aacdec.ac3 = id == 0x00d600ff;
    s->aacdec.unit = s->aacdec.ac3 ? SA_AACD_UNIT_AC3 : SA_AACD_UNIT;
    s->aacdec.workspace = workspace;
    s->aacdec.history = g_byte_array_new();
    s->aacdec.held = g_byte_array_new();
    return true;
}
