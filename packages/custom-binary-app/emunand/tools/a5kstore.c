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

#define NEED_SECT (8u + 131072u * 9u)
static int fd; static uint32_t bps, spc_bytes, fat_off, heap_off, nclus;
/* Used only by the launcher commands (resolve/vhdr/vimg): pbase = byte offset of the partition
 * inside a whole-disk device, direct = the device was opened O_DIRECT (reads must be aligned).
 * Both stay 0 for the original commands, whose behaviour is unchanged. */
static uint64_t pbase; static int direct;
static int rd_direct(uint64_t off, void *buf, size_t n);

static int rd(uint64_t off, void *buf, size_t n)
{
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
static int cmd_dump(const char *dev, uint64_t lba, uint64_t n)
{
    static uint8_t b[65536];
    if ((fd = open(dev, O_RDONLY)) < 0) { perror(dev); return 1; }
    while (n) { size_t k = n > sizeof b ? sizeof b : (size_t)n;
        if (rd(lba * 512, b, k)) { perror("read"); return 1; }
        if (write(1, b, k) != (ssize_t)k) return 1; lba += k / 512; n -= k; }
    return 0;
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

static int cmd_resolve(const char *dev, const char *path)
{
    uint8_t b[512]; char p[512], *tok; int fat32 = 0;
    uint32_t c0, ncl, i, c, extents = 0; uint64_t len; int nochain = 0, broken = 0;
    if (open_raw(dev)) return 1;
    if (rd(0, b, 512)) { fprintf(stderr, "read error\n"); return 1; }
    if (memcmp(b + 3, "EXFAT   ", 8) && memcmp(b + 82, "FAT32   ", 8)) {        /* not a VBR: MBR */
        uint32_t s = le32(b + 446 + 8);
        if (b[510] != 0x55 || b[511] != 0xAA || !b[446 + 4] || !s) { fprintf(stderr, "no MBR partition 1\n"); return 1; }
        pbase = (uint64_t)s * 512;
        if (rd(0, b, 512)) { fprintf(stderr, "read error\n"); return 1; }
    }
    if (!memcmp(b + 3, "EXFAT   ", 8)) {
        fat_off = le32(b + 80); heap_off = le32(b + 88); nclus = le32(b + 92); c0 = le32(b + 96);
        bps = 1u << b[108]; spc_bytes = bps << b[109];
    } else if (!memcmp(b + 82, "FAT32   ", 8) && b[510] == 0x55 && b[511] == 0xAA) {
        uint32_t rsc = b[14] | b[15] << 8, nf = b[16], sf = le32(b + 36), tot = le32(b + 32);
        fat32 = 1; bps = b[11] | b[12] << 8; spc_bytes = bps * b[13];
        fat_off = rsc; heap_off = rsc + nf * sf; c0 = le32(b + 44);
        nclus = b[13] ? (tot - heap_off) / b[13] : 0;
    } else { fprintf(stderr, "neither exFAT nor FAT32\n"); return 1; }
    if (bps != 512 || !spc_bytes || !nclus) { fprintf(stderr, "unsupported geometry (bps %u)\n", bps); return 1; }
    strncpy(p, path, sizeof p - 1); p[sizeof p - 1] = 0;
    len = 0;
    {
        int isdir = 1;
        for (tok = strtok(p, "/"); tok; tok = strtok(0, "/")) {
            if (!isdir) { fprintf(stderr, "not a directory before %s\n", tok); return 1; }
            if (fat32) {
                struct ent32 e = lookup32(c0, tok);
                if (!e.found) { fprintf(stderr, "%s: not found\n", tok); return 1; }
                c0 = e.clus; len = e.len; isdir = e.isdir; nochain = 0;
            } else {
                struct ent e = lookup(c0, nochain, len, tok);
                if (!e.found) { fprintf(stderr, "%s: not found\n", tok); return 1; }
                c0 = e.clus; len = e.len; isdir = e.isdir; nochain = e.nochain;
            }
        }
        if (isdir) { fprintf(stderr, "%s is a directory\n", path); return 1; }
    }
    if (!len || c0 < 2 || c0 >= nclus + 2) { fprintf(stderr, "empty file or bad first cluster\n"); return 1; }
    ncl = (uint32_t)((len + spc_bytes - 1) / spc_bytes);
    if (c0 + (uint64_t)ncl > (uint64_t)nclus + 2) { fprintf(stderr, "file runs past the cluster heap\n"); return 1; }
    for (i = 1, c = c0, extents = 1; i < ncl && !nochain; i++) {
        uint32_t n = fat32 ? fat32_next(c) : fat_next(c);
        if (n < 2 || n >= nclus + 2) { fprintf(stderr, "bad FAT link %u after cluster %u\n", n, c); broken = 1; break; }
        if (n != c + 1) extents++;
        c = n;
    }
    if (broken) return 1;
    printf("fs=%s part_lba=%llu lba=%llu bytes=%llu sectors=%llu contiguous=%d extents=%u\n",
           fat32 ? "fat32" : "exfat", (unsigned long long)(pbase / 512),
           (unsigned long long)((pbase + clus_off(c0)) / 512), (unsigned long long)len,
           (unsigned long long)(len / 512), extents == 1, extents);
    return extents == 1 ? 0 : 2;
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

int main(int c, char **v)
{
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
    if (c == 5 && !strcmp(v[1], "dump"))  return cmd_dump(v[2], strtoull(v[3], 0, 0), strtoull(v[4], 0, 0));
    if (c == 3 && !strcmp(v[1], "free"))  return cmd_free(v[2]);
    if ((c == 4 || c == 6) && !strcmp(v[1], "hdr"))
        return cmd_hdr(v[2], (uint32_t)strtoul(v[3], 0, 0), c == 6 ? strtoull(v[4], 0, 0) : 0, c == 6 ? (uint32_t)strtoul(v[5], 0, 0) : 0);
    if (c == 4 && !strcmp(v[1], "patch")) return cmd_patch(v[2], (uint32_t)strtoul(v[3], 0, 0), 0, 0, 0, 0);
    if (c == 7 && !strcmp(v[1], "patch"))
        return cmd_patch(v[2], (uint32_t)strtoul(v[3], 0, 0), 1, (uint32_t)strtoul(v[4], 0, 0), (uint32_t)strtoul(v[5], 0, 0), (uint32_t)strtoul(v[6], 0, 0));
    if (c == 7 && !strcmp(v[1], "lovl"))
        return cmd_lovl(v[2], (uint32_t)strtoul(v[3], 0, 0), strtoull(v[4], 0, 0), (uint32_t)strtoul(v[5], 0, 0), (uint32_t)strtoul(v[6], 0, 0));
    fprintf(stderr, "usage: a5kstore find <part-dev> <path> | free <part-dev> | dump <dev> <lba> <nbytes> | hdr <file> <abs-lba> [<file-offset> <run-sectors>] | patch <ko> <abs-lba> [<lovl-lba> <start> <nsect>] | lovl <file> <abs-lba> <file-offset> <start> <nsect> | resolve <disk-dev> <path> | vhdr <dev> <abs-lba> emu <file-sectors> | vhdr <dev> <abs-lba> lovl <start> <nsect> | vimg <dev> <abs-lba> <src> <nsect> | fput <file> <file-offset> <src> <nbytes>\n");
    return 64;
}
