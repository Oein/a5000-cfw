/*
 * CXD90014 SA0 H.264 playback decoder (opt-in: avc-decode=on).
 *
 * Models the mailbox contract of the DSP program
 * sa_avcd_compatible_zma.bin.  Macroblock decoding is done by the host's
 * ffmpeg [H]; records, rings, fences and surfaces are the guest's.
 * Reports: docs/RE/playback/0001 section 8, docs/RE/playback/0004.
 * "DSP" offsets below are file offsets in that program.
 *
 * Startup table (bus address in mailbox A, valid when +0x14 = 1):
 *   +0x00 submission ring, +0x04 completion ring, +0x08 eight result
 *   records, +0x10 fence words, one per picture slot.
 * Ring: entries from +0x00, +0x54 capacity, +0x58 write index (next free),
 *   +0x5C end flag, +0x60 read index (last consumed).
 * Record (0x120 bytes): +0x00 type (1 = picture), +0x04 luma, +0x08 chroma,
 *   +0x0C bytes per luma field, +0x28 subslot, +0x2B picture slot,
 *   +0x40 ticket, +0x4C picture control (+0x18 = 1: field picture),
 *   +0x50 stream descriptor.  A bottom field has an odd subslot.
 * Stream descriptor: +0x00/+0x04 size in macroblocks (of the field, if the
 *   picture is one), +0x1F bit cursor,
 *   +0x28 byte cursor, +0x2C/+0x30 elementary stream ring.  For MP4 the
 *   ring holds NAL units with a 4-byte big-endian length, parameter sets
 *   first.  For AVCHD it holds the stream as it is in the file, with start
 *   codes and an SPS in every access unit that starts a group of pictures.
 */
#define SA_AVCD_RING_HEADER 0x64
#define SA_AVCD_MAX_WIDTH   1920
#define SA_AVCD_MAX_HEIGHT  1088
#define SA_AVCD_FIELD_LUMA  (SA_AVCD_MAX_WIDTH * SA_AVCD_MAX_HEIGHT / 2)
#define SA_AVCD_NAL_MAX     0x100000
#define SA_AVCD_BEFORE      0x10000 /* search for parameter sets [H] */
#define SA_AVCD_LOOKAHEAD   30      /* pictures decoded ahead [H] */
#define SA_AVCD_POLL_MS     2

static bool sa_avcd_bus_range(uint32_t bus, uint32_t bytes)
{
    uint32_t offset = bus & 0x1fffffff;

    return (bus & 0x60000000) == 0 && offset >= 0x100000 &&
           bytes <= 0x20000000 - offset;
}

static uint32_t sa_avcd_word(uint32_t bus)
{
    return sa_rd32(zj_pa(bus));
}

/*
 * Run a host media tool on @input and return its output, or NULL.  "@in"
 * and "@out" in @args are replaced by temporary files; without "@out" the
 * standard output is returned.
 */
static char *sa_host_tool(const char *const *args, const GByteArray *input,
                          gsize *length)
{
    g_autofree char *directory = g_dir_make_tmp("a5k-play-XXXXXX", NULL);
    g_autoptr(GPtrArray) argv = g_ptr_array_new();
    g_autofree char *in = NULL, *out = NULL, *text = NULL;
    char *result = NULL;
    bool file = false;
    int status;

    if (!directory) {
        return NULL;
    }
    in = g_build_filename(directory, "in", NULL);
    out = g_build_filename(directory, "out", NULL);
    for (; *args; args++) {
        bool is_out = g_str_equal(*args, "@out");

        file |= is_out;
        g_ptr_array_add(argv, is_out ? out : g_str_equal(*args, "@in") ? in :
                        (char *)*args);
    }
    g_ptr_array_add(argv, NULL);
    if (g_file_set_contents(in, (const char *)input->data, input->len, NULL) &&
        g_spawn_sync(NULL, (char **)argv->pdata, NULL,
                     G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
                     NULL, NULL, &text, NULL, &status, NULL) &&
        g_spawn_check_exit_status(status, NULL)) {
        if (file) {
            g_file_get_contents(out, &result, length, NULL);
        } else {
            result = g_steal_pointer(&text);
            *length = strlen(result);
        }
    }
    unlink(out);
    unlink(in);
    rmdir(directory);
    return result;
}

/* Read @size bytes at ring offset @at.  The ring wraps. */
static void sa_avcd_es_read(const SaAvcDec *d, uint32_t at, uint8_t *data,
                            uint32_t size)
{
    uint32_t first = MIN(size, d->es_size - at);

    cpu_physical_memory_read(zj_pa(d->es_base) + at, data, first);
    cpu_physical_memory_read(zj_pa(d->es_base), data + first, size - first);
}

static uint32_t sa_avcd_es_add(const SaAvcDec *d, uint32_t at, uint32_t n)
{
    return (at + n) % d->es_size;
}

/*
 * The NAL unit at ring offset @at, which is at its length word or at the
 * zeros of its start code.  In a stream with start codes a NAL unit ends at
 * two zero bytes followed by 0 or 1; emulation prevention keeps these out of
 * the NAL unit itself.
 */
static bool sa_avcd_nal(const SaAvcDec *d, uint32_t at, SaAvcNal *nal)
{
    uint8_t b[256];

    if (!d->annexb) {
        sa_avcd_es_read(d, at, b, 6);
        nal->start = sa_avcd_es_add(d, at, 4);
        nal->size = ldl_be_p(b);
        nal->next = sa_avcd_es_add(d, nal->start, nal->size % d->es_size);
        memcpy(nal->head, b + 4, 2);
        return nal->size >= 2 && nal->size <= SA_AVCD_NAL_MAX &&
               nal->size <= d->es_size / 2 && !(b[4] & 0x80);
    }

    uint32_t zeros = 0;

    sa_avcd_es_read(d, at, b, sizeof(b));
    while (zeros < sizeof(b) - 3 && !b[zeros]) {
        zeros++;
    }
    if (zeros < 2 || b[zeros] != 1 || (b[zeros + 1] & 0x80)) {
        return false;
    }
    nal->start = sa_avcd_es_add(d, at, zeros + 1);
    memcpy(nal->head, b + zeros + 1, 2);
    for (uint32_t done = 0; done < MIN(SA_AVCD_NAL_MAX, d->es_size / 2);
         done += sizeof(b) - 2) {
        sa_avcd_es_read(d, sa_avcd_es_add(d, nal->start, done), b, sizeof(b));
        for (unsigned i = 0; i < sizeof(b) - 2; i++) {
            if (!b[i] && !b[i + 1] && b[i + 2] <= 1) {
                nal->size = done + i;
                nal->next = sa_avcd_es_add(d, nal->start, nal->size);
                return nal->size >= 2;
            }
        }
    }
    return false;
}

static void sa_avcd_append_nal(const SaAvcDec *d, uint32_t at, uint32_t size,
                               GByteArray *stream)
{
    static const uint8_t start_code[] = { 0, 0, 0, 1 };
    uint32_t length = stream->len;

    g_byte_array_append(stream, start_code, sizeof(start_code));
    g_byte_array_set_size(stream, length + sizeof(start_code) + size);
    sa_avcd_es_read(d, at, stream->data + length + sizeof(start_code), size);
}

/*
 * Keep the parameter sets: in a ring with length words they lead the ring and
 * the stream overwrites them.  With start codes they are in the access unit
 * of the IDR picture at @slice, in front of it.
 */
static bool sa_avcd_parameters(SaAvcDec *d, uint32_t slice)
{
    g_autoptr(GByteArray) sps = g_byte_array_new();
    g_autoptr(GByteArray) pps = g_byte_array_new();
    uint32_t at = 0, walked = 0;
    unsigned kind = 0;

    if (d->parameters && !d->annexb) {
        return true;
    }
    if (d->annexb) {
        uint8_t b[4];

        /* Step back to the SPS, but not over another picture. */
        for (uint32_t back = 4; back < SA_AVCD_BEFORE && kind != 7; back++) {
            at = sa_avcd_es_add(d, slice, d->es_size - back);
            sa_avcd_es_read(d, at, b, 4);
            kind = !b[0] && !b[1] && b[2] == 1 ? b[3] & 31 : 0;
            if (kind == 1 || kind == 5) {
                return false;
            }
        }
        d->unit = at;
    }
    for (unsigned n = 0; n < 16 && walked < SA_AVCD_BEFORE; n++) {
        SaAvcNal nal;

        if (!sa_avcd_nal(d, at, &nal)) {
            break;
        }
        unsigned type = nal.head[0] & 31;

        if (type == 1 || type == 5) {
            break;
        }
        if ((type == 7 || type == 8) && nal.size <= 0x400) {
            GByteArray *set = type == 7 ? sps : pps;

            g_byte_array_set_size(set, 0);
            sa_avcd_append_nal(d, nal.start, nal.size, set);
        }
        walked += (nal.next + d->es_size - at) % d->es_size;
        at = nal.next;
    }
    if (!sps->len || !pps->len) {
        return false;
    }
    g_byte_array_append(sps, pps->data, pps->len);
    g_clear_pointer(&d->parameters, g_byte_array_unref);
    d->parameters = g_steal_pointer(&sps);
    return true;
}

/*
 * Collect pictures from ring offset @at into the group of pictures.  Stops
 * at the next IDR, at data that is not a NAL chain, or after the picture whose
 * slice header holds @anchor plus @ahead further ones.  Returns the index of
 * the anchor's picture, or -1.
 */
static int sa_avcd_collect(SaAvcDec *d, uint32_t at, uint32_t anchor,
                           unsigned ahead)
{
    int target = -1;
    uint32_t walked = 0;
    SaAvcNal nal;

    while (walked < d->es_size / 2 && sa_avcd_nal(d, at, &nal)) {
        unsigned type = nal.head[0] & 31;

        if (type == 5 || type == 1) {
            bool first = nal.head[1] & 0x80;    /* first_mb_in_slice = 0 */

            if (first && type == 5 && d->count) {
                if (target >= 0) {
                    break;
                }
                d->count = 0;
            }
            if (first) {
                if (d->count == SA_AVCD_GOP_MAX ||
                    (target >= 0 && d->count > target + ahead)) {
                    break;
                }
                d->pictures[d->count++] = (SaAvcPicture) {
                    .head = nal.start,
                };
            }
            if (d->count) {
                SaAvcPicture *picture = &d->pictures[d->count - 1];

                picture->next = nal.next;
                picture->size = (nal.next + d->es_size - picture->head) %
                                d->es_size;
                if (first &&
                    (anchor + d->es_size - nal.start) % d->es_size <= 16) {
                    target = d->count - 1;
                }
            }
        } else if (type < 6 || type > 12) {
            break;
        }
        walked += (nal.next + d->es_size - at) % d->es_size;
        at = nal.next;
    }
    return target;
}

/* Undo the emulation prevention in the first bytes of a NAL unit. */
static uint32_t sa_avcd_rbsp(const uint8_t *nal, uint32_t size, uint8_t *out,
                             uint32_t limit)
{
    uint32_t n = 0;

    for (uint32_t i = 0, zeros = 0; i < size && n < limit; i++) {
        if (zeros >= 2 && nal[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = nal[i] ? 0 : zeros + 1;
        out[n++] = nal[i];
    }
    return n;
}

/*
 * The same for a stream with start codes.  Groups of pictures are open: B
 * pictures after an I picture can refer to the group before it, and only the
 * first I picture of a recording is an IDR.  So the group here may hold
 * several groups of the stream, the access units are kept in d->es, and the
 * picture order count gives the display order.
 */
static int sa_avcd_collect_es(SaAvcDec *d, uint32_t at, uint32_t anchor,
                              unsigned ahead)
{
    uint32_t walked = 0, complete = d->es->len;
    int target = -1;
    bool sps = false;
    SaAvcNal nal;

    while (walked < d->es_size / 2 && sa_avcd_nal(d, at, &nal)) {
        unsigned type = nal.head[0] & 31;
        bool slice = type == 1 || type == 5;
        uint32_t start = d->es->len + 4, length;
        uint8_t head[0x400];

        if (!slice && (type < 6 || type > 12)) {
            break;
        }
        if (slice && (nal.head[1] & 0x80) &&
            (d->count == SA_AVCD_PICTURES ||
             (target >= 0 && d->count > target + ahead &&
              !(d->paired && (d->count & 1))))) {
            break;
        }
        sa_avcd_append_nal(d, nal.start, nal.size, d->es);
        length = sa_avcd_rbsp(d->es->data + start, nal.size, head,
                              sizeof(head));
        if (type == 7) {
            sps = sa_avc_parse_sps(&d->params, head, length);
        } else if (type == 8) {
            sa_avc_parse_pps(&d->params, head, length);
        } else if (slice) {
            SaAvcPicture *picture;

            if (nal.head[1] & 0x80) {       /* first_mb_in_slice = 0 */
                const SaAvcPicture *last =
                    d->count ? &d->pictures[d->count - 1] : NULL;
                int64_t base = last ? last->poc_base : 1LL << 32;
                uint32_t before = last ? last->poc_last : 0;
                uint32_t period = 1u << d->params.poc_bits;
                SaAvcSlice h;

                if (!sa_avc_parse_slice(&d->params, head, length, false, &h)) {
                    break;
                }
                if (h.idr) {
                    base = ((base >> 32) + 1) << 32;
                } else if (last && h.poc < before &&
                           before - h.poc >= period / 2) {
                    base += period;
                } else if (last && h.poc > before &&
                           h.poc - before > period / 2) {
                    base -= period;
                }
                picture = &d->pictures[d->count++];
                *picture = (SaAvcPicture) {
                    .head = nal.start,
                    .order = base + h.poc,
                    .poc_base = h.reference || !last ? base : last->poc_base,
                    .poc_last = h.reference || !last ? h.poc : before,
                    .random = sps && h.type == 2,
                    .idr = h.idr,
                };
                sps = false;
                if ((anchor + d->es_size - nal.start) % d->es_size <= 16) {
                    target = d->count - 1;
                }
            }
            if (!d->count) {
                break;
            }
            picture = &d->pictures[d->count - 1];
            picture->next = nal.next;
            picture->size = (nal.next + d->es_size - picture->head) %
                            d->es_size;
            picture->stream = complete = d->es->len;
        }
        walked += (nal.next + d->es_size - at) % d->es_size;
        at = nal.next;
    }
    g_byte_array_set_size(d->es, complete);
    return target;
}

/* Forget the pictures that no later picture can refer to. */
static void sa_avcd_slide_es(SaAvcDec *d)
{
    unsigned first = 0, random = 0;
    uint32_t bytes;

    for (unsigned i = 1; i < d->count; i++) {
        if (d->pictures[i].random) {
            first = random;
            random = i;
        }
    }
    if (!first) {
        return;
    }
    bytes = d->pictures[first - 1].stream;
    g_byte_array_remove_range(d->es, 0, bytes);
    d->count -= first;
    memmove(d->pictures, d->pictures + first,
            d->count * sizeof(d->pictures[0]));
    for (unsigned i = 0; i < d->count; i++) {
        d->pictures[i].stream -= bytes;
    }
}

static uint32_t sa_avcd_hash(const SaAvcDec *d, const SaAvcPicture *picture)
{
    g_autofree uint8_t *data = g_malloc(picture->size);

    sa_avcd_es_read(d, picture->head, data, picture->size);
    return crc32(0, data, picture->size);
}

/* Decode the collected pictures up to @count, all from one IDR. */
static bool sa_avcd_decode_group(SaAvcDec *d, unsigned count)
{
    static const char *const order[] = {
        "ffprobe", "-v", "error", "-f", "h264", "-select_streams", "v:0",
        "-show_entries", "frame=pkt_pos", "-of", "compact=p=0", "@in", NULL,
    };
    static const char *const decode[] = {
        "ffmpeg", "-nostdin", "-v", "error", "-xerror", "-apply_cropping",
        "0", "-threads", "2", "-f", "h264", "-i", "@in",
        "-fps_mode", "passthrough", "-pix_fmt", "yuv420p",
        "-f", "rawvideo", "@out", NULL,
    };
    g_autoptr(GByteArray) stream = g_byte_array_new();
    uint32_t positions[SA_AVCD_GOP_MAX];
    uint32_t frame_bytes = d->width * d->height * 3 / 2;
    unsigned frames = 0;
    gsize length = 0;

    for (unsigned i = 0; i < count; i++) {
        SaAvcPicture *picture = &d->pictures[i];
        uint32_t at = sa_avcd_es_add(d, picture->head,
                                     d->es_size - 4);
        SaAvcNal nal;

        positions[i] = stream->len;
        if (!i) {
            g_byte_array_append(stream, d->parameters->data,
                                d->parameters->len);
        }
        do {
            if (!sa_avcd_nal(d, at, &nal)) {
                return false;
            }
            sa_avcd_append_nal(d, nal.start, nal.size, stream);
            at = nal.next;
        } while (at != picture->next);
        picture->hash = sa_avcd_hash(d, picture);
        picture->frame = -1;
    }

    g_autofree char *text = sa_host_tool(order, stream, &length);
    if (!text) {
        return false;
    }
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (char **line = lines; *line; line++) {
        unsigned i = 0;

        if (!g_str_has_prefix(*line, "pkt_pos=")) {
            continue;
        }
        uint64_t position = g_ascii_strtoull(*line + 8, NULL, 10);
        while (i < count && positions[i] != position) {
            i++;
        }
        if (i == count || d->pictures[i].frame >= 0) {
            return false;
        }
        d->pictures[i].frame = frames++;
    }
    if (frames != count) {
        return false;
    }

    char *pixels = sa_host_tool(decode, stream, &length);
    if (length != (gsize)frames * frame_bytes) {
        g_free(pixels);
        return false;
    }
    g_clear_pointer(&d->pixels, g_bytes_unref);
    d->pixels = g_bytes_new_take(pixels, length);
    d->first_frame = 0;
    d->decoded = count;
    qemu_log_mask(LOG_UNIMP, "cxd90014-sa0: avc group decoded, %u pictures, "
                  "%u frames %ux%u\n", count, frames, d->width, d->height);
    return true;
}

/*
 * Decode the first @count pictures of d->es and keep the frames that @target
 * and the pictures after it need.
 */
static bool sa_avcd_decode_es(SaAvcDec *d, unsigned count, unsigned target)
{
    unsigned step = d->paired ? 2 : 1, frames = 0;
    uint32_t frame_bytes = d->width * d->height * 3 / 2;
    g_autoptr(GByteArray) stream = g_byte_array_new();
    /*
     * After a jump to an I picture that is not an IDR, the B pictures shown
     * before it cannot be decoded; they show the I picture [H].
     */
    int64_t lead = d->pictures[0].idr ? INT64_MIN : d->pictures[0].order;
    gsize length = 0;
    int first;

    for (unsigned i = 0; i < count; i++) {
        SaAvcPicture *picture = &d->pictures[i];
        uint32_t start = i ? picture[-1].stream : 0;

        picture->hash = sa_avcd_hash(d, picture);
        picture->frame = 0;
        if (i % step) {
            picture->frame = picture[-1].frame;
        } else if (picture->order >= lead) {
            for (unsigned k = 0; k < count; k += step) {
                picture->frame += d->pictures[k].order < picture->order &&
                                  d->pictures[k].order >= lead;
            }
            frames++;
        }
        if (d->pictures[i - i % step].order >= lead) {
            g_byte_array_append(stream, d->es->data + start,
                                picture->stream - start);
        }
    }
    first = d->pictures[target].frame;
    for (unsigned i = target; i < count; i++) {
        first = MIN(first, d->pictures[i].frame);
    }

    g_autofree char *trim = g_strdup_printf("trim=start_frame=%d", first);
    const char *const decode[] = {
        "ffmpeg", "-nostdin", "-v", "error", "-xerror", "-apply_cropping",
        "0", "-threads", "2", "-f", "h264", "-i", "@in", "-vf", trim,
        "-fps_mode", "passthrough", "-pix_fmt", "yuv420p",
        "-f", "rawvideo", "@out", NULL,
    };
    char *pixels = sa_host_tool(decode, stream, &length);

    if (!pixels || length != (gsize)(frames - first) * frame_bytes) {
        g_free(pixels);
        return false;
    }
    g_clear_pointer(&d->pixels, g_bytes_unref);
    d->pixels = g_bytes_new_take(pixels, length);
    d->first_frame = first;
    d->decoded = count;
    qemu_log_mask(LOG_UNIMP, "cxd90014-sa0: avc group decoded, %u pictures, "
                  "%u frames %ux%u\n", count, frames, d->width, d->height);
    return true;
}

/* sa_avcd_find for a stream with start codes */
static const SaAvcPicture *sa_avcd_find_es(SaAvcDec *d, uint32_t anchor)
{
    unsigned kept;
    int target = -1;

    if (!d->es) {
        d->es = g_byte_array_new();
    }
    /* Follow the chain from the last submitted picture. */
    d->count = d->submitted;
    d->decoded = 0;
    if (d->count) {
        sa_avcd_slide_es(d);
        g_byte_array_set_size(d->es, d->pictures[d->count - 1].stream);
        kept = d->submitted = d->count;
        target = sa_avcd_collect_es(d, d->pictures[kept - 1].next, anchor,
                                    SA_AVCD_LOOKAHEAD);
    }
    /* First picture, or a jump: an I picture with its SPS near the cursor. */
    for (unsigned back = 3; back < 20 && target < 0; back++) {
        uint32_t at = sa_avcd_es_add(d, anchor, d->es_size - back);
        SaAvcNal nal;

        if (sa_avcd_nal(d, at, &nal) && (nal.head[0] & 27) == 1 &&
            (nal.head[1] & 0x80) && sa_avcd_parameters(d, nal.start)) {
            d->submitted = d->count = 0;
            g_byte_array_set_size(d->es, 0);
            target = sa_avcd_collect_es(d, d->unit, anchor,
                                        SA_AVCD_LOOKAHEAD);
        }
    }
    /* The stream after the target may not be written yet. */
    unsigned least = d->paired ? (target | 1) + 1 : target + 1;

    if (d->paired) {
        d->count &= ~1u;
    }
    if (target < 0 || least > d->count ||
        (!sa_avcd_decode_es(d, d->count, target) &&
         !sa_avcd_decode_es(d, least, target))) {
        return NULL;                /* try again at the next pass */
    }
    d->submitted = target + 1;
    return &d->pictures[target];
}

/* Find the submitted picture in the decoded group; decode if necessary. */
static const SaAvcPicture *sa_avcd_find(SaAvcDec *d, uint32_t anchor)
{
    int target;

    for (unsigned i = d->submitted; i < d->decoded; i++) {
        SaAvcPicture *picture = &d->pictures[i];

        if ((anchor + d->es_size - picture->head) % d->es_size <= 16 &&
            picture->hash == sa_avcd_hash(d, picture)) {
            d->submitted = i + 1;
            return picture;
        }
    }

    unsigned kept = d->submitted;

    if (d->annexb || !kept) {
        const SaAvcPicture *picture;

        d->annexb = true;
        picture = sa_avcd_find_es(d, anchor);
        if (picture || kept) {
            return picture;
        }
        d->annexb = false;
    }
    /* Follow the chain from the last submitted picture. */
    g_autofree SaAvcPicture *saved = g_memdup2(d->pictures,
                                               sizeof(d->pictures));
    d->count = kept;
    d->decoded = d->submitted = 0;
    target = kept ? sa_avcd_collect(d, d->pictures[kept - 1].next, anchor,
                                    SA_AVCD_LOOKAHEAD) : -1;
    /* First picture, or a jump: it must be an IDR near the cursor. */
    for (unsigned back = 3; back < 20 && target < 0; back++) {
        uint32_t at = sa_avcd_es_add(d, anchor, d->es_size - back);
        SaAvcNal nal;

        if (sa_avcd_nal(d, at, &nal) && (nal.head[0] & 31) == 5 &&
            (nal.head[1] & 0x80) && sa_avcd_parameters(d, nal.start)) {
            d->count = 0;
            target = sa_avcd_collect(d, at, anchor, SA_AVCD_LOOKAHEAD);
        }
    }
    /* The stream after the target may not be written yet. */
    if (target < 0 || (!sa_avcd_decode_group(d, d->count) &&
                       !sa_avcd_decode_group(d, target + 1))) {
        memcpy(d->pictures, saved, sizeof(d->pictures));
        d->count = d->submitted = kept;     /* try again at the next pass */
        return NULL;
    }
    d->submitted = target + 1;
    return &d->pictures[target];
}

/*
 * Surfaces: separate even and odd fields, each half of the picture's
 * allocation, 4:2:0 with interleaved Cb/Cr, pitch = coded width.  A field
 * picture fills only its own half.
 */
static void sa_avcd_write_planes(const SaAvcQueued *q)
{
    const uint8_t *record = q->record;
    uint32_t field_luma = ldl_le_p(record + 0x0c);
    uint32_t frame = record[0x28] & ~1u;
    uint64_t luma = zj_pa(ldl_le_p(record + 4)) + frame * field_luma;
    uint64_t chroma = zj_pa(ldl_le_p(record + 8)) + frame * (field_luma / 2);
    const uint8_t *y = g_bytes_get_data(q->pixels, NULL);
    const uint8_t *cb = y + q->width * q->height;
    const uint8_t *cr = cb + q->width * q->height / 4;
    uint8_t line[SA_AVCD_MAX_WIDTH];

    for (unsigned row = 0; row < q->height; row++) {
        if (!(q->rows & (1 << (row & 1)))) {
            continue;
        }
        cpu_physical_memory_write(luma + (row & 1) * field_luma +
                                  (row / 2) * q->width,
                                  y + row * q->width, q->width);
    }
    for (unsigned row = 0; row < q->height / 2; row++) {
        if (!(q->rows & (1 << (row & 1)))) {
            continue;
        }
        for (unsigned x = 0; x < q->width / 2; x++) {
            line[2 * x] = cb[row * (q->width / 2) + x];
            line[2 * x + 1] = cr[row * (q->width / 2) + x];
        }
        cpu_physical_memory_write(chroma + (row & 1) * (field_luma / 2) +
                                  (row / 2) * q->width, line, q->width);
    }
}

static void sa_avcd_drop(SaAvcDec *d)
{
    while (d->queued) {
        g_clear_pointer(&d->queue[d->head].pixels, g_bytes_unref);
        d->head = (d->head + 1) % SA_AVCD_QUEUE;
        d->queued--;
    }
}

/* Take one record.  The companion core queues ten (DSP 0xAC56, 0xAD82). */
static void sa_avcd_ingest(SaAvcDec *d, uint32_t submit)
{
    uint32_t capacity = sa_avcd_word(submit + 0x54);
    uint32_t next, source, meta, control, subslots, field_luma;
    uint8_t es[0x34];
    SaAvcQueued *q = &d->queue[(d->head + d->queued) % SA_AVCD_QUEUE];

    if (d->queued == SA_AVCD_QUEUE || !capacity || capacity > 21) {
        return;
    }
    next = (sa_avcd_word(submit + 0x60) + 1) % capacity;
    if (next == sa_avcd_word(submit + 0x58)) {
        return;
    }
    source = sa_avcd_word(submit + 4 * next);
    if (!sa_avcd_bus_range(source, SA_AVCD_RECORD)) {
        return;
    }
    cpu_physical_memory_read(zj_pa(source), q->record, SA_AVCD_RECORD);
    meta = ldl_le_p(q->record + 0x50);
    control = ldl_le_p(q->record + 0x4c);
    subslots = (q->record[0x28] | 1) + 1;
    /*
     * The ARM sizes the surfaces for the clip: 0xFF000 per luma field for
     * 1440 x 1080 and 1920 x 1080, 0x25800 (640 x 240) for MP4 VGA.
     */
    field_luma = ldl_le_p(q->record + 0x0c);
    if (lduw_le_p(q->record) != 1 || q->record[0x2b] >= 16 ||
        !field_luma || field_luma > SA_AVCD_FIELD_LUMA || (field_luma & 31) ||
        !sa_avcd_bus_range(ldl_le_p(q->record + 4),
                           subslots * field_luma) ||
        !sa_avcd_bus_range(ldl_le_p(q->record + 8),
                           subslots * field_luma / 2) ||
        !sa_avcd_bus_range(control, 0x1c) ||
        !sa_avcd_bus_range(meta, sizeof(es))) {
        goto refused;
    }
    cpu_physical_memory_read(zj_pa(meta), es, sizeof(es));
    bool field = sa_avcd_word(control + 0x18) == 1;
    uint32_t width = ldl_le_p(es) * 16;
    uint32_t height = ldl_le_p(es + 4) * (field ? 32 : 16);
    uint32_t cursor = ldl_le_p(es + 0x28);
    uint32_t base = ldl_le_p(es + 0x2c), size = ldl_le_p(es + 0x30);

    if (!width || width > SA_AVCD_MAX_WIDTH || !height || (height & 31) ||
        height > SA_AVCD_MAX_HEIGHT || width * height / 2 > field_luma ||
        size < 0x1000 ||
        !sa_avcd_bus_range(base, size) || cursor < base ||
        cursor - base >= size) {
        goto refused;
    }
    if (base != d->es_base || size != d->es_size || width != d->width ||
        height != d->height || field != d->paired) {
        g_clear_pointer(&d->parameters, g_byte_array_unref);
        d->count = d->decoded = d->submitted = 0;
        d->es_base = base;
        d->es_size = size;
        d->width = width;
        d->height = height;
        d->paired = field;
    }
    const SaAvcPicture *picture =
        sa_avcd_find(d, (cursor - base + (es[0x1f] >> 3)) % size);
    if (!picture) {
        goto refused;
    }
    uint32_t bytes = width * height * 3 / 2;
    q->pixels = g_bytes_new_from_bytes(d->pixels,
                                       (gsize)(picture->frame - d->first_frame) *
                                       bytes, bytes);
    q->width = width;
    q->height = height;
    q->rows = !field ? 3 : q->record[0x28] & 1 ? 2 : 1;
    d->queued++;
    zj_wr32(zj_pa(submit) + 0x60, next);
    d->refused = 0;
    return;

refused:
    /* Leave the record in the ring: the stream may still be arriving. */
    if (d->refused != source) {
        d->refused = source;
        qemu_log_mask(LOG_UNIMP, "cxd90014-sa0: avc record %08x type %u "
                      "slot %u subslot %u field %x not decoded\n", source,
                      lduw_le_p(q->record), q->record[0x2b], q->record[0x28],
                      ldl_le_p(q->record + 0x0c));
    }
}

/*
 * Publish the oldest picture once its display slot is free.  The DSP waits
 * until fence[slot] equals the record's ticket (0x1976..0x197A).  The ARM
 * publishes the ticket it reserved before its parser counted the picture,
 * which is the record's ticket or the one before it.  A slot is reused only
 * after several pictures, so an older fence never matches.  [H]: the
 * real program tests equality only.
 */
static void sa_avcd_publish(SaAvcDec *d, uint32_t complete, uint32_t arena,
                            uint32_t fence)
{
    SaAvcQueued *q = &d->queue[d->head];
    uint32_t write = sa_avcd_word(complete + 0x58);
    uint32_t capacity = sa_avcd_word(complete + 0x54);
    uint32_t ticket, released, result;

    if (!d->queued || !capacity || capacity > 21 || write >= capacity ||
        write == sa_avcd_word(complete + 0x60)) {
        return;
    }
    ticket = ldl_le_p(q->record + 0x40);
    released = sa_avcd_word(fence + q->record[0x2b] * 4);
    if (released != ticket && released + 1 != ticket) {
        return;
    }
    sa_avcd_write_planes(q);
    g_clear_pointer(&q->pixels, g_bytes_unref);
    stw_le_p(q->record + 2, 0);
    d->slot = (d->slot + 1) % 8;
    result = arena + SA_AVCD_RECORD * d->slot;
    cpu_physical_memory_write(zj_pa(result), q->record, SA_AVCD_RECORD);
    zj_wr32(zj_pa(complete) + write * 4, result);
    zj_wr32(zj_pa(complete) + 0x58, (write + 1) % capacity);
    d->head = (d->head + 1) % SA_AVCD_QUEUE;
    d->queued--;
    qemu_log_mask(LOG_UNIMP, "cxd90014-sa0: avc picture %u ticket %u slot %u "
                  "fence %u, %u waiting\n", ++d->published, ticket,
                  q->record[0x2b], released, d->queued);
}

/*
 * One pass of the DSP's service loop (0x189C).  The stop request is the end
 * flag of the submission ring (ARM 438ad070).  The service routine 0x0A2C
 * answers with the end flag of every output ring, also while a picture waits
 * for its fence, and pictures that are not out yet are lost.  The ARM polls
 * for the answer (43a9e84c) and cannot close the decoder without it.
 */
static void sa_avcd_poll(void *opaque)
{
    CxdSaState *s = opaque;
    SaAvcDec *d = &s->avcdec;
    uint32_t submit, complete, arena, fence;

    /* A refused picture costs a host call at each try: slow down [H]. */
    timer_mod(d->timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) +
              (d->refused ? 25 : 1) * SA_AVCD_POLL_MS);
    submit = sa_avcd_word(d->table);
    complete = sa_avcd_word(d->table + 4);
    arena = sa_avcd_word(d->table + 8);
    fence = sa_avcd_word(d->table + 0x10);
    if (sa_avcd_word(d->table + 0x14) != 1 ||
        !sa_avcd_bus_range(submit, SA_AVCD_RING_HEADER) ||
        !sa_avcd_bus_range(complete, SA_AVCD_RING_HEADER) ||
        !sa_avcd_bus_range(arena, SA_AVCD_RECORD * 8) ||
        !sa_avcd_bus_range(fence, 16 * 4)) {
        return;
    }
    if (sa_avcd_word(submit + 0x5c) == 1) {
        if (sa_avcd_word(complete + 0x5c) != 1) {
            qemu_log_mask(LOG_UNIMP, "cxd90014-sa0: avc stop after %u "
                          "pictures, %u dropped\n", d->published, d->queued);
            sa_avcd_drop(d);
            zj_wr32(zj_pa(complete) + 0x5c, 1);
        }
        return;
    }
    sa_avcd_ingest(d, submit);
    sa_avcd_publish(d, complete, arena, fence);
}

static void sa_avcd_reset(CxdSaState *s)
{
    SaAvcDec *d = &s->avcdec;
    QEMUTimer *timer = d->timer;

    timer_del(timer);
    sa_avcd_drop(d);
    g_clear_pointer(&d->parameters, g_byte_array_unref);
    g_clear_pointer(&d->pixels, g_bytes_unref);
    g_clear_pointer(&d->es, g_byte_array_unref);
    memset(d, 0, sizeof(*d));
    d->timer = timer;
}

/* Core start: recognise the program by its image header. */
static void sa_avcd_start(CxdSaState *s)
{
    uint32_t program = R(0x150);

    if (!s->avc_decode || s->index != 0) {
        return;
    }
    sa_avcd_reset(s);
    if (!sa_avcd_bus_range(program, 8) ||
        !sa_avcd_bus_range(R(SA_MBOX_A), 0x18) ||
        sa_avcd_word(program) != 0xffe1ffc9 ||
        sa_avcd_word(program + 4) != 0x00ffffff) {
        return;
    }
    s->avcdec.table = R(SA_MBOX_A);
    timer_mod(s->avcdec.timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) +
              SA_AVCD_POLL_MS);
}
