/* a5kstore — locate / prove / wire the emuNAND store file on the camera's exFAT SD card.
 * docs/RE/boot/0017. Static ARM binary, runs from tmpfs on the camera (also builds on a host).
 *
 * The emuNAND module (a5k_emunand.ko) does raw block I/O to a fixed extent of the card. That
 * extent is an ordinary, preallocated, CONTIGUOUS file created through the camera's own
 * filesystem (so the card stays a normal camera card). This tool never writes a raw sector:
 *
 *   a5kstore find  <part-dev> <path>        exFAT walk (READ-ONLY): first LBA within the
 *                                           partition, length, contiguity (NoFatChain)
 *   a5kstore dump  <dev> <lba> <nbytes>     raw read to stdout (pipe to md5sum to prove that
 *                                           the LBA really is the file)
 *   a5kstore dump-direct <dev> <lba> <nbytes>  read-only, O_DIRECT required
 *   a5kstore hdr   <file> <abs-lba>         write the A5KEMUNAND01 header into the FILE's
 *                                           first sector, through the filesystem
 *   a5kstore patch <ko> <abs-lba>           set the A5KCFG01 config word in a .ko copy
 *
 * abs-lba = partition start LBA (cat /sys/block/mmca10/mmca10p1/start) + the LBA `find` prints.
 *
 * Launcher commands (emunand/launcher/LAUNCH.SH; READ-ONLY on the raw device, O_DIRECT so that a
 * stale block-device page cache can never be trusted -- the camera writes the card outside it):
 *
 *   a5kstore resolve <disk-dev> <path>      whole-disk node (MBR or superfloppy), exFAT or FAT32:
 *                                           prints "fs= part_lba= lba= bytes= sectors=
 *                                           contiguous= extents=" (lba ABSOLUTE on the disk);
 *                                           exit 0 found+contiguous, 2 fragmented, 1 error
 *   a5kstore vhdr <dev> <abs-lba> emu <file-sectors>       verify the A5KEMUNAND01 header
 *   a5kstore vhdr <dev> <abs-lba> lovl <start> <nsect>     verify the A5KLOVL01 header
 *                                           exit 0 valid, 3 no magic (absent), 1 mismatch/error
 *   a5kstore usb-backup <disk> <nonce> <store-lba> <store-sectors> <image-lba> <image-sectors>
 *                                           read the USB Connection byte from a verified FAT32 or exFAT card
 *   a5kstore vimg <dev> <abs-lba> <src> <nsect>            raw sectors == first nsect of src?
 *                                           exit 0 identical, 1 different/error
 *   a5kstore fput <file> <file-offset> <src> <nbytes>      copy nbytes of src INTO an existing
 *                                           file (no create, no truncate, must fit), fsync
 */
#define _GNU_SOURCE
#include <sys/file.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdarg.h>
#include <time.h>
#include <sys/stat.h>

#define NEED_SECT (8u + 131072u * 9u)
static int fd; static uint32_t bps, spc_bytes, fat_off, heap_off, nclus;
/* Used only by the launcher commands (resolve/vhdr/vimg): pbase = byte offset of the partition
 * inside a whole-disk device, direct = the device was opened O_DIRECT (reads must be aligned).
 * Both stay 0 for the original commands, whose behaviour is unchanged. */
static uint64_t pbase; static int direct;
static int rd_direct(uint64_t off, void *buf, size_t n);

/* Optional 64 KiB read window for the many small FAT / bitmap reads of an extent check. */
static int rcache_on; static uint64_t rc_base = (uint64_t)-1; static uint8_t rc_buf[65536];
static void (*rd_tick)(void);          /* called before each read of the card (watch: keeps "probe" alive) */
static int rd(uint64_t off, void *buf, size_t n)
{
    if (rd_tick) rd_tick();
    if (direct && rcache_on && n <= 4096) {
        uint64_t a = off + pbase, w = a & ~65535ull;
        if (a + n <= w + 65536) {
            if (rc_base != w) { if (rd_direct(w, rc_buf, 65536)) { rc_base = (uint64_t)-1; return rd_direct(a, buf, n); } rc_base = w; }
            memcpy(buf, rc_buf + (a - w), n);
            return 0;
        }
    }
    if (direct) return rd_direct(off + pbase, buf, n);
    off += pbase;
    return (lseek64(fd, (off64_t)off, SEEK_SET) == (off64_t)-1 || read(fd, buf, n) != (ssize_t)n) ? -1 : 0;
}
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }
static uint64_t clus_off(uint32_t c) { return (uint64_t)heap_off * bps + (uint64_t)(c - 2) * spc_bytes; }
static uint32_t fat_next(uint32_t c)
{ uint8_t b[4]; return rd((uint64_t)fat_off * bps + (uint64_t)c * 4, b, 4) ? 0xffffffffu : le32(b); }

struct ent { uint32_t clus; uint64_t len; int nochain, isdir, found; };

/* search one directory (first cluster c, contiguous if nochain, dirlen bytes or 0 for root) */
static struct ent lookup(uint32_t c, int nochain, uint64_t dirlen, const char *name)
{
    struct ent r; uint8_t *buf = malloc(spc_bytes); uint64_t done = 0;
    char cur[256]; int want = 0, got = 0, nl = 0; struct ent pend;
    memset(&r, 0, sizeof r); memset(&pend, 0, sizeof pend);
    while (c >= 2 && c < nclus + 2 && buf) {
        uint32_t i;
        if (rd(clus_off(c), buf, spc_bytes)) break;
        for (i = 0; i < spc_bytes; i += 32) {
            uint8_t *e = buf + i, t = e[0];
            if (t == 0) goto out;                        /* end of directory */
            if (t == 0x85) { want = e[1]; got = 0; nl = 0; pend.isdir = (e[4] & 0x10) != 0; }
            else if (t == 0xC0 && want) {
                pend.nochain = (e[1] & 2) != 0; nl = e[3];
                pend.clus = le32(e + 20); pend.len = le64(e + 24); got = 0;
            } else if (t == 0xC1 && want) {
                int k; for (k = 0; k < 15 && got < nl && got < 255; k++) cur[got++] = (char)e[2 + 2 * k];
                if (got == nl) {
                    cur[got] = 0;
                    if (!strcasecmp(cur, name)) { r = pend; r.found = 1; goto out; }
                    want = 0;
                }
            } else want = 0;
        }
        done += spc_bytes;
        if (dirlen && done >= dirlen) break;
        c = nochain ? c + 1 : fat_next(c);
    }
out:
    free(buf); return r;
}

static int cmd_find(const char *dev, const char *path)
{
    uint8_t b[512]; char p[512], *tok; struct ent e; uint32_t root;
    if ((fd = open(dev, O_RDONLY)) < 0) { perror(dev); return 1; }
    if (rd(0, b, 512) || memcmp(b + 3, "EXFAT   ", 8)) { fprintf(stderr, "not exFAT\n"); return 1; }
    fat_off = le32(b + 80); heap_off = le32(b + 88); nclus = le32(b + 92); root = le32(b + 96);
    bps = 1u << b[108]; spc_bytes = bps << b[109];
    if (bps != 512) { fprintf(stderr, "sector size %u unsupported\n", bps); return 1; }
    e.clus = root; e.nochain = 0; e.len = 0; e.isdir = 1; e.found = 1;
    strncpy(p, path, sizeof p - 1); p[sizeof p - 1] = 0;
    for (tok = strtok(p, "/"); tok; tok = strtok(0, "/")) {
        if (!e.isdir) { fprintf(stderr, "not a directory before %s\n", tok); return 1; }
        e = lookup(e.clus, e.nochain, e.len, tok);
        if (!e.found) { fprintf(stderr, "%s: not found\n", tok); return 1; }
    }
    {
        /* Walk the file's extents. The store may start at ANY extent of the file: the first run that is
         * long enough is reported as store_*; the bytes of the file before it are simply unused. */
        uint32_t ncl = (uint32_t)((e.len + spc_bytes - 1) / spc_bytes), i, c = e.clus, start = e.clus, sidx = 0;
        uint32_t need_cl = (uint32_t)(((uint64_t)NEED_SECT * 512 + spc_bytes - 1) / spc_bytes), runs = 0;
        uint32_t best_start = 0, best_idx = 0, best_len = 0; int contig = 1, broken = 0;
        for (i = 1; i <= ncl && !broken; i++) {
            uint32_t n = (i == ncl) ? 0 : e.nochain ? c + 1 : fat_next(c);
            if (i == ncl || n != c + 1) {
                uint32_t len = c - start + 1;
                if (i != ncl) contig = 0;
                if (!contig && runs++ < 32) fprintf(stderr, "run: cluster %u..%u (%u clusters) at file offset %llu\n",
                                                    start, c, len, (unsigned long long)sidx * spc_bytes);
                if (!best_len && len >= need_cl) { best_start = start; best_idx = sidx; best_len = len; }
                if (i != ncl && (n < 2 || n >= nclus + 2)) { fprintf(stderr, "bad FAT link %u\n", n); broken = 1; }
                start = n; sidx = i;
            }
            c = n;
        }
        printf("lba_in_partition=%llu bytes=%llu sectors=%llu cluster=%u cluster_bytes=%u contiguous=%d need_sectors=%u ok=%d\n",
               (unsigned long long)(clus_off(e.clus) / 512), (unsigned long long)e.len,
               (unsigned long long)(e.len / 512), e.clus, spc_bytes, contig, NEED_SECT, best_len && !broken);
        if (best_len && !broken)
            printf("store_lba_in_partition=%llu store_file_offset=%llu store_run_sectors=%llu\n",
                   (unsigned long long)(clus_off(best_start) / 512), (unsigned long long)best_idx * spc_bytes,
                   (unsigned long long)best_len * (spc_bytes / 512));
        return best_len && !broken ? 0 : 2;
    }
}
/* free-space map (READ-ONLY): total free clusters and the free runs long enough for the store */
static int cmd_free(const char *dev)
{
    uint8_t b[512], *buf; uint32_t root, c, i, bc = 0, k = 0, run = 0, rstart = 0, freec = 0, shown = 0, longest = 0;
    uint32_t need_cl; uint64_t blen = 0, done = 0;
    if ((fd = open(dev, O_RDONLY)) < 0) { perror(dev); return 1; }
    if (rd(0, b, 512) || memcmp(b + 3, "EXFAT   ", 8)) { fprintf(stderr, "not exFAT\n"); return 1; }
    fat_off = le32(b + 80); heap_off = le32(b + 88); nclus = le32(b + 92); root = le32(b + 96);
    bps = 1u << b[108]; spc_bytes = bps << b[109];
    need_cl = (uint32_t)(((uint64_t)NEED_SECT * 512 + spc_bytes - 1) / spc_bytes);
    if (!(buf = malloc(spc_bytes))) return 1;
    for (c = root; c >= 2 && c < nclus + 2 && !bc; c = fat_next(c)) {
        if (rd(clus_off(c), buf, spc_bytes)) return 1;
        for (i = 0; i < spc_bytes; i += 32) {
            if (buf[i] == 0) break;
            if (buf[i] == 0x81) { bc = le32(buf + i + 20); blen = le64(buf + i + 24); break; }
        }
    }
    if (!bc) { fprintf(stderr, "no allocation bitmap\n"); return 1; }
    for (c = bc; done < blen && c >= 2 && c < nclus + 2; c = fat_next(c)) {
        if (rd(clus_off(c), buf, spc_bytes)) return 1;
        for (i = 0; i < spc_bytes && done < blen; i++, done++) {
            int bit;
            for (bit = 0; bit < 8 && k < nclus; bit++, k++) {
                if (!(buf[i] >> bit & 1)) { if (!run) rstart = k + 2; run++; freec++; }
                else {
                    if (run > longest) longest = run;
                    if (run >= need_cl && shown++ < 8) printf("free_run: cluster %u..%u (%u clusters)\n", rstart, rstart + run - 1, run);
                    run = 0;
                }
            }
        }
    }
    if (run > longest) longest = run;
    if (run >= need_cl) printf("free_run: cluster %u..%u (%u clusters)\n", rstart, rstart + run - 1, run);
    printf("clusters=%u free=%u longest_free_run=%u need_clusters=%u cluster_bytes=%u\n", nclus, freec, longest, need_cl, spc_bytes);
    return 0;
}
static int cmd_dump(const char *dev, uint64_t lba, uint64_t n, int uncached)
{
    static uint8_t b[65536];
    if ((fd = open(dev, O_RDONLY | (uncached ? O_DIRECT : 0))) < 0) { perror(dev); return 1; }
    direct = uncached;
    while (n) { size_t k = n > sizeof b ? sizeof b : (size_t)n;
        if (rd(lba * 512, b, k)) { perror("read"); return 1; }
        if (write(1, b, k) != (ssize_t)k) return 1; lba += k / 512; n -= k; }
    return 0;
}
static int cmd_dump_direct(const char *dev, const char *sector, const char *length)
{
    char *end;
    uint64_t lba, n;
    errno = 0;
    if (*sector < '0' || *sector > '9') return 64;
    lba = strtoull(sector, &end, 0);
    if (errno || *end || lba > (INT64_MAX / 512)) return 64;
    if (*length < '0' || *length > '9') return 64;
    n = strtoull(length, &end, 0);
    if (errno || *end || !n || n > INT64_MAX - 511 - lba * 512) return 64;
    return cmd_dump(dev, lba, n, 1);
}
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static int cmd_hdr(const char *file, uint32_t lba, uint64_t off, uint32_t run_sect)
{
    uint8_t h[512]; off64_t sz;
    if ((fd = open(file, O_RDWR)) < 0) { perror(file); return 1; }   /* existing file only: no O_CREAT */
    sz = lseek64(fd, 0, SEEK_END);
    if (!run_sect) run_sect = (uint32_t)((sz - (off64_t)off) / 512);
    if (off % 512 || (off64_t)off >= sz || run_sect < NEED_SECT || (off64_t)(off + (uint64_t)run_sect * 512) > sz) {
        fprintf(stderr, "extent does not fit the file (file %lld B, offset %llu, run %u sectors, need %u)\n",
                (long long)sz, (unsigned long long)off, run_sect, NEED_SECT); return 1; }
    memset(h, 0, sizeof h); memcpy(h, "A5KEMUNAND01", 12); put32(h + 12, lba); put32(h + 16, run_sect);
    if (lseek64(fd, (off64_t)off, SEEK_SET) != (off64_t)off || write(fd, h, 512) != 512 || fsync(fd)) { perror("write"); return 1; }
    printf("header written: lba=%u sectors=%u file_offset=%llu\n", lba, run_sect, (unsigned long long)off);
    return 0;
}
static int cmd_patch(const char *ko, uint32_t lba, int nl, uint32_t ll, uint32_t ls, uint32_t ln)
{
    static uint8_t b[1 << 20]; ssize_t n, i; int hits = 0, at = -1;
    if ((fd = open(ko, O_RDWR)) < 0) { perror(ko); return 1; }
    n = read(fd, b, sizeof b);
    for (i = 0; i + 28 <= n; i++) if (!memcmp(b + i, "A5KCFG01", 8)) { hits++; at = (int)i; }
    if (hits != 1) { fprintf(stderr, "config marker found %d times (need exactly 1)\n", hits); return 1; }
    put32(b + at + 8, lba);
    if (nl) { put32(b + at + 16, ll); put32(b + at + 20, ls); put32(b + at + 24, ln); }   /* logical overlay */
    if (lseek(fd, at + 8, SEEK_SET) < 0 || write(fd, b + at + 8, 20) != 20) { perror("write"); return 1; }
    printf("patched %s: base_lba=%u lovl_lba=%u start=%u nsect=%u\n", ko, lba, le32(b + at + 16), le32(b + at + 20), le32(b + at + 24));
    return 0;
}
/* header of a logical-overlay partition image: data follows 8 sectors after it */
static int cmd_lovl(const char *file, uint32_t lba, uint64_t off, uint32_t start, uint32_t nsect)
{
    uint8_t h[512]; off64_t sz;
    if ((fd = open(file, O_RDWR)) < 0) { perror(file); return 1; }
    sz = lseek64(fd, 0, SEEK_END);
    if (off % 512 || (off64_t)(off + ((uint64_t)nsect + 8) * 512) > sz) { fprintf(stderr, "image does not fit the file\n"); return 1; }
    memset(h, 0, sizeof h); memcpy(h, "A5KLOVL01", 9); put32(h + 12, lba); put32(h + 16, start); put32(h + 20, nsect);
    if (lseek64(fd, (off64_t)off, SEEK_SET) != (off64_t)off || write(fd, h, 512) != 512 || fsync(fd)) { perror("write"); return 1; }
    printf("lovl header written: lba=%u start=%u nsect=%u file_offset=%llu\n", lba, start, nsect, (unsigned long long)off);
    return 0;
}
/* ===================== launcher commands (see the header comment) ===================== */
static int rd_direct(uint64_t off, void *buf, size_t n)
{
    static uint8_t *bb; static size_t bbn;
    uint64_t a = off & ~511ull; size_t need = (size_t)(((off + n + 511) & ~511ull) - a);
    if (need > bbn) {
        free(bb); bb = 0; bbn = 0;
        if (posix_memalign((void **)&bb, 4096, need)) return -1;
        bbn = need;
    }
    if (lseek64(fd, (off64_t)a, SEEK_SET) == (off64_t)-1 || read(fd, bb, need) != (ssize_t)need) return -1;
    memcpy(buf, bb + (off - a), n);
    return 0;
}
/* open a raw device for uncached reads; falls back to buffered (e.g. a host image on tmpfs) */
static int open_raw(const char *dev)
{
    direct = 0; pbase = 0;
    if ((fd = open(dev, O_RDONLY | O_DIRECT)) >= 0) { uint8_t t[512]; direct = 1; if (!rd(0, t, 512)) return 0; close(fd); direct = 0; }
    if ((fd = open(dev, O_RDONLY)) < 0) { perror(dev); return -1; }
    fprintf(stderr, "note: %s read without O_DIRECT\n", dev);
    return 0;
}

struct ent32 { uint32_t clus; uint64_t len; int isdir, found; };
static uint32_t fat32_next(uint32_t c) { return fat_next(c) & 0x0fffffffu; }
static int fat32_link(uint32_t table, uint32_t cluster, uint32_t *next)
{
    uint8_t raw[4];
    if (rd((uint64_t)table * bps + (uint64_t)cluster * 4, raw, sizeof raw)) return 0;
    *next = le32(raw) & 0x0fffffffu;
    return 1;
}

/* FAT32 directory search: long (VFAT) name or 8.3 short name, case-insensitive */
static struct ent32 lookup32(uint32_t c, const char *name, uint32_t mirror)
{
    struct ent32 r; uint8_t *buf = malloc(spc_bytes); char lfn[261], sfn[13]; int lfn_ok = 0, guard = 0;
    uint8_t lfn_sum = 0;
    memset(&r, 0, sizeof r); memset(lfn, 0, sizeof lfn);
    while (buf && c >= 2 && c < nclus + 2 && guard++ < 65536) {
        uint32_t i, next = 0, copy;
        if (mirror && (!fat32_link(fat_off, c, &next) ||
                       !fat32_link(fat_off + mirror, c, &copy) || next != copy ||
                       (next < 0x0ffffff8u && (next < 2 || next >= nclus + 2))))
            break;
        if (rd(clus_off(c), buf, spc_bytes)) break;
        for (i = 0; i < spc_bytes; i += 32) {
            uint8_t *e = buf + i; int k, n = 0;
            if (e[0] == 0) goto out;
            if (e[0] == 0xE5) { lfn_ok = 0; continue; }
            if ((e[11] & 0x3f) == 0x0f) {                       /* VFAT long-name slot */
                static const int off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
                int seq = e[0] & 0x1f;
                if (e[0] & 0x40) { memset(lfn, 0, sizeof lfn); lfn_ok = 1; lfn_sum = e[13]; }
                if (seq < 1 || seq > 20 || e[13] != lfn_sum) { lfn_ok = 0; continue; }
                for (k = 0; k < 13; k++) {
                    uint16_t ch = e[off[k]] | e[off[k] + 1] << 8;
                    if (ch == 0 || ch == 0xffff) break;
                    lfn[(seq - 1) * 13 + k] = ch < 128 ? (char)ch : '?';
                }
                continue;
            }
            if (e[11] & 0x08) { lfn_ok = 0; continue; }          /* volume label */
            for (k = 0; k < 8 && e[k] != ' '; k++) sfn[n++] = (char)(k == 0 && e[0] == 0x05 ? 0xE5 : e[k]);
            if (e[8] != ' ') { sfn[n++] = '.'; for (k = 8; k < 11 && e[k] != ' '; k++) sfn[n++] = (char)e[k]; }
            sfn[n] = 0;
            if (lfn_ok) {                                         /* long name belongs to this entry? */
                uint8_t s = 0; for (k = 0; k < 11; k++) s = (uint8_t)(((s & 1) << 7) + (s >> 1) + e[k]);
                if (s != lfn_sum) lfn_ok = 0;
            }
            if ((lfn_ok && !strcasecmp(lfn, name)) || !strcasecmp(sfn, name)) {
                if (mirror && (r.found || strcasecmp(sfn, name))) { r.found = 0; goto out; }
                r.clus = le16(e + 20) << 16 | le16(e + 26);
                r.len = le32(e + 28); r.isdir = (e[11] & 0x10) != 0; r.found = 1;
                if (!mirror) goto out;
            }
            lfn_ok = 0;
        }
        if (mirror && next >= 0x0ffffff8u) goto out;
        c = mirror ? next : fat32_next(c);
    }
    if (mirror) r.found = 0;
out:
    free(buf); return r;
}

/* resolve one file on the whole-disk node: 0 = found (r filled), 1 = error (message in err).
 * For an exFAT file without a FAT chain it also reads whether the allocation bitmap marks every
 * cluster of the file used (bitmap_ok 1 / 0; -1 = not applicable). Only `watch` uses that, as a
 * change from its first reading (not verified on a camera-formatted exFAT card yet). */
struct res { int fat32; uint64_t lba, len, sectors; uint32_t extents, c0, ncl, volid; int bitmap_ok; };
/* A null device reuses a direct-open descriptor for the USB Backup reader. */
static int resolve_core(const char *dev, const char *path, struct res *out, char *err, size_t errn)
{
    uint8_t b[512]; char p[512], *tok, *save = 0; int fat32 = 0;
    uint32_t c0, root, ncl, i, c, extents = 0, fat_size = 0, part_sectors = 0;
    uint64_t len; int nochain = 0;
    memset(out, 0, sizeof *out); out->bitmap_ok = -1;
    if (dev && open_raw(dev)) { snprintf(err, errn, "cannot open %s", dev); return 1; }
    pbase = 0;
    rc_base = (uint64_t)-1;
    if (rd(0, b, 512)) { snprintf(err, errn, "read error"); return 1; }
    if (memcmp(b + 3, "EXFAT   ", 8) && memcmp(b + 82, "FAT32   ", 8)) {        /* not a VBR: MBR */
        uint32_t s = le32(b + 446 + 8);
        if (b[510] != 0x55 || b[511] != 0xAA || !b[446 + 4] || !s) { snprintf(err, errn, "no MBR partition 1"); return 1; }
        pbase = (uint64_t)s * 512;
        part_sectors = le32(b + 446 + 12);
        if (rd(0, b, 512)) { snprintf(err, errn, "read error"); return 1; }
    }
    if (!memcmp(b + 3, "EXFAT   ", 8)) {
        if (!dev) { snprintf(err, errn, "USB Backup reader requires FAT32"); return 1; }
        fat_off = le32(b + 80); heap_off = le32(b + 88); nclus = le32(b + 92); c0 = le32(b + 96);
        bps = 1u << b[108]; spc_bytes = bps << b[109];
        out->volid = le32(b + 100);                  /* VolumeSerialNumber */
    } else if (!memcmp(b + 82, "FAT32   ", 8) && b[510] == 0x55 && b[511] == 0xAA) {
        uint32_t rsc = b[14] | b[15] << 8, nf = b[16], sf = le32(b + 36), tot = le32(b + 32);
        if (!dev && (nf != 2 || !rsc || !sf || (uint64_t)rsc + 2ull * sf >= tot ||
                     (pbase && (!part_sectors || tot > part_sectors)) ||
                     !b[13] || b[13] > 128 || (b[13] & (b[13] - 1)) || (b[40] & 0x80))) {
            snprintf(err, errn, "invalid FAT32 geometry or disabled mirroring"); return 1;
        }
        out->volid = le32(b + 67);                   /* BS_VolID */
        fat32 = 1; bps = b[11] | b[12] << 8; spc_bytes = bps * b[13];
        fat_off = rsc; heap_off = rsc + nf * sf; c0 = le32(b + 44);
        nclus = b[13] ? (tot - heap_off) / b[13] : 0;
        if (!dev && ((uint64_t)nclus + 2 > (uint64_t)sf * 128 || nclus > 0x0ffffff5u)) {
            snprintf(err, errn, "FAT32 cluster table too small"); return 1;
        }
        fat_size = sf;
    } else { snprintf(err, errn, "neither exFAT nor FAT32"); return 1; }
    if (bps != 512 || !spc_bytes || !nclus) { snprintf(err, errn, "unsupported geometry (bps %u)", bps); return 1; }
    root = c0;
    strncpy(p, path, sizeof p - 1); p[sizeof p - 1] = 0;
    len = 0;
    {
        int isdir = 1;
        for (tok = strtok_r(p, "/", &save); tok; tok = strtok_r(0, "/", &save)) {
            if (!isdir) { snprintf(err, errn, "not a directory before %s", tok); return 1; }
            if (fat32) {
                struct ent32 e = lookup32(c0, tok, dev ? 0 : fat_size);
                if (!e.found) { snprintf(err, errn, "%s: not found", tok); return 1; }
                c0 = e.clus; len = e.len; isdir = e.isdir; nochain = 0;
            } else {
                struct ent e = lookup(c0, nochain, len, tok);
                if (!e.found) { snprintf(err, errn, "%s: not found", tok); return 1; }
                c0 = e.clus; len = e.len; isdir = e.isdir; nochain = e.nochain;
            }
        }
        if (isdir) { snprintf(err, errn, "%s is a directory", path); return 1; }
    }
    if (!len || c0 < 2 || c0 >= nclus + 2) { snprintf(err, errn, "empty file or bad first cluster"); return 1; }
    ncl = (uint32_t)((len + spc_bytes - 1) / spc_bytes);
    if (c0 + (uint64_t)ncl > (uint64_t)nclus + 2) { snprintf(err, errn, "file runs past the cluster heap"); return 1; }
    for (i = 1, c = c0, extents = 1; i < ncl && !nochain; i++) {
        uint32_t n = fat32 ? fat32_next(c) : fat_next(c);
        if (n < 2 || n >= nclus + 2) { snprintf(err, errn, "bad FAT link %u after cluster %u", n, c); return 1; }
        if (n != c + 1) extents++;
        c = n;
    }
    if (!dev) {
        uint32_t last;
        if (extents != 1 || len % 512 || !fat32_link(fat_off, c, &last) || last < 0x0ffffff8u) {
            snprintf(err, errn, "invalid contiguous FAT32 extent"); return 1;
        }
        for (i = 0; i < ncl; i++) {
            uint32_t next;
            if (!fat32_link(fat_off + fat_size, c0 + i, &next) ||
                next != (i + 1 == ncl ? last : c0 + i + 1)) break;
        }
        if (i != ncl) { snprintf(err, errn, "FAT32 extent mirrors disagree"); return 1; }
    }
    if (!fat32 && nochain) {                         /* exFAT contiguous file: the bitmap must mark it used */
        uint8_t *buf = malloc(spc_bytes); uint32_t bc = 0, cc; uint64_t blen = 0;
        out->bitmap_ok = 0;
        for (cc = root; buf && cc >= 2 && cc < nclus + 2 && !bc; cc = fat_next(cc)) {
            if (rd(clus_off(cc), buf, spc_bytes)) break;
            for (i = 0; i < spc_bytes; i += 32) {
                if (buf[i] == 0) break;
                if (buf[i] == 0x81) { bc = le32(buf + i + 20); blen = le64(buf + i + 24); break; }
            }
        }
        free(buf);
        if (bc && blen * 8 >= (uint64_t)(c0 - 2) + ncl) {
            uint64_t bit, cur = (uint64_t)-1; uint8_t byte = 0; int ok = 1; uint32_t bcl = bc, bidx = 0;
            for (bit = c0 - 2; bit < (uint64_t)(c0 - 2) + ncl && ok; bit++) {
                if (bit / 8 != cur) {
                    cur = bit / 8;
                    while (bidx < cur / spc_bytes && ok) { bcl = fat_next(bcl); bidx++; if (bcl < 2 || bcl >= nclus + 2) ok = 0; }
                    if (!ok || rd(clus_off(bcl) + cur % spc_bytes, &byte, 1)) { ok = 0; break; }
                }
                if (!(byte >> (bit & 7) & 1)) ok = 0;
            }
            out->bitmap_ok = ok;
        }
    }
    out->fat32 = fat32; out->c0 = c0; out->ncl = ncl; out->len = len; out->sectors = len / 512; out->extents = extents;
    out->lba = (pbase + clus_off(c0)) / 512;
    return 0;
}

static int cmd_resolve(const char *dev, const char *path)
{
    struct res r; char err[160]; int rc;
    rcache_on = 1; rc_base = (uint64_t)-1;
    rc = resolve_core(dev, path, &r, err, sizeof err);
    rcache_on = 0;
    if (fd >= 0) { close(fd); fd = -1; }
    if (rc) { fprintf(stderr, "%s\n", err); return 1; }
    printf("fs=%s part_lba=%llu lba=%llu bytes=%llu sectors=%llu contiguous=%d extents=%u\n",
           r.fat32 ? "fat32" : "exfat", (unsigned long long)(pbase / 512),
           (unsigned long long)r.lba, (unsigned long long)r.len,
           (unsigned long long)r.sectors, r.extents == 1, r.extents);
    return r.extents == 1 ? 0 : 2;
}

static int cmd_vhdr(const char *dev, uint32_t lba, const char *kind, uint32_t a1, uint32_t a2)
{
    static const uint8_t uninitialized_overlay[4096];
    uint8_t h[sizeof uninitialized_overlay]; uint32_t hl, x1, x2;
    if (open_raw(dev)) return 1;
    if (rd((uint64_t)lba * 512, h, 512)) { fprintf(stderr, "read error at lba %u\n", lba); return 1; }
    hl = le32(h + 12); x1 = le32(h + 16); x2 = le32(h + 20);
    if (!strcmp(kind, "emu")) {
        if (memcmp(h, "A5KEMUNAND01", 12)) { printf("hdr=absent kind=emu lba=%u\n", lba); return 3; }
        if (hl != lba || x1 < NEED_SECT || x1 > a1) {
            printf("hdr=mismatch kind=emu lba=%u hdr_lba=%u hdr_sectors=%u need=%u file_sectors=%u\n", lba, hl, x1, NEED_SECT, a1);
            return 1; }
        printf("hdr=ok kind=emu lba=%u sectors=%u\n", lba, x1); return 0;
    }
    if (!strcmp(kind, "lovl")) {
        if (memcmp(h, "A5KLOVL01\0\0\0", 12)) {
            /* First enrollment reserves a zero-filled header area. A damaged
             * magic in a populated area must not trigger silent re-enrollment. */
            if (rd((uint64_t)lba * 512, h, sizeof h)) {
                fprintf(stderr, "cannot read overlay header area at lba %u\n", lba);
                return 1;
            }
            if (memcmp(h, uninitialized_overlay, sizeof h)) {
                printf("hdr=mismatch kind=lovl lba=%u\n", lba);
                return 1;
            }
            printf("hdr=absent kind=lovl lba=%u\n", lba);
            return 3;
        }
        if (hl != lba || x1 != a1 || x2 != a2) {
            printf("hdr=mismatch kind=lovl lba=%u hdr_lba=%u hdr_start=%u hdr_nsect=%u want_start=%u want_nsect=%u\n",
                   lba, hl, x1, x2, a1, a2);
            return 1; }
        printf("hdr=ok kind=lovl lba=%u start=%u nsect=%u\n", lba, x1, x2); return 0;
    }
    fprintf(stderr, "kind must be emu or lovl\n"); return 1;
}

static int cmd_vimg(const char *dev, uint32_t lba, const char *src, uint32_t nsect)
{
    static uint8_t a[65536], s[65536]; int sfd; uint32_t done = 0;
    if (open_raw(dev)) return 1;
    if ((sfd = open(src, O_RDONLY)) < 0) { perror(src); return 1; }
    while (done < nsect) {
        uint32_t k = nsect - done > 128 ? 128 : nsect - done, j;
        if (rd((uint64_t)(lba + done) * 512, a, k * 512)) { fprintf(stderr, "raw read error at lba %u\n", lba + done); return 1; }
        if (read(sfd, s, k * 512) != (ssize_t)(k * 512)) { fprintf(stderr, "%s: short read at sector %u\n", src, done); return 1; }
        for (j = 0; j < k; j++) if (memcmp(a + j * 512, s + j * 512, 512)) {
            printf("vimg=differ first_sector=%u\n", done + j); return 1; }
        done += k;
    }
    printf("vimg=identical sectors=%u\n", nsect); return 0;
}

/* Read the canonical short entry from the stock FAT12 settings image. */
#define USB_SETTINGS_SECTORS 26624u
#define USB_SETTINGS_START 12800u
#define USB_BACKUP_LIMIT (1u << 20)

static int usb_backup_long_name(const uint8_t *entry)
{
    static const uint8_t slots[] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24};
    static const char name[] = "BACKUP.BIN";
    size_t i;
    if (entry[0] != 0x41) return 0;
    for (i = 0; i < sizeof name; i++) {
        uint32_t c = le16(entry + slots[i]);
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (c != (unsigned char)name[i]) return 0;
    }
    return 1;
}

static uint8_t *usb_backup_file(uint64_t base, uint32_t *length)
{
    uint8_t boot[512], dir[512], *fat = NULL, *file = NULL;
    uint32_t spc, reserved, fat_sectors, roots, root_sector, data_sector, clusters;
    uint32_t sector, i, entry = 0, size = 0, cluster = 0, done = 0;
    int long_backup = 0;
    if (rd(base, boot, sizeof boot) || le16(boot + 510) != 0xaa55 ||
        memcmp(boot + 54, "FAT12   ", 8) || le16(boot + 11) != 512 ||
        boot[16] != 1 || boot[21] != 0xf8 ||
        le16(boot + 19) != USB_SETTINGS_SECTORS || le32(boot + 32))
        return NULL;
    spc = boot[13];
    reserved = le16(boot + 14);
    roots = le16(boot + 17);
    fat_sectors = le16(boot + 22);
    root_sector = reserved + fat_sectors;
    data_sector = root_sector + (roots + 15) / 16;
    if (!spc || spc > 128 || (spc & (spc - 1)) || !reserved || !roots ||
        !fat_sectors || fat_sectors > 16 || data_sector >= USB_SETTINGS_SECTORS)
        return NULL;
    clusters = (USB_SETTINGS_SECTORS - data_sector) / spc;
    if (!clusters || clusters >= 4085 || (clusters + 2) * 3 > fat_sectors * 1024)
        return NULL;
    for (sector = root_sector; entry < roots; sector++) {
        if (rd(base + (uint64_t)sector * 512, dir, sizeof dir)) return NULL;
        for (i = 0; i < sizeof dir && entry < roots; i += 32, entry++) {
            const uint8_t *e = dir + i;
            if (long_backup && memcmp(e, "BACKUP  BIN", 11)) return NULL;
            long_backup = 0;
            if (!e[0]) goto found;
            if (e[0] == 0xe5) continue;
            if ((e[11] & 0x3f) == 0x0f) { long_backup = usb_backup_long_name(e); continue; }
            if (memcmp(e, "BACKUP  BIN", 11)) continue;
            if (size || (e[11] & 0x18) || le16(e + 20)) return NULL;
            cluster = le16(e + 26);
            size = le32(e + 28);
            if (!size || size > USB_BACKUP_LIMIT) return NULL;
        }
    }
found:
    if (!size || long_backup) return NULL;
    fat = malloc(fat_sectors * 512);
    file = malloc(size);
    if (!fat || !file || rd(base + (uint64_t)reserved * 512, fat, fat_sectors * 512) ||
        fat[0] != boot[21] || fat[1] != 0xff || fat[2] != 0xff)
        goto fail;
    while (done < size) {
        uint32_t bytes = size - done, next;
        if (cluster < 2 || cluster >= clusters + 2 || cluster >= 0xff0) goto fail;
        if (bytes > spc * 512) bytes = spc * 512;
        if (rd(base + ((uint64_t)data_sector + (cluster - 2) * spc) * 512, file + done, bytes))
            goto fail;
        next = le16(fat + cluster * 3 / 2);
        cluster = cluster & 1 ? next >> 4 : next & 0xfff;
        done += bytes;
    }
    if (cluster < 0xff8) goto fail;
    free(fat);
    *length = size;
    return file;
fail:
    free(fat);
    free(file);
    return NULL;
}

/* Narrow port of the repository BackupFile layout and checksum checks.
 * Only the fixed, one-byte USB Connection property is supported. */
static unsigned usb_backup_mode(const uint8_t *file, uint32_t size)
{
    const uint32_t sid = 0x107, index = 0x1f, header = 256, sub_size = 6;
    uint32_t subs, props, data, entry_size, prop_table, target, offset, i, sum = 0;
    const uint8_t *sub;
    if (size < header || le32(file) != 0x82ec0000u || le32(file + 4) != 0xaaaaaaaau ||
        le32(file + 8) != 1 || memcmp(file + 12, "BK4", 4)) return 0;
    entry_size = 6;
    subs = le32(file + 16);
    props = le32(file + 20);
    data = le32(file + 24);
    if (subs <= sid || data > size || le32(file + 28) != size - data ||
        (uint64_t)header + (uint64_t)subs * sub_size + (uint64_t)props * entry_size > data)
        return 0;
    for (i = 0; i < size; i++) if (i < 32 || i >= 36) sum += file[i];
    if (sum != le32(file + 32)) return 0;
    sub = file + header + sid * sub_size;
    if (le16(sub) <= index || (uint64_t)le32(sub + 2) + le16(sub) > props) return 0;
    target = le32(sub + 2) + index;
    for (i = 0; i < subs; i++) {
        uint32_t first = le32(file + header + i * sub_size + 2);
        uint32_t count = le16(file + header + i * sub_size);
        if (count && ((uint64_t)first + count > props ||
                      (i != sid && target >= first && target - first < count)))
            return 0;
    }
    prop_table = header + subs * sub_size;
    offset = le32(file + prop_table + target * entry_size + entry_size - 4);
    if (offset >> 24 != 1) return 0;
    offset &= 0xffffffu;
    return offset >= data && offset < size && file[offset] <= 4 ? file[offset] : 0;
}

static int usb_extent(const char *path, uint32_t lba, uint32_t sectors)
{
    struct res r;
    char msg[120];
    return !resolve_core(NULL, path, &r, msg, sizeof msg) &&
           r.lba == lba && r.sectors == sectors;
}

/* The verified SDXC layout has one FAT, a one-cluster root and bitmap,
 * and NoFatChain streams for A5K and both files. */
struct usb_exfat {
    uint64_t base;
    uint32_t fat, heap, clusters, root, spc;
};

static uint32_t exfat_rotate_add(uint32_t sum, uint8_t byte)
{
    return ((sum >> 1) | (sum << 31)) + byte;
}

static int usb_exfat_boot(struct usb_exfat *vol, uint32_t part_sectors)
{
    uint8_t primary[12 * 512], copy[12 * 512];
    const uint8_t *region;
    uint64_t total;
    unsigned n, i;
    if (rd(vol->base, primary, sizeof primary) || rd(vol->base + sizeof primary, copy, sizeof copy) ||
        memcmp(primary + 64, copy + 64, 42))
        return 0;
    for (n = 0; n < 2; n++) {
        uint32_t sum = 0;
        region = n ? copy : primary;
        if (memcmp(region + 3, "EXFAT   ", 8) || le16(region + 510) != 0xaa55 ||
            le16(region + 104) != 0x100 || (le16(region + 106) & 5) ||
            region[108] != 9 || region[109] > 8 || region[110] != 1)
            return 0;
        for (i = 0; i < 11 * 512; i++)
            if (i != 106 && i != 107 && i != 112) sum = exfat_rotate_add(sum, region[i]);
        for (; i < 12 * 512; i += 4)
            if (le32(region + i) != sum) return 0;
    }
    if (primary[109] != copy[109] || le64(primary + 64) != vol->base / 512) return 0;
    total = le64(primary + 72);
    vol->fat = le32(primary + 80);
    vol->heap = le32(primary + 88);
    vol->clusters = le32(primary + 92);
    vol->root = le32(primary + 96);
    vol->spc = 1u << primary[109];
    return total && total <= UINT32_MAX && (!vol->base || total <= part_sectors) &&
           vol->fat >= 24 && le32(primary + 84) &&
           (uint64_t)vol->fat + le32(primary + 84) <= vol->heap &&
           (uint64_t)vol->clusters + 2 <= (uint64_t)le32(primary + 84) * 128 &&
           (uint64_t)vol->heap + (uint64_t)vol->clusters * vol->spc <= total &&
           vol->root >= 2 && (uint64_t)vol->root < (uint64_t)vol->clusters + 2;
}

static uint32_t usb_exfat_lba(const struct usb_exfat *vol, uint32_t cluster)
{
    return vol->heap + (cluster - 2) * vol->spc;
}

static int usb_exfat_eoc(const struct usb_exfat *vol, uint32_t cluster)
{
    uint8_t entry[4];
    return !rd(vol->base + (uint64_t)vol->fat * 512 + (uint64_t)cluster * 4,
               entry, sizeof entry) && le32(entry) == UINT32_MAX;
}

/* The bitmap of a card above 128 GiB (128 KiB clusters) needs more than one cluster. a5kboot
 * accepts a contiguous run; a5kstore keeps its one-cluster limit. */
#ifndef A5K_EXFAT_BITMAP_CLUSTERS
#define A5K_EXFAT_BITMAP_CLUSTERS 1
#endif
#if A5K_EXFAT_BITMAP_CLUSTERS > 1
static int usb_exfat_run(const struct usb_exfat *vol, uint32_t cluster, uint64_t length)
{
    uint32_t count = (uint32_t)((length + vol->spc * 512 - 1) / (vol->spc * 512));
    uint8_t entry[4];
    if (!count || (uint64_t)cluster + count > (uint64_t)vol->clusters + 2) return 0;
    for (; count > 1; count--, cluster++)
        if (rd(vol->base + (uint64_t)vol->fat * 512 + (uint64_t)cluster * 4, entry, sizeof entry) ||
            le32(entry) != cluster + 1)
            return 0;
    return usb_exfat_eoc(vol, cluster);
}
#define USB_BITMAP_CHAIN(vol, cluster, length) usb_exfat_run(vol, cluster, length)
#define USB_BITMAP_BYTES(length, cluster_bytes) (length)
#else
#define USB_BITMAP_CHAIN(vol, cluster, length) usb_exfat_eoc(vol, cluster)
#define USB_BITMAP_BYTES(length, cluster_bytes) (cluster_bytes)
#endif

static int usb_exfat_set(const uint8_t *entry, const char *name, uint32_t *cluster,
                         uint64_t *length, int directory)
{
    const uint8_t *stream = entry + 32, *chars = entry + 64;
    unsigned i, count = strlen(name);
    uint16_t sum = 0, hash = 0;
    if (entry[1] < 2 || stream[0] != 0xc0 || stream[3] != count || chars[0] != 0xc1) return 0;
    for (i = 0; i < count; i++) {
        uint32_t c = le16(chars + 2 + i * 2);
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (c != (unsigned char)name[i]) return 0;
        hash = (uint16_t)(((hash >> 1) | (hash << 15)) + c);
        hash = (uint16_t)((hash >> 1) | (hash << 15));
    }
    if (entry[1] != 2 || stream[1] != 3 || !!(entry[4] & 0x10) != directory ||
        le16(stream + 4) != hash || le64(stream + 8) != le64(stream + 24))
        return -1;
    for (i = 0; i < 96; i++)
        if (i != 2 && i != 3) sum = (uint16_t)(((sum >> 1) | (sum << 15)) + entry[i]);
    if (sum != le16(entry + 2)) return -1;
    *cluster = le32(stream + 20);
    *length = le64(stream + 24);
    return 1;
}

static int usb_exfat_find(const uint8_t *dir, unsigned bytes, const char *name, int directory,
                          uint32_t *cluster, uint64_t *length)
{
    unsigned at;
    int found = 0;
    for (at = 0; at < bytes && dir[at]; at += 32) {
        const uint8_t *entry = dir + at;
        if (entry[0] == 0x85) {
            unsigned size = 32u * (entry[1] + 1);
            int match;
            if (size > bytes - at) return 0;
            match = usb_exfat_set(entry, name, cluster, length, directory);
            if (match < 0 || (match && found)) return 0;
            if (match) found = 1;
            at += size - 32;
        }
    }
    return found;
}

static int usb_exfat_allocated(const struct usb_exfat *vol, const uint8_t *bitmap,
                               uint32_t cluster, uint64_t length)
{
    uint64_t first, end, i, cluster_bytes = vol->spc * 512;
    if (cluster < 2 || !length || length > (uint64_t)vol->clusters * cluster_bytes) return 0;
    first = cluster - 2;
    end = first + (length + cluster_bytes - 1) / cluster_bytes;
    if (end > vol->clusters) return 0;
    for (i = first; i < end; i++)
        if (!(bitmap[i / 8] & (1u << (i % 8)))) return 0;
    return 1;
}

static int usb_exfat_extents(struct usb_exfat *vol, uint32_t partition, const uint32_t *pos)
{
    static const char *const names[] = {"EMUNAND.BIN", "SETTING.IMG"};
    uint8_t *dir = NULL, *bitmap = NULL;
    uint32_t dir_size, a5k, bit_cluster = 0, upcase = 0, i, sum = 0;
    uint64_t length, bit_length = 0, upcase_length = 0;
    int ok = 0;
    if (!usb_exfat_boot(vol, partition) || !usb_exfat_eoc(vol, vol->root)) return 0;
    dir_size = vol->spc * 512;
    dir = malloc(dir_size);
    if (!dir || rd(vol->base + (uint64_t)usb_exfat_lba(vol, vol->root) * 512, dir, dir_size))
        goto out;
    for (i = 0; i < dir_size && dir[i]; i += 32) {
        const uint8_t *e = dir + i;
        if (e[0] == 0x82) {
            if (upcase_length || le32(e + 4) != 0xe619d30du) goto out;
            upcase = le32(e + 20);
            upcase_length = le64(e + 24);
            if (upcase_length != 5836 || upcase_length > dir_size ||
                upcase < 2 || (uint64_t)upcase >= (uint64_t)vol->clusters + 2 ||
                !usb_exfat_eoc(vol, upcase)) goto out;
            continue;
        }
        if (e[0] != 0x81) continue;
        if (bit_length || e[1]) goto out;
        bit_cluster = le32(e + 20);
        bit_length = le64(e + 24);
        if (bit_length != ((uint64_t)vol->clusters + 7) / 8 || bit_length > (uint64_t)dir_size * A5K_EXFAT_BITMAP_CLUSTERS ||
            bit_cluster < 2 || (uint64_t)bit_cluster >= (uint64_t)vol->clusters + 2 ||
            bit_cluster == vol->root || !USB_BITMAP_CHAIN(vol, bit_cluster, bit_length)) goto out;
    }
    if (!bit_length || !upcase_length || upcase == vol->root || upcase == bit_cluster ||
        !usb_exfat_find(dir, dir_size, "A5K", 1, &a5k, &length) ||
        length != dir_size || a5k == vol->root || a5k == bit_cluster || a5k == upcase)
        goto out;
    if (rd(vol->base + (uint64_t)usb_exfat_lba(vol, upcase) * 512, dir, upcase_length)) goto out;
    for (i = 0; i < upcase_length; i++) sum = exfat_rotate_add(sum, dir[i]);
    if (sum != 0xe619d30du) goto out;
    bitmap = malloc(bit_length);
    if (!bitmap || rd(vol->base + (uint64_t)usb_exfat_lba(vol, bit_cluster) * 512, bitmap, bit_length) ||
        !usb_exfat_allocated(vol, bitmap, vol->root, dir_size) ||
        !usb_exfat_allocated(vol, bitmap, bit_cluster, USB_BITMAP_BYTES(bit_length, dir_size)) ||
        !usb_exfat_allocated(vol, bitmap, upcase, dir_size) ||
        !usb_exfat_allocated(vol, bitmap, a5k, dir_size) ||
        rd(vol->base + (uint64_t)usb_exfat_lba(vol, a5k) * 512, dir, dir_size))
        goto out;
    for (i = 0; i < 2; i++) {
        uint32_t cluster, occupied[4], j;
        uint64_t start, end;
        if (!usb_exfat_find(dir, dir_size, names[i], 0, &cluster, &length) ||
            length != (uint64_t)pos[i * 2 + 1] * 512 ||
            !usb_exfat_allocated(vol, bitmap, cluster, length))
            goto out;
        start = vol->base / 512 + usb_exfat_lba(vol, cluster);
        if (start != pos[i * 2]) goto out;
        end = (uint64_t)cluster + (length + dir_size - 1) / dir_size;
        occupied[0] = vol->root;
        occupied[1] = bit_cluster;
        occupied[2] = a5k;
        occupied[3] = upcase;
        for (j = 0; j < 4; j++) if (occupied[j] >= cluster && occupied[j] < end) goto out;
#if A5K_EXFAT_BITMAP_CLUSTERS > 1
        if (cluster >= bit_cluster && cluster < bit_cluster + (bit_length + dir_size - 1) / dir_size) goto out;
#endif
    }
    ok = 1;
out:
    free(bitmap);
    free(dir);
    return ok;
}

static int usb_extents(const uint32_t *pos)
{
    struct usb_exfat vol = {0};
    uint8_t boot[512];
    uint32_t partition = 0;
    pbase = rcache_on = 0;
    if (rd(0, boot, sizeof boot)) return 0;
    if (memcmp(boot + 3, "EXFAT   ", 8) && memcmp(boot + 82, "FAT32   ", 8) &&
        le16(boot + 510) == 0xaa55 && boot[450] == 7) {
        vol.base = (uint64_t)le32(boot + 454) * 512;
        partition = le32(boot + 458);
        if (!vol.base || !partition || rd(vol.base, boot, sizeof boot)) return 0;
    }
    if (!memcmp(boot + 3, "EXFAT   ", 8)) return usb_exfat_extents(&vol, partition, pos);
    rcache_on = 1;
    return usb_extent("A5K/EMUNAND.BIN", pos[0], pos[1]) &&
           usb_extent("A5K/SETTING.IMG", pos[2], pos[3]);
}

static int usb_headers(uint32_t store, uint32_t store_sectors, uint32_t image, const char *nonce)
{
    uint8_t h[512];
    char actual[17];
    if (rd((uint64_t)store * 512, h, sizeof h) || memcmp(h, "A5KEMUNAND01", 12) ||
        le32(h + 12) != store || le32(h + 16) != store_sectors)
        return 0;
    snprintf(actual, sizeof actual, "%08x%08x", le32(h + 32), le32(h + 36));
    return !strcmp(actual, nonce) &&
           !rd((uint64_t)image * 512, h, sizeof h) && !memcmp(h, "A5KLOVL01\0\0\0", 12) &&
           le32(h + 12) == image && le32(h + 16) == USB_SETTINGS_START &&
           le32(h + 20) == USB_SETTINGS_SECTORS && !le64(h + 32);
}

/* Geometry of the pre-enrolled replacement SDXC emulator fixtures. */
static int cmd_exfat_fixture_nonce(const char *disk, int layout)
{
    uint8_t sector[512];
    static const uint8_t unused_partitions[48];
    uint32_t length, store_lba, overlay_lba;
    int valid = 0;
    fd = open(disk, O_RDONLY | O_DIRECT);
    if (fd < 0) { perror(disk); return 1; }
    direct = 1;
    if (rd(0, sector, sizeof sector) || le16(sector + 510) != 0xaa55 ||
        sector[450] != 7 || le32(sector + 454) != 32768 ||
        memcmp(sector + 462, unused_partitions, sizeof unused_partitions))
        goto done;
    length = le32(sector + 458);
    switch (length) {
    case 134184960: /* 64 GiB */
        store_lba = 43008;
        overlay_lba = 1222912;
        break;
    case 268402688: /* 128 GiB */
        store_lba = 44032;
        overlay_lba = 1223936;
        break;
    default:
        goto done;
    }
    valid = !rd(32768ULL * 512, sector, sizeof sector) &&
            !memcmp(sector + 3, "EXFAT   ", 8) && le64(sector + 64) == 32768 &&
            le64(sector + 72) == length &&
            sector[108] == 9 && sector[109] == 8 && sector[110] == 1 &&
            !rd((uint64_t)store_lba * 512, sector, sizeof sector) &&
            !memcmp(sector, "A5KEMUNAND01", 12) && le32(sector + 12) == store_lba &&
            le32(sector + 16) == 1179904 && le64(sector + 32);
done:
    close(fd);
    if (!valid) { fprintf(stderr, "unexpected exFAT fixture geometry or store header\n"); return 1; }
    if (layout) printf("%u %u ", store_lba, overlay_lba);
    printf("%08x%08x\n", le32(sector + 32), le32(sector + 36));
    return 0;
}

static int proc_cmd(const char *cmd);
static void probe_tick(void);
/* The guard allows one extra opener of the disk: the watcher and usb-backup take turns. */
static int probe_lock(void)
{
    int f = open("/android/a5k/probe.lock", O_RDWR | O_CREAT, 0600);
    if (f >= 0) flock(f, LOCK_EX);
    return f;
}
static int cmd_usb_backup(char **args)
{
    uint32_t pos[4], i, length;
    unsigned mode = 0;
    const char *nonce = args[1];
    uint8_t *file;
    if (strlen(nonce) != 16 || strspn(nonce, "0123456789abcdef") != 16) return 64;
    for (i = 0; i < 4; i++) {
        char *end;
        uint64_t n;
        const char *arg = args[i + 2];
        errno = 0;
        if (*arg < '0' || *arg > '9') return 64;
        n = strtoull(arg, &end, 10);
        if (errno || *end || !n || n > UINT32_MAX) return 64;
        pos[i] = (uint32_t)n;
    }
    if (pos[1] < NEED_SECT || pos[3] < USB_SETTINGS_SECTORS + 8 ||
        ((uint64_t)pos[0] + pos[1] > pos[2] && (uint64_t)pos[2] + pos[3] > pos[0]))
        return 64;
    const int turn = probe_lock();
    proc_cmd("probe");
    fd = open(args[0], O_RDONLY | O_DIRECT);
    if (fd < 0) { perror(args[0]); proc_cmd("probe end"); close(turn); return 1; }
    direct = 1;
    rd_tick = probe_tick;                    /* no effect before the guard is loaded */
    if (!usb_extents(pos)) goto out;
    pbase = rcache_on = 0;
    if (!usb_headers(pos[0], pos[1], pos[2], nonce)) goto out;
    file = usb_backup_file(((uint64_t)pos[2] + 8) * 512, &length);
    if (!file) goto out;
    mode = usb_backup_mode(file, length);
    free(file);
    if (!usb_extents(pos)) mode = 0;
    pbase = rcache_on = 0;
    if (!usb_headers(pos[0], pos[1], pos[2], nonce)) mode = 0;
out:
    close(fd);
    rd_tick = 0;
    proc_cmd("probe end");
    close(turn);
    if (!mode) { fprintf(stderr, "USB Backup read failed: unverified extent, guard or settings image\n"); return 1; }
    printf("usb_mode=%02u nonce=%s\n", mode, nonce);
    return 0;
}

static int cmd_fput(const char *file, uint64_t off, const char *src, uint64_t n)
{
    static uint8_t b[65536]; int sfd; off64_t sz; uint64_t done = 0;
    if ((fd = open(file, O_RDWR)) < 0) { perror(file); return 1; }      /* existing file only */
    if ((sfd = open(src, O_RDONLY)) < 0) { perror(src); return 1; }
    sz = lseek64(fd, 0, SEEK_END);
    if (sz < 0 || off + n > (uint64_t)sz) { fprintf(stderr, "does not fit the file (%lld B)\n", (long long)sz); return 1; }
    if (lseek64(fd, (off64_t)off, SEEK_SET) != (off64_t)off) { perror("seek"); return 1; }
    while (done < n) {
        size_t k = n - done > sizeof b ? sizeof b : (size_t)(n - done);
        if (read(sfd, b, k) != (ssize_t)k) { fprintf(stderr, "%s: short read at %llu\n", src, (unsigned long long)done); return 1; }
        if (write(fd, b, k) != (ssize_t)k) { perror("write"); return 1; }
        done += k;
    }
    if (fsync(fd) || close(fd)) { perror("fsync/close"); return 1; }
    printf("fput=ok bytes=%llu file_offset=%llu\n", (unsigned long long)n, (unsigned long long)off);
    return 0;
}


/* ===================== watch: the guard's ownership checker (docs/RE/boot/0028) =====================
 * a5kstore watch <disk-dev> <store-lba> <store-sectors> <image-lba> <image-sectors> [<card-dir>]
 * Started by the launcher right after the guard loaded (it daemonizes; log /android/a5k/watch.log).
 * Talks to the guard through /proc/a5k_emunand:
 *  - "ping" every 2 s (the guard shows how long ago in watch=);
 *  - sub=verify vtok=N (a card came back with the right headers and nonce): re-resolve both files
 *    through the card's file system; the same LBA, size and a single extent (FAT chain contiguous,
 *    exFAT bitmap marks the clusters used) -> "verified N"; otherwise, after one re-try 1.5 s later,
 *    "detach <why>" (a computer deleted or moved them, or the card was formatted);
 *  - state=UP: the same check every 10 s (catches a format made by the camera itself);
 *  - state=UP and the card file system of the camera (FuFsys, <card-dir>/A5K) fails twice in a row:
 *    "hold ..." (the camera handed the card over: USB mass storage); "release" once it works again;
 *  - state=DETACHED / LATCHED: nothing left to do, exit.
 * READ-ONLY on the card (O_DIRECT reads). Never writes anything but the proc node and its log. */
static const char *PROCN = "/proc/a5k_emunand";
static int wlogfd = -1;
static void wlog(const char *fmt, ...)
{
    char b[400], up[32] = "?"; int n, u; va_list ap;
    if ((u = open("/proc/uptime", O_RDONLY)) >= 0) { n = read(u, up, sizeof up - 1); close(u); if (n > 0) { up[n] = 0; char *sp = strchr(up, ' '); if (sp) *sp = 0; } }
    n = snprintf(b, sizeof b, "%s a5kstore-watch: ", up);
    va_start(ap, fmt); n += vsnprintf(b + n, sizeof b - n, fmt, ap); va_end(ap);
    if (n > (int)sizeof b - 2) n = sizeof b - 2;
    b[n++] = '\n';
    if (wlogfd >= 0) { if (write(wlogfd, b, n) < 0) {} }
    else if (write(2, b, n) < 0) {}
}
static int proc_cmd(const char *cmd)
{
    int f = open(PROCN, O_WRONLY), r; if (f < 0) return -errno;
    r = (int)write(f, cmd, strlen(cmd)); if (r < 0) r = -errno; else r = 0;
    close(f); return r;
}
static int proc_get(char *b, size_t n)
{
    int f = open(PROCN, O_RDONLY), r; if (f < 0) return -1;
    r = (int)read(f, b, n - 1); close(f); if (r <= 0) return -1;
    b[r] = 0; return 0;
}
static void kv_get(const char *line, const char *key, char *out, size_t n)
{
    size_t kl = strlen(key), i = 0; const char *p = line;
    out[0] = 0;
    while ((p = strstr(p, key)) != 0) {
        if ((p == line || p[-1] == ' ') && p[kl] == '=') {
            p += kl + 1;
            while (p[i] && p[i] != '\n' && (p[i] != ' ' || !strcmp(key, "why")) && i < n - 1) { out[i] = p[i]; i++; }
            out[i] = 0; return;
        }
        p += kl;
    }
}
static uint64_t mono_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
/* The guard allows our open of the disk for 5 s. A check beside a burst being saved takes longer, so
 * every read says it again; a check that hangs in one read still runs out of its 5 s. */
static uint64_t t_probe;
static void probe_tick(void) { uint64_t n = mono_ms(); if (n - t_probe >= 1000) { proc_cmd("probe"); t_probe = n; } }
/* 1 = both files own exactly the session's extents, 0 = not (why filled) */
static uint32_t g_volid; static int g_volid_ok;  /* the session card's volume serial (first check) */
static int owned(const char *disk, const char *rel, uint64_t E, uint64_t ES, uint64_t L, uint64_t LS, char *why, size_t wn, uint32_t *volid)
{
    static const char *names[2] = { "EMUNAND.BIN", "SETTING.IMG" };
    static int base_bm[2] = { -2, -2 };
    uint64_t lb[2] = { E, L }, ls[2] = { ES, LS }; int k, ok = 1;
    const int turn = probe_lock();
    const uint64_t t0 = mono_ms();
    proc_cmd("probe");                       /* our own short open of the disk is not a USB hand-over */
    t_probe = t0; rd_tick = probe_tick;
    for (k = 0; k < 2 && ok; k++) {
        char path[300], err[160]; struct res r; int rc;
        snprintf(path, sizeof path, "%s/%s", rel, names[k]);
        rcache_on = 1; rc_base = (uint64_t)-1;
        rc = resolve_core(disk, path, &r, err, sizeof err);
        rcache_on = 0;
        if (fd >= 0) { close(fd); fd = -1; }
        if (volid && k == 0) *volid = r.volid;
        if (rc) {                            /* resolve_core's text already names the missing path element */
            if (!strncmp(err, names[k], strlen(names[k]))) snprintf(why, wn, "%s", err);
            else snprintf(why, wn, "%s: %s", names[k], err);
            ok = 0; break;
        }
        if (base_bm[k] == -2) { base_bm[k] = r.bitmap_ok; if (r.bitmap_ok == 0) wlog("note: %s: exFAT bitmap reads 'free' already at the first check: bitmap not used for this card", names[k]); }
        if (base_bm[k] == 1 && r.bitmap_ok != 1) { snprintf(why, wn, "%s: the exFAT allocation bitmap no longer marks its clusters used", names[k]); ok = 0; break; }
        if (r.lba != lb[k] || r.sectors != ls[k] || r.extents != 1) {
            snprintf(why, wn, "%s now at lba %llu, %llu sectors, %u extent(s); the session uses lba %llu, %llu sectors", names[k],
                     (unsigned long long)r.lba, (unsigned long long)r.sectors, r.extents, (unsigned long long)lb[k], (unsigned long long)ls[k]);
            ok = 0;
        }
    }
    rd_tick = 0;
    proc_cmd("probe end");
    close(turn);
    if (mono_ms() - t0 >= 5000) wlog("slow check: %u ms", (unsigned)(mono_ms() - t0));
    return ok;
}
static int cmd_watch(const char *disk, uint64_t E, uint64_t ES, uint64_t L, uint64_t LS, const char *card)
{
    char line[600], st[24], sub[16], vt[16], cmd[220], why[200], a5k[300], rel[16] = "A5K";
    uint64_t t_ping = 0, t_own = 0, t_away = 0; unsigned last_ok_tok = 0; int fbad = 0, fgood = 0, held = 0, miss = 0, ownfail = 0, awayfail = 0;
    uint32_t vid = 0; struct stat sb;
    snprintf(a5k, sizeof a5k, "%s/A5K", card);
    if (!getenv("A5K_WATCH_FG")) {                    /* daemonize: the launcher returns, we stay */
        pid_t p = fork();
        if (p < 0) { perror("fork"); return 1; }
        if (p > 0) { printf("watch=started pid=%d\n", (int)p); return 0; }
        setsid();
        if (chdir("/")) {}
        { int nf = open("/dev/null", O_RDWR); if (nf >= 0) { dup2(nf, 0); dup2(nf, 1); dup2(nf, 2); if (nf > 2) close(nf); } }
        wlogfd = open("/android/a5k/watch.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    }
    wlog("start: disk %s, store lba %llu+%llu, image lba %llu+%llu, card %s", disk, (unsigned long long)E, (unsigned long long)ES,
         (unsigned long long)L, (unsigned long long)LS, card);
    if (owned(disk, rel, E, ES, L, LS, why, sizeof why, &vid)) { g_volid = vid; g_volid_ok = vid != 0; wlog("first check OK: both files own the session's extents (volume serial %08x)", vid); }
    else wlog("*** first check FAILED (%s): the guard will be told at the first periodic check", why);
    t_own = mono_ms();
    for (;;) {
        uint64_t now = mono_ms();
        if (proc_get(line, sizeof line)) {
            if (++miss >= 20) { wlog("no %s for 10 s: exit", PROCN); return 1; }
            usleep(500000); continue;
        }
        miss = 0;
        kv_get(line, "state", st, sizeof st); kv_get(line, "sub", sub, sizeof sub); kv_get(line, "vtok", vt, sizeof vt);
        if (!strcmp(st, "DETACHED") || !strcmp(st, "LATCHED")) { kv_get(line, "why", why, sizeof why); wlog("guard %s (%s): nothing left to check, exit", st, why); return 0; }
        if (now - t_ping >= 2000) { proc_cmd("ping"); t_ping = now; }
        if (!strcmp(sub, "verify")) {
            unsigned tok = (unsigned)strtoul(vt, 0, 10);
            if (tok && tok != last_ok_tok) {
                int ok = owned(disk, rel, E, ES, L, LS, why, sizeof why, &vid);
                if (!ok) { usleep(1500000); ok = owned(disk, rel, E, ES, L, LS, why, sizeof why, &vid); }
                if (ok) {
                    snprintf(cmd, sizeof cmd, "verified %u", tok);
                    int r = proc_cmd(cmd);
                    wlog("return %u: both files still own the session's extents -> %s (rc %d)", tok, cmd, r);
                    if (r == 0) last_ok_tok = tok;
                } else {
                    snprintf(cmd, sizeof cmd, "detach files changed while away: %.150s", why);
                    wlog("return %u: OWNERSHIP LOST (%s) -> detach (rc %d)", tok, why, proc_cmd(cmd));
                }
                t_own = mono_ms();
            }
        } else if (!strcmp(st, "AWAY") && strcmp(sub, "hold")) {
            /* away (card out, or back but not ours by its headers): when the card in the slot is the
             * session's card (same volume serial) and the files no longer own the extents, nothing can
             * come back: detach now instead of at the away timeout. Another card: just wait. */
            if (g_volid_ok && now - t_away >= 3000) {
                vid = 0;
                if (!owned(disk, rel, E, ES, L, LS, why, sizeof why, &vid) && vid == g_volid) {
                    if (++awayfail >= 2) {
                        snprintf(cmd, sizeof cmd, "detach files changed while away: %.150s", why);
                        wlog("away: the session's card (volume %08x) is in the slot but %s -> detach (rc %d)", vid, why, proc_cmd(cmd));
                        awayfail = 0;
                    }
                } else awayfail = 0;
                t_away = mono_ms();
            }
        } else if (!strcmp(st, "UP")) {
            if (now - t_own >= 10000) {
                if (!owned(disk, rel, E, ES, L, LS, why, sizeof why, &vid)) {
                    if (++ownfail >= 2) {
                        snprintf(cmd, sizeof cmd, "detach files changed in session: %.150s", why);
                        wlog("periodic check: OWNERSHIP LOST (%s) -> detach (rc %d)", why, proc_cmd(cmd));
                        ownfail = 0;
                    } else { wlog("periodic check failed once (%s): re-check in 1.5 s", why); t_own = now - 8500; continue; }
                } else ownfail = 0;
                t_own = mono_ms();
            }
        }
        /* the camera's own file system on the card: fails (ENODEV) while the card is handed to a USB host */
        if (stat(a5k, &sb) != 0) {
            int e = errno; fgood = 0;
            if (++fbad == 2 && !strcmp(st, "UP") && strcmp(sub, "hold")) {
                /* A5K/ absent (ENOENT) while the disk still reads: the folder was deleted or the card was
                 * formatted in the camera. Check the disk itself: files gone = detach now (a hold would
                 * only wait for the away timeout while the camera may already reuse the clusters).
                 * Disk unreadable or files still there = the file system is going away: hold as before. */
                if (e == ENOENT) {
                    char w2[200]; uint32_t v2 = 0;
                    if (!owned(disk, rel, E, ES, L, LS, w2, sizeof w2, &v2) && v2) {
                        snprintf(cmd, sizeof cmd, "detach files changed in session: %.120s (card formatted or A5K deleted)", w2);
                        wlog("%s: %s and the card reads without our files (%s) -> detach (rc %d)", a5k, strerror(e), w2, proc_cmd(cmd));
                        usleep(500000); continue;
                    }
                }
                snprintf(cmd, sizeof cmd, "hold the camera released the card file system (%s): USB mass storage, or the card is out", strerror(e));
                int r = proc_cmd(cmd); held = (r == 0);
                wlog("%s: %s -> hold (rc %d)", a5k, strerror(e), r);
            }
        } else {
            fbad = 0;
            if (held && ++fgood >= 2) { int r = proc_cmd("release"); wlog("%s readable again -> release (rc %d)", a5k, r); held = 0; fgood = 0; }
        }
        usleep(500000);
    }
}

int main(int c, char **v)
{
    if (c >= 2 && !strcmp(v[1], "exfat-fixture-nonce")) {
        if (c == 3) return cmd_exfat_fixture_nonce(v[2], 0);
        if (c == 4 && !strcmp(v[3], "--layout")) return cmd_exfat_fixture_nonce(v[2], 1);
    }
    if (c == 8 && !strcmp(v[1], "usb-backup")) return cmd_usb_backup(v + 2);
    if ((c == 7 || c == 8) && !strcmp(v[1], "watch"))
        return cmd_watch(v[2], strtoull(v[3], 0, 0), strtoull(v[4], 0, 0), strtoull(v[5], 0, 0), strtoull(v[6], 0, 0), c == 8 ? v[7] : "/android/mnt/sdcard");
    if (c == 4 && !strcmp(v[1], "resolve")) return cmd_resolve(v[2], v[3]);
    if (c == 6 && !strcmp(v[1], "vhdr") && !strcmp(v[4], "emu"))
        return cmd_vhdr(v[2], (uint32_t)strtoul(v[3], 0, 0), v[4], (uint32_t)strtoul(v[5], 0, 0), 0);
    if (c == 7 && !strcmp(v[1], "vhdr"))
        return cmd_vhdr(v[2], (uint32_t)strtoul(v[3], 0, 0), v[4], (uint32_t)strtoul(v[5], 0, 0), (uint32_t)strtoul(v[6], 0, 0));
    if (c == 6 && !strcmp(v[1], "vimg"))
        return cmd_vimg(v[2], (uint32_t)strtoul(v[3], 0, 0), v[4], (uint32_t)strtoul(v[5], 0, 0));
    if (c == 6 && !strcmp(v[1], "fput"))
        return cmd_fput(v[2], strtoull(v[3], 0, 0), v[4], strtoull(v[5], 0, 0));
    if (c == 4 && !strcmp(v[1], "find"))  return cmd_find(v[2], v[3]);
    if (c == 5 && !strcmp(v[1], "dump"))  return cmd_dump(v[2], strtoull(v[3], 0, 0), strtoull(v[4], 0, 0), 0);
    if (c == 5 && !strcmp(v[1], "dump-direct")) return cmd_dump_direct(v[2], v[3], v[4]);
    if (c == 3 && !strcmp(v[1], "free"))  return cmd_free(v[2]);
    if ((c == 4 || c == 6) && !strcmp(v[1], "hdr"))
        return cmd_hdr(v[2], (uint32_t)strtoul(v[3], 0, 0), c == 6 ? strtoull(v[4], 0, 0) : 0, c == 6 ? (uint32_t)strtoul(v[5], 0, 0) : 0);
    if (c == 4 && !strcmp(v[1], "patch")) return cmd_patch(v[2], (uint32_t)strtoul(v[3], 0, 0), 0, 0, 0, 0);
    if (c == 7 && !strcmp(v[1], "patch"))
        return cmd_patch(v[2], (uint32_t)strtoul(v[3], 0, 0), 1, (uint32_t)strtoul(v[4], 0, 0), (uint32_t)strtoul(v[5], 0, 0), (uint32_t)strtoul(v[6], 0, 0));
    if (c == 7 && !strcmp(v[1], "lovl"))
        return cmd_lovl(v[2], (uint32_t)strtoul(v[3], 0, 0), strtoull(v[4], 0, 0), (uint32_t)strtoul(v[5], 0, 0), (uint32_t)strtoul(v[6], 0, 0));
    fprintf(stderr, "usage: a5kstore exfat-fixture-nonce <disk> [--layout] | find <part-dev> <path> | free <part-dev> | dump <dev> <lba> <nbytes> | dump-direct <dev> <lba> <nbytes> | usb-backup <disk> <nonce> <store-lba> <store-sectors> <image-lba> <image-sectors> | hdr <file> <abs-lba> [<file-offset> <run-sectors>] | patch <ko> <abs-lba> [<lovl-lba> <start> <nsect>] | lovl <file> <abs-lba> <file-offset> <start> <nsect> | resolve <disk-dev> <path> | vhdr <dev> <abs-lba> emu <file-sectors> | vhdr <dev> <abs-lba> lovl <start> <nsect> | vimg <dev> <abs-lba> <src> <nsect> | fput <file> <file-offset> <src> <nbytes> | watch <disk-dev> <store-lba> <store-sectors> <image-lba> <image-sectors> [<card-dir>]\n");
    return 64;
}
