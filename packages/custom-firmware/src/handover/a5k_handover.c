/* a5k_handover -- EMULATOR PROTOTYPE, not for the camera (docs/RE/boot/0033).
 *
 * RAM-only handover from a running stock system to a fresh stock kernel that starts neither
 * bootin.elf nor im.elf. A stock switch-off is a suspend with DDR in self-refresh, and the
 * switch-on jumps to the resume code in DDR. This module
 *   1. reads /system/vmlinux.bin, /system/initrd.img and /proc/cmdline into lowmem pages,
 *   2. edits the copies (same size): init looks for its "dmode" file in the ramdisk instead of
 *      /setting and mounts every vfat partition read-only; the program/erase/mark leaves of lld.ko
 *      return an error; a5k_early.ko is loaded before nand.ko; a start script runs last,
 *   3. at the next suspend (syscore hook) replaces the first two words of cxd90014_cpu_resume
 *      in RAM by a jump to a stub that copies the pages into place and enters the new kernel.
 * Nothing is written to a file, NAND, /setting, env or Backup by this module. A switch-off that
 * is not resumed HOT (sus_error, battery out) never reaches the stub: the camera boots stock.
 */
typedef unsigned int u32;
typedef unsigned long ulong;

extern ulong kallsyms_lookup_name(const char *name);
extern int printk(const char *fmt, ...);
extern void *filp_open(const char *name, int flags, int mode);
extern int filp_close(void *f, void *id);
extern int kernel_read(void *f, long long off, char *buf, ulong n);
extern ulong __get_free_pages(u32 gfp, u32 order);
extern void free_pages(ulong a, u32 order);

#include "../../../custom-binary-app/emunand/a5k_nohot.h"

#define GFP_KERNEL 0xd0u
#define PG         4096u
#define V2P(v)     ((u32)(v) + 0x40000000u)
#define KERN_PA    0x80038000u
#define KERN_LEN   3478912u            /* vmlinux.bin of firmware 1.10 */
#define INRD_PA    0x80428000u
#define INRD_LEN   4076544u            /* initrd.img of firmware 1.10 */
#define KEMCO_PA   0x80033000u
#define NPG(n)     (((n) + PG - 1) / PG)
#define NPAGES     (NPG(KERN_LEN) + NPG(INRD_LEN) + 1)

extern const char ho_stub[], ho_stub_end[], ho_stub_list[], ho_stub_n[], ho_stub_flush[], ho_stub_sus[];

struct ent { u32 src, dst; };
struct ops { void *next, *prev; int (*suspend)(void); void (*resume)(void); void (*shutdown)(void); };

/* Files added to the ramdisk copy: free inodes, free blocks 3763..3979 (1 KiB).
 * The launcher's two seed files (custom-firmware/docs/CARD_START.md) are read from the card while
 * stock still powers it, held in the ramdisk copy, and checked there against REPLACE.MD5. */
#ifndef SEED_DIR
#define SEED_DIR   "/android/mnt/sdcard/A5K/"
#endif
#define SEED_MAX   (120u * 1024)
extern char ho_early[], ho_early_end[], ho_script[], ho_script_end[];
#define FS_BMAP    (18u * 1024)
#define FS_IMAP    (19u * 1024)
#define FS_INODE(n) ((20u + ((n) - 1) / 8) * 1024 + ((n) - 1) % 8 * 128)
#define FS_SBIN    (3669u * 1024)      /* directory block of /sbin */
#define FS_FREE    3763u

/* Word edits, each applied only if the stock word is there. Offsets are image offsets of
 * /kmod/lld.ko (ext2 blocks 570..581, 583..) and /kmod/nand.ko (631..642, 644..). */
struct word { u32 off, old, new; };
#define LLD(t)  ((t) + 0x34 + ((t) + 0x34 < 0x3000 ? 570u : 571u) * 1024)
#define NAND(t) ((t) + 0x34 + ((t) + 0x34 < 0x3000 ? 631u : 632u) * 1024)
/* A program/erase/mark leaf: keep "mov ip, sp; push {..}" (the emuNAND guard identifies the leaf
 * by them), then return -0x20001, the code Sony's own unsupported leaves return: MUMIN treats it
 * as fatal, with no retry, no block retirement and no erase. Nothing reaches the hardware. */
#define SINK(t, push, w3) \
    { LLD(t), 0xe1a0c00du, 0xe1a0c00du }, { LLD((t) + 4), push, push }, \
    { LLD((t) + 8), 0xe24cb004u, 0xe3e00802u },          /* mvn r0, #0x20000 */ \
    { LLD((t) + 12), w3, 0xe89da000u | ((push) & 0xfffu) } /* ldm sp, {.., sp, pc} */
static const struct word EDIT[] = {
    SINK(0x5260, 0xe92dddf0u, 0xe24dd008u),    /* mumin_devif_write_pages_in_pblk */
    SINK(0x5320, 0xe92ddff0u, 0xe24dd02cu),    /* mumin_devif_write_pages_in_pblkgroup */
    SINK(0x09e8, 0xe92dd818u, 0xe2504000u),    /* mumin_devif_erase_pblk */
    SINK(0x0a40, 0xe92dd9f0u, 0xe24dd014u),    /* mumin_devif_erase_pblkgroup */
    SINK(0x4aa4, 0xe92dd9f8u, 0xe3500000u),    /* mumin_devif_write_extra_of_page */
    SINK(0x2424, 0xe92dd9f8u, 0xe3500000u),    /* mumin_devif_dbg_write_raw_page */
    SINK(0x4d40, 0xe92dd878u, 0xe3500000u),    /* mumin_devif_mark_bad_pblk */
    SINK(0x4dd0, 0xe92dddf0u, 0xe24dd010u),    /* mumin_devif_mark_bad_pblkgroup */
    SINK(0x18b8, 0xe92ddff0u, 0xe24dd02cu),    /* mumin_devif_ldec_write */
    SINK(0x3918, 0xe92dd9f8u, 0xe59b6004u),    /* PNAND_WritePage */
    SINK(0x38c8, 0xe92dd830u, 0xe1a04000u),    /* PNAND_ErasePBlock */
    SINK(0x8220, 0xe92ddff0u, 0xe24dd01cu),    /* boss_hw_nandc_WritePage (controller, no ARM7) */
    SINK(0x8568, 0xe92dd878u, 0xe1a06000u),    /* boss_hw_nandc_ErasePBlock */
    /* boss_hw_arm7_comm_set_firmware_api_param: the one place that writes the ARM7 command word.
     * The two NULL checks give way to "stop on a mutating command" (1 2 3 8 9 10 11 12 17). */
    { LLD(0x5ef0), 0xe1a05000u, 0xe1a05000u }, /* mov  r5, r0          command */
    { LLD(0x5efc), 0x1a000007u, 0xe3011f0eu }, /* movw r1, #0x1f0e */
    { LLD(0x5f00), 0xe59f10dcu, 0xe3401002u }, /* movt r1, #2 */
    { LLD(0x5f04), 0xe3002326u, 0xe1a01531u }, /* lsr  r1, r1, r5 */
    { LLD(0x5f08), 0xe59f00d8u, 0xe3110001u }, /* tst  r1, #1 */
    { LLD(0x5f0c), 0xe1a03004u, 0xea000000u }, /* b    5f14            over a relocated word */
    { LLD(0x5f14), 0xe59f00c8u, 0x0a00000au }, /* beq  5f44            allowed: go on */
    { LLD(0x5f18), 0xe3001326u, 0xe59f00c8u }, /* ldr  r0, =format */
    { LLD(0x5f1c), 0xea000007u, 0xe59f10c0u }, /* ldr  r1, =file */
    { LLD(0x5f20), 0xe3530000u, 0xe3002326u }, /* movw r2, #806 */
    { LLD(0x5f24), 0x1a000006u, 0xe1a03005u }, /* mov  r3, r5 */
    { LLD(0x5f28), 0xe59f10b4u, 0xe1a00000u },
    { LLD(0x5f2c), 0xe3002327u, 0xe1a00000u },
    { LLD(0x5f30), 0xe59f00b0u, 0xe1a00000u }, /* then the stock printk and __bug */
    /* mumin_refresh, called only after a compressed read whose ECC was corrected: do nothing and say
     * "done". The data is good; Sony's version returns an error for a read-only FTL and for some
     * unaligned ranges, and the read then fails. */
    { NAND(0x3dd8), 0xe1a0c00du, 0xe3a00000u }, /* mov r0, #0 */
    { NAND(0x3ddc), 0xe92dd9f0u, 0xe12fff1eu }, /* bx  lr */
    /* init: a sixth early driver, /sbin/a5k.ko, between lld.ko and nand.ko. The row it pushes
     * nand.ko into belongs to the /usr/kmod table, which the kernel-only path never uses. */
    { 0x396f24u, 0x2105489bu, 0x2106489bu },   /* movs r1, #6 */
    { 0x398e0cu, 0x0000a7fbu, 0x00009edcu },
    { 0x398e10u, 0x00009dd1u, 0x00009dd1u },
    { 0x398e14u, 0x0000a809u, 0x0000a7fbu },
    { 0x398e18u, 0x00009dd1u, 0x00009dd1u },
};

/* insmod a5k_handover.ko check=1: the start script stops at "replace.sh --check", then restarts */
static u32 check;
extern const char param_ops_uint[];
struct param { const char *name; const void *ops; unsigned short perm, flags; void *arg; };
static const struct param check_param __attribute__((used, section("__param"), aligned(4))) =
    { "check", param_ops_uint, 0, 0, &check };

static struct ent *list;               /* order-2 block: up to 2048 entries */
static u32 nlist, stub_pa;
static ulong rejects;                  /* pages inside a destination range, chained */
static volatile u32 *entry;            /* cxd90014_cpu_resume */
static volatile u32 *pmstate, *ssboot;
static u32 saved[2];

static int in_dest(u32 pa, u32 len)
{
    u32 e = pa + len;
    return (pa < KERN_PA + KERN_LEN + PG && e > KEMCO_PA) || (pa < INRD_PA + INRD_LEN + PG && e > INRD_PA);
}

static ulong get(u32 order)            /* pages whose PA is outside every destination */
{
    for (;;) {
        ulong a = __get_free_pages(GFP_KERNEL, order);
        if (!a) return 0;
        if (!in_dest(V2P(a), PG << order)) return a;
        *(ulong *)a = rejects; *(u32 *)(a + 4) = order; rejects = a;
    }
}

static void drop_rejects(void)
{
    while (rejects) { ulong a = rejects; rejects = *(ulong *)a; free_pages(a, *(u32 *)(a + 4)); }
}

static void drop_all(void)
{
    u32 i;
    drop_rejects();
    for (i = 0; i < nlist; i++) free_pages(list[i].src - 0x40000000u, 0);
    if (list) free_pages((ulong)list, 2);
    if (stub_pa) free_pages(stub_pa - 0x40000000u, 0);
    list = 0; nlist = 0; stub_pa = 0;
}

static int load(const char *path, u32 len, u32 dst)
{
    void *f = filp_open(path, 0, 0);
    u32 off; char extra; int rc = 0;
    if ((ulong)f >= (ulong)-4095) return -2;
    for (off = 0; off < len && !rc; off += PG) {
        u32 n = len - off < PG ? len - off : PG, i;
        ulong a = get(0);
        if (!a) { rc = -12; break; }
        list[nlist].src = V2P(a); list[nlist].dst = dst + off; nlist++;
        for (i = 0; i < PG / 4; i++) ((u32 *)a)[i] = 0;
        if (kernel_read(f, off, (char *)a, n) != (int)n) rc = -5;
    }
    if (!rc && kernel_read(f, len, &extra, 1) != 0) rc = -22;       /* longer than expected */
    filp_close(f, 0);
    return rc;
}

/* byte `off` of the loaded file whose first list entry is `first` */
static unsigned char *at(u32 first, u32 off)
{
    return (unsigned char *)(ulong)(list[first + off / PG].src - 0x40000000u) + off % PG;
}

/* same-length replace of every match; optional 4-byte context in front. Returns the match count. */
static u32 patch(u32 first, u32 len, const char *old, const char *new, u32 n)
{
    u32 o, i, hits = 0;
    for (o = 0; o + n <= len; o++) {
        if (*at(first, o) != (unsigned char)old[0]) continue;
        for (i = 1; i < n && *at(first, o + i) == (unsigned char)old[i]; i++) ;
        if (i < n) continue;
        for (i = 0; i < n; i++) *at(first, o + i) = new[i];
        hits++;
    }
    return hits;
}

static void put32(u32 first, u32 o, u32 v) { *(u32 *)at(first, o) = v; }
static u32 get32(u32 first, u32 o) { return *(u32 *)at(first, o); }

/* 0 = every stock word was there and every edit is in; all are checked before any is made */
static int edit_words(u32 first)
{
    u32 i, bad = 0;
    for (i = 0; i < sizeof(EDIT) / sizeof(EDIT[0]); i++)
        if (get32(first, EDIT[i].off) != EDIT[i].old) {
            printk("a5k_handover: word %06x is %08x\n", EDIT[i].off, get32(first, EDIT[i].off)); bad++;
        }
    for (i = 0; !bad && i < sizeof(EDIT) / sizeof(EDIT[0]); i++) put32(first, EDIT[i].off, EDIT[i].new);
    return bad;
}

static int take_block(u32 first, u32 b)                /* mark a free block used */
{
    unsigned char *m = at(first, FS_BMAP + (b - 1) / 8), bit = 1u << (b - 1) % 8;
    u32 i;
    if (b >= 3980 || (*m & bit)) return 0;
    *m |= bit;
    for (i = 0; i < 1024; i += 4) put32(first, b * 1024 + i, 0);
    return 1;
}

/* regular file `ino` (mode 0555, root) in blocks blk.., from memory or from the open file f;
 * returns the next free block, 0 = refused */
static u32 add_file(u32 first, u32 ino, u32 blk, const char *data, void *f, u32 len)
{
    u32 n = (len + 1023) / 1024, i, j, k, t = FS_INODE(ino), ind = 0;
    unsigned char *dst;
    if (!len || n > 12 + 256 || get32(first, t) || (*at(first, FS_IMAP + (ino - 1) / 8) >> (ino - 1) % 8 & 1)) return 0;
    *at(first, FS_IMAP + (ino - 1) / 8) |= 1u << (ino - 1) % 8;
    put32(first, t, 0x816du);                          /* S_IFREG | 0555, uid 0 */
    put32(first, t + 4, len);
    put32(first, t + 24, 1u << 16);                    /* gid 0, one link */
    put32(first, t + 28, (n + (n > 12)) * 2);          /* 512-byte sectors */
    for (i = 0; i < n; i++) {
        if (i == 12) {
            if (!take_block(first, ind = blk++)) return 0;
            put32(first, t + 40 + 48, ind);
        }
        if (!take_block(first, blk)) return 0;
        put32(first, i < 12 ? t + 40 + 4 * i : ind * 1024 + 4 * (i - 12), blk);
        /* a block never crosses a page */
        dst = at(first, blk++ * 1024);
        k = len - i * 1024 < 1024 ? len - i * 1024 : 1024;
        if (f) { if (kernel_read(f, i * 1024, (char *)dst, k) != (int)k) return 0; }
        else for (j = 0; j < k; j++) dst[j] = data[i * 1024 + j];
    }
    return blk;
}

static u32 rol(u32 x, u32 n) { return x << n | x >> (32 - n); }

static void md5_block(u32 h[4], const u32 *m)
{
    static const unsigned char S[16] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };
    static const u32 K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391 };
    u32 a = h[0], b = h[1], c = h[2], d = h[3], i, f, g, t;
    for (i = 0; i < 64; i++) {
        if (i < 16)      { f = (b & c) | (~b & d); g = i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
        else if (i < 48) { f = b ^ c ^ d;          g = (3 * i + 5) & 15; }
        else             { f = c ^ (b | ~d);       g = (7 * i) & 15; }
        t = d; d = c; c = b;
        b += rol(a + f + K[i] + m[g], S[i / 16 * 4 + i % 4]);
        a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
}

static unsigned char seed_buf[1024], seed_sums[1024];

static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

/* md5 of file `ino` as it now stands in the ramdisk copy == the one "sum  name" line of REPLACE.MD5 */
static int seed_ok(u32 first, u32 ino, const char *name)
{
    u32 h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 }, m[16], t = FS_INODE(ino);
    u32 len = get32(first, t + 4), end = (len + 9 + 63) / 64 * 64, o, b, i, j, found = 0;
    for (o = 0; o < end; o++) {
        if (o < len) {
            i = o / 1024;
            b = get32(first, i < 12 ? t + 40 + 4 * i : get32(first, t + 88) * 1024 + 4 * (i - 12));
            ((unsigned char *)m)[o % 64] = *at(first, b * 1024 + o % 1024);
        } else ((unsigned char *)m)[o % 64] = o == len ? 0x80 : 0;
        if (o + 1 == end) { m[14] = len << 3; m[15] = 0; }
        if (o % 64 == 63) md5_block(h, m);
    }
    for (i = 0; seed_sums[i]; i = j + 1) {
        for (j = i; seed_sums[j] && seed_sums[j] != '\n'; j++) ;
        if (j < i + 35) return 0;
        for (o = 0; name[o] && seed_sums[i + 34 + o] == name[o]; o++) ;
        if (!name[o] && i + 34 + o == j) {
            for (o = 0; o < 16; o++)
                if (hex(seed_sums[i + 2 * o]) << 4 != (((unsigned char *)h)[o] & 0xf0) ||
                    hex(seed_sums[i + 2 * o + 1]) != (((unsigned char *)h)[o] & 15)) return 0;
            found++;
        }
        if (!seed_sums[j]) break;
    }
    return found == 1;
}

static u32 add_seed(u32 first, u32 ino, u32 blk, const char *path, const char *name)
{
    void *f = filp_open(path, 0, 0);
    u32 n = 0; int k = -2;
    if ((ulong)f < (ulong)-4095) {
        while (n < SEED_MAX && (k = kernel_read(f, n, (char *)seed_buf, sizeof seed_buf)) > 0) n += k;
        blk = !k ? add_file(first, ino, blk, 0, f, n) : 0;
        filp_close(f, 0);
    } else blk = 0;
    if (blk && !seed_ok(first, ino, name)) { blk = 0; k = -74; }
    if (!blk) printk("a5k_handover: %s missing or wrong (%u, %d)\n", path, n, k);
    return blk;
}

static int read_sums(void)
{
    void *f = filp_open(SEED_DIR "REPLACE.MD5", 0, 0);
    int k = -2;
    if ((ulong)f < (ulong)-4095) {
        k = kernel_read(f, 0, (char *)seed_sums, sizeof seed_sums - 1);
        filp_close(f, 0);
    }
    if (k <= 0) printk("a5k_handover: " SEED_DIR "REPLACE.MD5 missing (%d)\n", k);
    return k > 0;
}

static u32 add_name(u32 first, u32 d, u32 ino, const char *name, int last)
{
    u32 n = 0, rec;
    while (name[n]) { *at(first, d + 8 + n) = name[n]; n++; }
    rec = last ? FS_SBIN + 1024 - d : (8 + n + 3) & ~3u;
    put32(first, d, ino); put32(first, d + 4, 1u << 24 | n << 16 | rec);
    return d + rec;
}

static int add_files(u32 first)
{
    u32 b, d = FS_SBIN + 36, i;                        /* last entry: "dosfsck", to the block end */
    if (get32(first, d) != 552 || get32(first, d + 4) != (1u << 24 | 7u << 16 | 988) || !read_sums()) return -1;
    if (check) for (i = 0; i < 7; i++) ho_script[5 + i] = "--check"[i];             /* "ARGS=       " */
    b = add_file(first, 554, FS_FREE, ho_early, 0, ho_early_end - ho_early);
    if (b) b = add_file(first, 555, b, ho_script, 0, ho_script_end - ho_script);
    if (b) b = add_seed(first, 556, b, SEED_DIR "A5KBOOT", "A5KBOOT");
    if (b) b = add_seed(first, 557, b, SEED_DIR "REPLACE.SH", "REPLACE.SH");
    if (!b) return -1;
    put32(first, d + 4, 1u << 24 | 7u << 16 | 16);
    d = add_name(first, d + 16, 554, "a5k.ko", 0);
    d = add_name(first, d, 555, "a5k", 0);
    d = add_name(first, d, 556, "a5kboot", 0);
    add_name(first, d, 557, "replace.sh", 1);
    return 0;
}

static int ho_suspend(void)
{
    if (*pmstate == 4 || *ssboot == 2) {   /* a snapshot would be written to NAND: stay out */
        printk("a5k_handover: snapshot suspend, not armed\n");
        return 0;
    }
    saved[0] = entry[0]; saved[1] = entry[1];
    entry[1] = stub_pa;
    entry[0] = 0xe51ff004u;                /* ldr pc, [pc, #-4] */
    __asm__ __volatile__("dsb" ::: "memory");
    return 0;
}

static void ho_resume(void)                /* suspend aborted before power-off */
{
    if (entry[0] == 0xe51ff004u) { entry[0] = saved[0]; entry[1] = saved[1]; }
    __asm__ __volatile__("dsb" ::: "memory");
}

static struct ops ho_ops = { 0, 0, ho_suspend, ho_resume, 0 };

int init_module(void)
{
    struct nohot_id id;
    u32 kfirst, ifirst, i, n1, n2, n3, n4, w;
    ulong flush = kallsyms_lookup_name("v7_flush_kern_cache_all"), a;
    u32 *image = (u32 *)kallsyms_lookup_name("cxd_create_warmbootimage");
    char *cmd; void *f; int rc = -22, bad = nohot_identify(&id);

    if (bad || !flush || !image) { printk("a5k_handover: REFUSED identity %#x\n", bad); return -22; }
    entry = (volatile u32 *)id.resume;
    /* cxd_create_warmbootimage: "ldr r7,[pc,#704]; .. ldr r3,[r7]; cmp r3,#4" = suspend state */
    if (image[4] != 0xe59f72c0u || image[6] != 0xe5973000u || image[7] != 0xe3530004u ||
        entry[0] != 0xe321f0d3u || (entry[1] >> 24) != 0xebu) {
        printk("a5k_handover: REFUSED kernel code\n"); return -22;
    }
    pmstate = (volatile u32 *)(ulong)image[(0x10 + 8 + 704) / 4];
    ssboot = (volatile u32 *)(id.resume - 0x2c);

    list = (struct ent *)get(2);
    a = get(0);
    if (!list || !a) { rc = -12; goto fail; }
    stub_pa = V2P(a);

    kfirst = 0;
    if ((rc = load("/system/vmlinux.bin", KERN_LEN, KERN_PA))) goto fail;
    ifirst = nlist;
    if ((rc = load("/system/initrd.img", INRD_LEN, INRD_PA))) goto fail;
    rc = -22;
    w = V2P(id.resume) - KERN_PA;
    if (*(u32 *)at(kfirst, w) != 0xe321f0d3u) goto fail;    /* file is the running kernel */
    /* cxd90014_pm_setup stores 1, not 0, in pm.sus_error: no HOT resume from the first boot on */
    w = V2P(id.setup) - KERN_PA + 0x78;
    if (get32(kfirst, w) != 0xe3a01000u) goto fail;
    put32(kfirst, w, 0xe3a01001u);
    n1 = patch(ifirst, INRD_LEN, "/setting/mode/dmode", "/initrd/version.txt", 20);
    /* mount table rows {.., "vfat", flags}; the bare flags literal in the dosfsck test stays, so
     * a read-only row also skips dosfsck -Y */
    n2 = patch(ifirst, INRD_LEN, "\x83\x9e\x00\x00\x90\x04\xed\xc0", "\x83\x9e\x00\x00\x91\x04\xed\xc0", 8);
    /* init's last command: the start script; if it fails, restart (to stock) */
    n3 = patch(ifirst, INRD_LEN, "sleep 1; umount /initrd;freeramdisk /dev/ram0;while true;do ",
                                 "/bin/ash /initrd/sbin/a5k||busybox reboot -f;while true;do   ", 60);
    n4 = patch(ifirst, INRD_LEN, "/sbin/dosfsck -Y %s", "/sbin/a5k.ko\0-Y %s", 19);
    if (n1 != 1 || n2 != 12 || n3 != 1 || n4 != 1 || edit_words(ifirst) || add_files(ifirst)) {
        printk("a5k_handover: REFUSED initrd edits %u %u %u %u\n", n1, n2, n3, n4); goto fail;
    }

    if (!(a = get(0))) { rc = -12; goto fail; }
    cmd = (char *)a;
    for (i = 0; i < PG; i++) cmd[i] = 0;
    list[nlist].src = V2P(a); list[nlist].dst = KEMCO_PA; nlist++;
    f = filp_open("/proc/cmdline", 0, 0);
    if ((ulong)f >= (ulong)-4095) goto fail;
    i = kernel_read(f, 0, cmd + 5, PG - 6);
    filp_close(f, 0);
    if ((int)i < 100 || i >= PG - 6) goto fail;
    cmd[0] = 'k'; cmd[1] = 'e'; cmd[2] = 'm'; cmd[3] = 'c'; cmd[4] = 'o';
    drop_rejects();

    a = stub_pa - 0x40000000u;
    for (i = 0; i < (u32)(ho_stub_end - ho_stub); i++) ((char *)a)[i] = ho_stub[i];
    *(u32 *)(a + (ho_stub_list - ho_stub)) = V2P(list);
    *(u32 *)(a + (ho_stub_n - ho_stub)) = nlist;
    *(u32 *)(a + (ho_stub_flush - ho_stub)) = V2P(flush);
    *(u32 *)(a + (ho_stub_sus - ho_stub)) = id.pa;
    __asm__ __volatile__("dsb" ::: "memory");
    ((void (*)(struct ops *))id.syscore)(&ho_ops);
    printk("a5k_handover: ARMED %u pages, list %08x stub %08x, entry %08x, pmstate %u ssboot %u\n",
           nlist, V2P(list), stub_pa, V2P(id.resume), *pmstate, *ssboot);
    if (check) printk("a5k_handover: check only\n");
    return 0;
fail:
    printk("a5k_handover: not armed (%d)\n", rc);
    drop_all();
    return rc;
}
