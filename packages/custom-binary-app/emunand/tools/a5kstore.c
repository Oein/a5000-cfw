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
 *   a5kstore vimg <dev> <abs-lba> <src> <nsect>            raw sectors == first nsect of src?
 *                                           exit 0 identical, 1 different/error
 *   a5kstore fput <file> <file-offset> <src> <nbytes>      copy nbytes of src INTO an existing
 *                                           file (no create, no truncate, must fit), fsync
 */
#define _GNU_SOURCE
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
static int rd(uint64_t off, void *buf, size_t n)
{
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

/* FAT32 directory search: long (VFAT) name or 8.3 short name, case-insensitive */
static struct ent32 lookup32(uint32_t c, const char *name)
{
    struct ent32 r; uint8_t *buf = malloc(spc_bytes); char lfn[261], sfn[13]; int lfn_ok = 0, guard = 0;
    uint8_t lfn_sum = 0;
    memset(&r, 0, sizeof r); memset(lfn, 0, sizeof lfn);
    while (buf && c >= 2 && c < nclus + 2 && guard++ < 65536) {
        uint32_t i;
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
                r.clus = (uint32_t)(e[20] | e[21] << 8) << 16 | (uint32_t)(e[26] | e[27] << 8);
                r.len = le32(e + 28); r.isdir = (e[11] & 0x10) != 0; r.found = 1; goto out;
            }
            lfn_ok = 0;
        }
        c = fat32_next(c);
    }
out:
    free(buf); return r;
}

/* resolve one file on the whole-disk node: 0 = found (r filled), 1 = error (message in err).
 * For an exFAT file without a FAT chain it also reads whether the allocation bitmap marks every
 * cluster of the file used (bitmap_ok 1 / 0; -1 = not applicable). Only `watch` uses that, as a
 * change from its first reading (not verified on a camera-formatted exFAT card yet). */
struct res { int fat32; uint64_t lba, len, sectors; uint32_t extents, c0, ncl, volid; int bitmap_ok; };
static int resolve_core(const char *dev, const char *path, struct res *out, char *err, size_t errn)
{
    uint8_t b[512]; char p[512], *tok, *save = 0; int fat32 = 0;
    uint32_t c0, root, ncl, i, c, extents = 0; uint64_t len; int nochain = 0;
    memset(out, 0, sizeof *out); out->bitmap_ok = -1;
    if (open_raw(dev)) { snprintf(err, errn, "cannot open %s", dev); return 1; }
    if (rd(0, b, 512)) { snprintf(err, errn, "read error"); return 1; }
    if (memcmp(b + 3, "EXFAT   ", 8) && memcmp(b + 82, "FAT32   ", 8)) {        /* not a VBR: MBR */
        uint32_t s = le32(b + 446 + 8);
        if (b[510] != 0x55 || b[511] != 0xAA || !b[446 + 4] || !s) { snprintf(err, errn, "no MBR partition 1"); return 1; }
        pbase = (uint64_t)s * 512;
        if (rd(0, b, 512)) { snprintf(err, errn, "read error"); return 1; }
    }
    if (!memcmp(b + 3, "EXFAT   ", 8)) {
        fat_off = le32(b + 80); heap_off = le32(b + 88); nclus = le32(b + 92); c0 = le32(b + 96);
        bps = 1u << b[108]; spc_bytes = bps << b[109];
        out->volid = le32(b + 100);                  /* VolumeSerialNumber */
    } else if (!memcmp(b + 82, "FAT32   ", 8) && b[510] == 0x55 && b[511] == 0xAA) {
        uint32_t rsc = b[14] | b[15] << 8, nf = b[16], sf = le32(b + 36), tot = le32(b + 32);
        out->volid = le32(b + 67);                   /* BS_VolID */
        fat32 = 1; bps = b[11] | b[12] << 8; spc_bytes = bps * b[13];
        fat_off = rsc; heap_off = rsc + nf * sf; c0 = le32(b + 44);
        nclus = b[13] ? (tot - heap_off) / b[13] : 0;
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
                struct ent32 e = lookup32(c0, tok);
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
    uint8_t h[512]; uint32_t hl, x1, x2;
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
        if (memcmp(h, "A5KLOVL01\0\0\0", 12)) { printf("hdr=absent kind=lovl lba=%u\n", lba); return 3; }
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
/* 1 = both files own exactly the session's extents, 0 = not (why filled) */
static uint32_t g_volid; static int g_volid_ok;  /* the session card's volume serial (first check) */
static int owned(const char *disk, const char *rel, uint64_t E, uint64_t ES, uint64_t L, uint64_t LS, char *why, size_t wn, uint32_t *volid)
{
    static const char *names[2] = { "EMUNAND.BIN", "SETTING.IMG" };
    static int base_bm[2] = { -2, -2 };
    uint64_t lb[2] = { E, L }, ls[2] = { ES, LS }; int k, ok = 1;
    proc_cmd("probe");                       /* our own short open of the disk is not a USB hand-over */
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
    proc_cmd("probe end");
    return ok;
}
static uint64_t mono_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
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
    fprintf(stderr, "usage: a5kstore find <part-dev> <path> | free <part-dev> | dump <dev> <lba> <nbytes> | dump-direct <dev> <lba> <nbytes> | hdr <file> <abs-lba> [<file-offset> <run-sectors>] | patch <ko> <abs-lba> [<lovl-lba> <start> <nsect>] | lovl <file> <abs-lba> <file-offset> <start> <nsect> | resolve <disk-dev> <path> | vhdr <dev> <abs-lba> emu <file-sectors> | vhdr <dev> <abs-lba> lovl <start> <nsect> | vimg <dev> <abs-lba> <src> <nsect> | fput <file> <file-offset> <src> <nbytes> | watch <disk-dev> <store-lba> <store-sectors> <image-lba> <image-sectors> [<card-dir>]\n");
    return 64;
}
