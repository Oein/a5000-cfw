/*
 * H.264 headers (ITU-T H.264 section 7.3), as far as the recorder and the
 * player models need them.
 */
typedef struct SaBits {
    const uint8_t *data;
    uint32_t bits, at;
} SaBits;

typedef struct SaAvcSlice {
    unsigned type;                  /* 0 P, 1 B, 2 I */
    bool idr, reference, field, bottom;
    uint32_t poc;                   /* least significant bits */
    unsigned cabac_init;
    int qp;
} SaAvcSlice;

static uint32_t sa_bits(SaBits *b, unsigned n)
{
    uint32_t v = 0;

    while (n--) {
        v <<= 1;
        if (b->at < b->bits) {
            v |= b->data[b->at / 8] >> (7 - b->at % 8) & 1;
        }
        b->at++;
    }
    return v;
}

static uint32_t sa_bits_ue(SaBits *b)
{
    unsigned zeros = 0;

    while (zeros < 31 && b->at < b->bits && !sa_bits(b, 1)) {
        zeros++;
    }
    return (1u << zeros) - 1 + sa_bits(b, zeros);
}

static int32_t sa_bits_se(SaBits *b)
{
    uint32_t v = sa_bits_ue(b);

    return v & 1 ? (int32_t)(v / 2 + 1) : -(int32_t)(v / 2);
}

/* @nal without emulation prevention bytes, from its header byte on. */
static bool sa_avc_parse_sps(SaAvcParams *p, const uint8_t *nal, uint32_t size)
{
    SaBits b = { nal + 1, (size - 1) * 8 };
    unsigned profile = sa_bits(&b, 8);

    sa_bits(&b, 16);
    sa_bits_ue(&b);
    if (profile == 100) {
        if (sa_bits_ue(&b) != 1 || sa_bits_ue(&b) || sa_bits_ue(&b)) {
            return false;
        }
        sa_bits(&b, 1);
        for (unsigned i = 0, lists = sa_bits(&b, 1) ? 8 : 0; i < lists; i++) {
            int last = 8, next = sa_bits(&b, 1) ? 8 : 0;

            for (unsigned k = 0; next && k < (i < 6 ? 16 : 64); k++) {
                next = (last + sa_bits_se(&b)) & 255;
                last = next ? next : last;
            }
        }
    } else if (profile != 66 && profile != 77) {
        return false;
    }
    p->frame_num_bits = sa_bits_ue(&b) + 4;
    if (sa_bits_ue(&b)) {
        return false;               /* only picture order count type 0 */
    }
    p->poc_bits = sa_bits_ue(&b) + 4;
    sa_bits_ue(&b);
    sa_bits(&b, 1);
    sa_bits_ue(&b);
    sa_bits_ue(&b);
    p->fields = !sa_bits(&b, 1);
    p->sps = b.at <= b.bits && p->frame_num_bits <= 16 && p->poc_bits <= 16;
    return p->sps;
}

static bool sa_avc_parse_pps(SaAvcParams *p, const uint8_t *nal, uint32_t size)
{
    SaBits b = { nal + 1, (size - 1) * 8 };

    sa_bits_ue(&b);
    sa_bits_ue(&b);
    p->cabac = sa_bits(&b, 1);
    p->bottom_poc = sa_bits(&b, 1);
    if (sa_bits_ue(&b)) {
        return false;
    }
    sa_bits_ue(&b);
    sa_bits_ue(&b);
    p->weighted = sa_bits(&b, 1);
    p->weighted |= sa_bits(&b, 2) == 1;
    p->qp = 26 + sa_bits_se(&b);
    p->pps = b.at <= b.bits;
    return p->pps;
}

/*
 * The slice header up to the quantizer.  Without @full it stops after the
 * picture order count.
 */
static bool sa_avc_parse_slice(const SaAvcParams *p, const uint8_t *nal,
                               uint32_t size, bool full, SaAvcSlice *slice)
{
    SaBits b = { nal + 1, (size - 1) * 8 };

    if (!p->sps || !p->pps || size < 4) {
        return false;
    }
    *slice = (SaAvcSlice) {
        .idr = (nal[0] & 31) == 5,
        .reference = nal[0] & 0x60,
    };
    sa_bits_ue(&b);
    slice->type = sa_bits_ue(&b) % 5;
    sa_bits_ue(&b);
    sa_bits(&b, p->frame_num_bits);
    slice->field = p->fields && sa_bits(&b, 1);
    slice->bottom = slice->field && sa_bits(&b, 1);
    if (slice->idr) {
        sa_bits_ue(&b);
    }
    slice->poc = sa_bits(&b, p->poc_bits);
    if (slice->type > 2) {
        return false;
    }
    if (!full) {
        return b.at <= b.bits;
    }
    if (p->bottom_poc && !slice->field) {
        sa_bits_se(&b);
    }
    if (slice->type == 1) {
        sa_bits(&b, 1);
    }
    if (slice->type < 2) {
        if (p->weighted) {
            return false;
        }
        if (sa_bits(&b, 1)) {
            for (unsigned list = 0; list <= slice->type; list++) {
                sa_bits_ue(&b);
            }
        }
        for (unsigned list = 0; list <= slice->type; list++) {
            if (sa_bits(&b, 1)) {
                while (b.at < b.bits && sa_bits_ue(&b) != 3) {
                    sa_bits_ue(&b);
                }
            }
        }
    }
    if (slice->idr) {
        sa_bits(&b, 2);
    } else if (slice->reference && sa_bits(&b, 1)) {
        uint32_t operation;

        while (b.at < b.bits && (operation = sa_bits_ue(&b))) {
            if (operation != 5) {
                sa_bits_ue(&b);
            }
            if (operation == 3) {
                sa_bits_ue(&b);
            }
        }
    }
    if (p->cabac && slice->type < 2) {
        slice->cabac_init = sa_bits_ue(&b);
    }
    slice->qp = p->qp + sa_bits_se(&b);
    return b.at <= b.bits && slice->cabac_init <= 2 && slice->qp >= 0 &&
           slice->qp <= 51;
}
