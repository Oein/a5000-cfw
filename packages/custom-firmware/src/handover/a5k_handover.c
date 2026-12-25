/* a5k_handover -- EMULATOR PROTOTYPE, not for the camera (docs/RE/boot/0033).
 *
 * RAM-only handover from a running stock system to a fresh stock kernel that starts neither
 * bootin.elf nor im.elf. A stock switch-off is a suspend with DDR in self-refresh, and the
 * switch-on jumps to the resume code in DDR. This module
 *   1. reads /system/vmlinux.bin, /system/initrd.img and /proc/cmdline into lowmem pages,
 *   2. edits the initrd copy (same-length edits only): init looks for its "dmode" file in the
 *      ramdisk instead of /setting, and mounts every vfat partition read-only,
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

extern const char ho_stub[], ho_stub_end[], ho_stub_list[], ho_stub_n[], ho_stub_flush[];

struct ent { u32 src, dst; };
struct ops { void *next, *prev; int (*suspend)(void); void (*resume)(void); void (*shutdown)(void); };

#ifdef HO_AUTORUN
/* /sbin/dosfsck in initrd.img: ext2 blocks 3697.. of 1 KiB, the first 12 contiguous. No row is
 * mounted read-write any more, so init never runs it; its bytes carry the start script. */
#define DOSFSCK 0x39c400u
static const char autorun[] =
    "mount -t tmpfs -o size=16m tmpfs /tmp\n"
    "mount -t tmpfs -o size=16m tmpfs /android\n"
    "echo handover autorun > /tmp/handover.log\n"
    "exit 0\n";
#endif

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
    u32 kfirst, ifirst, i, n1, n2, n3, w;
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
    n1 = patch(ifirst, INRD_LEN, "/setting/mode/dmode", "/initrd/version.txt", 20);
    /* mount table rows {.., "vfat", flags}; the bare flags literal in the dosfsck test stays, so
     * a read-only row also skips dosfsck -Y */
    n2 = patch(ifirst, INRD_LEN, "\x83\x9e\x00\x00\x90\x04\xed\xc0", "\x83\x9e\x00\x00\x91\x04\xed\xc0", 8);
#ifdef HO_AUTORUN
    /* init's last command: run the script that replaced dosfsck, then the stock shell loop */
    n3 = patch(ifirst, INRD_LEN, "umount /initrd;freeramdisk /dev/ram0;while true;do ",
                                 "/bin/ash /initrd/sbin/dosfsck;          while :;do ", 51) == 1
         && *(u32 *)at(ifirst, DOSFSCK) == 0x464c457fu;          /* "\x7fELF" */
    if (n3) for (i = 0; i < sizeof(autorun) - 1; i++) *at(ifirst, DOSFSCK + i) = autorun[i];
#else
    n3 = 1;
#endif
    if (n1 != 1 || n2 != 12 || !n3) { printk("a5k_handover: REFUSED initrd edits %u %u %u\n", n1, n2, n3); goto fail; }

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
    __asm__ __volatile__("dsb" ::: "memory");
    ((void (*)(struct ops *))id.syscore)(&ho_ops);
    printk("a5k_handover: ARMED %u pages, list %08x stub %08x, entry %08x, pmstate %u ssboot %u\n",
           nlist, V2P(list), stub_pa, V2P(id.resume), *pmstate, *ssboot);
    return 0;
fail:
    printk("a5k_handover: not armed (%d)\n", rc);
    drop_all();
    return rc;
}
