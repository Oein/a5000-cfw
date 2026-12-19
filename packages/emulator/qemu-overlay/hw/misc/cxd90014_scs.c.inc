/*
 * CXD90014 start code search units at 0xF3490200 and 0xF3590200
 * (board: -M movie-play=on).
 *
 * The stock AVCHD player lets this unit find the start codes of the
 * elementary stream before it starts the video decoder.  MP4 streams carry
 * NAL lengths, which the firmware walks itself.  Without the unit the driver
 * counts no start code, reports result 4 and the decoder never starts.
 * Report: docs/RE/playback/0005.
 *
 * Two contexts per unit, at +0x000 and +0x100 (driver 4390E908, 4390E414,
 * accessors 43AC5022..43AC50D8, parser 4390E5AC):
 *   +0x00/+0x04  stream ring, first and last byte
 *   +0x08/+0x0C  range to search, first and last byte; may wrap
 *   +0x1C/+0x20  pattern and mask: 0x00010000, 0x00FFFFFF
 *   +0x24 bit 0  context enable
 *   +0x7C/+0x80  index ring, first and last byte
 *   +0x84/+0x88  index write and read address
 *   +0x90 bit 0  start
 *   +0x98 bit 0  stop, +0x9C bit 0 clear
 *   +0xA4        [1:0] and [2] busy, [16] error; the driver polls it
 * Index entry: 8 bytes, word 0 = address of the first pattern byte.  The
 * driver does not read word 1.
 *
 * Model: the search is done when the start bit is written, the busy bits
 * never show.  A pattern that begins in the range but ends behind it is not
 * reported.  [H: word 1 = 0, error bit 16 when the index ring is full.]
 */
#define TYPE_CXD_SCS "cxd90014-scs"
OBJECT_DECLARE_SIMPLE_TYPE(CxdScsState, CXD_SCS)

#define SCS_SIZE    0x200

struct CxdScsState {
    SysBusDevice parent_obj;
    MemoryRegion mr;
    uint32_t r[SCS_SIZE / 4];
};

static void scs_search(uint32_t *r)
{
    uint32_t ring = r[0x00 / 4], ring_end = r[0x04 / 4];
    uint32_t from = r[0x08 / 4], to = r[0x0c / 4];
    uint32_t pattern = r[0x1c / 4], mask = r[0x20 / 4];
    uint32_t index = r[0x7c / 4], index_end = r[0x80 / 4];
    uint32_t write = r[0x84 / 4], read = r[0x88 / 4];
    uint32_t size = ring_end - ring + 1, length, found = 0;
    uint32_t index_size = index_end - index + 1;

    r[0xa4 / 4] = 0;
    if (ring < 0x80000000 || ring_end >= 0xa0000000 || ring_end <= ring ||
        from < ring || from > ring_end || to < ring || to > ring_end ||
        index < 0x80000000 || index_end >= 0xa0000000 ||
        index_end <= index || (index_size & 7) || ((write - index) & 7) ||
        write < index || write > index_end) {
        qemu_log_mask(LOG_GUEST_ERROR, "cxd90014-scs: bad setup, stream "
                      "%08x..%08x range %08x..%08x index %08x..%08x\n", ring,
                      ring_end, from, to, index, index_end);
        return;
    }
    length = (to + size - from) % size + 1;

    g_autofree uint8_t *data = g_malloc0(length + 3);
    uint32_t first = MIN(length, ring_end - from + 1);

    cpu_physical_memory_read(from, data, first);
    cpu_physical_memory_read(ring, data + first, length - first);
    for (uint32_t at = 0; at + 3 <= length; at++) {
        uint32_t next;

        if ((ldl_le_p(data + at) ^ pattern) & mask) {
            continue;
        }
        next = index + (write - index + 8) % index_size;
        if (next == read) {
            r[0xa4 / 4] = 1 << 16;
            break;
        }
        sa_aac_write_word(write, ring + (from - ring + at) % size);
        sa_aac_write_word(write + 4, 0);
        write = next;
        found++;
        at += 2;
    }
    r[0x84 / 4] = write;
    qemu_log_mask(LOG_UNIMP, "cxd90014-scs: range %08x..%08x, %u start codes"
                  "\n", from, to, found);
}

static uint64_t scs_read(void *opaque, hwaddr offset, unsigned size)
{
    CxdScsState *s = opaque;

    return extract32(s->r[offset / 4], (offset & 3) * 8, size * 8);
}

static void scs_write(void *opaque, hwaddr offset, uint64_t value,
                      unsigned size)
{
    CxdScsState *s = opaque;
    uint32_t *r = &s->r[(offset & 0x100) / 4];

    s->r[offset / 4] = deposit32(s->r[offset / 4], (offset & 3) * 8, size * 8,
                                 value);
    switch (offset & 0xfc) {
    case 0x90:
        if (value & 1) {
            r[0x90 / 4] &= ~1u;
            scs_search(r);
        }
        break;
    case 0x94:
    case 0x98:
    case 0x9c:
        r[(offset & 0xfc) / 4] &= ~1u;
        break;
    }
}

static const MemoryRegionOps scs_ops = {
    .read = scs_read, .write = scs_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

static void scs_reset(DeviceState *dev)
{
    CxdScsState *s = CXD_SCS(dev);

    memset(s->r, 0, sizeof(s->r));
}

static void scs_init(Object *obj)
{
    CxdScsState *s = CXD_SCS(obj);

    memory_region_init_io(&s->mr, obj, &scs_ops, s, TYPE_CXD_SCS, SCS_SIZE);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->mr);
}

static void scs_class_init(ObjectClass *oc, const void *data)
{
    device_class_set_legacy_reset(DEVICE_CLASS(oc), scs_reset);
}
