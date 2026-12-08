/* a5k_nandguard — emuNAND NAND write-guard for the Sony a5000 (CXD90014).
 *
 * Two build modes (docs/RE/boot/0007):
 *   default         PROBE: resolves the choke points and prints their prologue,
 *                   patches nothing (toolchain / symbol-resolution proof).
 *   -DA5K_GUARD_SINK SINK (mechanism DIAGNOSTIC, NOT the production guard):
 *                   atomically patches the MUMIN device-interface write/erase
 *                   leaves to return 0 without issuing the ARM7 command.
 *                   Emulator result (0007 s4.4): this DOES drive the QEMU
 *                   oracle to zero physical writes/erases (the atomic
 *                   stop_machine patch + I-cache flush mechanism is proven),
 *                   and the flash is never touched (brick-safe; a reboot fully
 *                   recovers). BUT a faked write corrupts the FTL's in-RAM
 *                   logical->physical metadata: the guest gets I/O errors and
 *                   the FTL stays wedged even after rmmod (code is restored but
 *                   RAM state is not). CONCLUSION: the real guard must sit at
 *                   the BLOCK layer (muminblk_request) with CoW read-overlay so
 *                   the FTL below never sees a faked op. Keep this mode only to
 *                   demonstrate/measure the patch mechanism, never as a guard.
 *
 * Emulator-first (CLAUDE.md s1). Never load on hardware without the owner.
 *
 * Build: arm-linux-gnueabi, freestanding, ld -r with a5k_nandguard_mod.S.
 * Kernel: 3.0.27_nl-rt106, CONFIG_MODVERSIONS off (no __versions needed).
 */
typedef unsigned int u32;
typedef unsigned long ulong;

extern ulong kallsyms_lookup_name(const char *name);
extern int printk(const char *fmt, ...);

static const char *const TARGETS[] = {
    "muminblk_request",            /* block I/O choke point (req[0]!=0 = write) */
    "muminblk_ioctl",              /* pwrite/perase/lerase ioctls */
    "wbi_write",                   /* WBI (warm snapshot) partition write */
    "nand_ioc_pwrite_normal",      /* physical page program (ioctl bypass) */
    "PNAND_WritePage",             /* lld tripwire: physical write */
    "PNAND_ErasePBlock",           /* lld tripwire: physical erase */
    "mumin_devif_write_pages_in_pblk",
    "mumin_devif_erase_pblk",
    0
};

#ifdef A5K_GUARD_SINK

/* "mov r0,#0 ; bx lr" — return success, do nothing. */
#define INSN_MOV_R0_0   0xe3a00000u
#define INSN_BX_LR      0xe12fff1eu

/* The lld MUMIN device-interface write/erase ops (ARM7-IPC path). The FTL in
 * nand.ko calls these to program/erase; sinking them (return 0 = success)
 * stops every ARM7 write/erase command, which is exactly what the QEMU oracle
 * counts (do_write / erase_blk). PNAND_* is the separate direct-controller
 * path and is NOT what normal FTL writes use, so it is not enough. */
static const char *const SINK[] = {
    "mumin_devif_write_pages_in_pblk",
    "mumin_devif_write_pages_in_pblkgroup",
    "mumin_devif_write_lowerpages_in_pblk",
    "mumin_devif_write_lowerpages_in_pblkgroup",
    "mumin_devif_write_extra_of_page",
    "mumin_devif_write_extra_of_lowerpage",
    "mumin_devif_erase_pblk",
    "mumin_devif_erase_pblkgroup",
    "mumin_devif_dbg_write_raw_page",
    "PNAND_WritePage",
    "PNAND_ErasePBlock",
    0
};

extern int stop_machine(int (*fn)(void *), void *data, const void *cpus);

#define SINK_MAX 16
static u32 *g_addr[SINK_MAX];
static u32  g_save[SINK_MAX][2];   /* original first two words */
static int  g_n;
static void (*g_flush)(ulong start, ulong end);   /* v7_coherent_kern_range */

static int patch_cb(void *unused)
{
    int i;
    (void)unused;
    for (i = 0; i < g_n; i++) {
        g_save[i][0] = g_addr[i][0];
        g_save[i][1] = g_addr[i][1];
        g_addr[i][0] = INSN_MOV_R0_0;
        g_addr[i][1] = INSN_BX_LR;
        if (g_flush)
            g_flush((ulong)g_addr[i], (ulong)g_addr[i] + 8);
    }
    return 0;
}

static int unpatch_cb(void *unused)
{
    int i;
    (void)unused;
    for (i = 0; i < g_n; i++) {
        g_addr[i][0] = g_save[i][0];
        g_addr[i][1] = g_save[i][1];
        if (g_flush)
            g_flush((ulong)g_addr[i], (ulong)g_addr[i] + 8);
    }
    return 0;
}

int init_module(void)
{
    int i;
    printk("\na5k_nandguard: GUARD mode (sink physical write/erase)\n");
    g_flush = (void (*)(ulong, ulong))kallsyms_lookup_name("v7_coherent_kern_range");
    g_n = 0;
    for (i = 0; SINK[i] && g_n < SINK_MAX; i++) {
        ulong a = kallsyms_lookup_name(SINK[i]);
        u32 *p;
        if (!a) { printk("a5k_nandguard: %s not present, skip\n", SINK[i]); continue; }
        /* verify the standard ARM prologue before patching */
        p = (u32 *)(a & ~1UL);
        if (p[0] != 0xe1a0c00du) {
            printk("a5k_nandguard: %s prologue %08x unexpected, skip\n", SINK[i], p[0]);
            continue;
        }
        g_addr[g_n++] = p;
        printk("a5k_nandguard: will sink %s @ %08lx\n", SINK[i], a);
    }
    if (g_n == 0) { printk("a5k_nandguard: no targets, abort\n"); return -2; }
    stop_machine(patch_cb, 0, 0);
    printk("a5k_nandguard: active (physical NAND writes now blocked)\n");
    return 0;
}

void cleanup_module(void)
{
    stop_machine(unpatch_cb, 0, 0);
    printk("a5k_nandguard: restored, unloaded\n");
}

#elif defined(A5K_GUARD_COW)

/* Block-layer CoW guard -- EXPERIMENT (0007 s4.6: does NOT work, kept as the
 * proof). Emulator result: the hook runs to completion (trace step 8), the
 * oracle stays flat (writes ARE blocked) and READS complete fine -- but a WRITE
 * HANGS the request. Root cause: muminblk_request is registered into Sony's
 * udif_bdev framework, and write completion is COUPLED to mumin_ext_write_scts
 * (the udif dispatcher waits on a side effect of the real FTL write). Skipping
 * the FTL write at the block layer therefore never completes the request.
 * CONCLUSION (0007 s4.6): a correct write-guard must redirect at the FTL
 * physical-mapping layer -- let the FTL run and complete normally but target a
 * RAM/SD *page shadow* instead of NAND, and serve reads of shadowed pages from
 * it (hook both the write and the read physical leaves). Kept here as the
 * executable evidence for that finding; not a working guard.
 *
 * The hook fully REPLACES muminblk_request(q, req, outp) -- it reimplements the
 * function faithfully from the Ghidra decompile and calls the FTL helpers it
 * needs through kallsyms (all resolvable, exported or not). No trampoline / no
 * module_alloc is required, and page_address is inlined on this kernel so we do
 * not use it: after udif_bdev_map_rq the sg entry's +0xc holds the lowmem
 * kernel VA of the buffer (the FTL itself derives the bus address as
 * +0xc - 0x40000000, i.e. PAGE_OFFSET == 0x40000000, an identity lowmem map).
 *
 *   req[0]=write flag  req[2]=start sector  req[4]=sector count
 *   req[5]=struct scatterlist (stride 0x10: page_link@0, offset@4, length@8,
 *          dma_address@0xc set by map_rq)
 *   dev = **(int**)((char*)q+4); mutex at dev+0x3c; FTL ctx at dev+0x78.
 *
 * WRITE: map, copy every 512B sector into a RAM CoW store, unmap, return 0 with
 *        *outp=count -- the FTL write path is never called, so the FTL state
 *        stays consistent and the module is always rmmod-reversible (unlike the
 *        SINK diagnostic, 0007 s4.4). The NAND is never programmed -> oracle
 *        stays flat.
 * READ:  map, call mumin_ext_read_scts (real flash read), overlay any shadowed
 *        sectors from the CoW store, unmap -- so read-after-write is consistent
 *        within the session.
 */
typedef unsigned char u8;

/* Helpers resolved at runtime via kallsyms (works for non-exported symbols and
 * avoids insmod failing on an unresolved link-time symbol). */
static int   (*k_stop_machine)(int (*)(void *), void *, const void *);
static void *(*k_vmalloc)(ulong);
static void  (*k_vfree)(const void *);
static void  (*k_mutex_lock)(void *);
static void  (*k_mutex_unlock)(void *);
static void  (*k_sg_init_table)(void *, unsigned int);
static void  (*k_map_rq)(int *);
static void  (*k_unmap_rq)(int *);
static int   (*k_read_scts)(void *, int, int, int, u32 *, int *);

#define INSN_LDR_PC_M4  0xe51ff004u   /* ldr pc, [pc, #-4] */

static u32   *g_mbr;                  /* muminblk_request entry */
static u32    g_mbr_save[2];
static void (*g_flush)(ulong, ulong);
static int    g_dumped;
/* trace readable via QEMU monitor `x/8x <va>` after a hang (monitor stays up):
 * [0]=last step reached  [1]=w  [2]=sector  [3]=count
 * [4]=sg0.va  [5]=sg0.len  [6]=read ret  [7]=calls */
static volatile u32 g_trace[8];

/* --- CoW store: open-addressed hash, 512B sectors --- */
#define COW_N     8192u               /* ~4.2 MB incl. data */
#define SECT      512u
struct cow_slot { u32 used; u32 sector; };
static struct cow_slot *g_slot;       /* COW_N entries */
static u8              *g_data;        /* COW_N * 512 */
static u32              g_cow_count;

static u32 cow_find(u32 sector, int create)
{
    u32 h = (sector * 2654435761u) % COW_N;
    u32 i;
    for (i = 0; i < COW_N; i++) {
        u32 s = (h + i) % COW_N;
        if (g_slot[s].used && g_slot[s].sector == sector) return s;
        if (!g_slot[s].used) {
            if (!create) return COW_N;
            g_slot[s].used = 1; g_slot[s].sector = sector; g_cow_count++;
            return s;
        }
    }
    return COW_N;                     /* full */
}

static void mcpy(u8 *d, const u8 *s, u32 n) { while (n--) *d++ = *s++; }

/* number of sg segments spanning count*512 bytes (matches the decompile) */
static u32 sg_nseg(u8 *sg, u32 count)
{
    u32 total = count * SECT, n = 0;
    while (total) {
        u32 len = *(u32 *)(sg + n * 0x10 + 8);
        total -= (total < len) ? total : len;
        n++;
    }
    return n;
}

/* walk sg (post-map: buffer VA = +0xc), invoking cb(sector, va) per 512B sector */
static void walk_sg(int *req, void (*cb)(u32, u8 *))
{
    u32 sector = (u32)req[2];
    u32 count  = (u32)req[4];
    u8 *sg     = (u8 *)(ulong)req[5];
    u32 done   = 0;
    while (done < count) {
        u8 *va   = (u8 *)(ulong)(*(u32 *)(sg + 0xc));   /* dma_address == lowmem VA */
        u32 len  = *(u32 *)(sg + 8);
        u32 nsec = len / SECT, k;
        for (k = 0; k < nsec && done < count; k++, done++)
            cb(sector + done, va + k * SECT);
        sg += 0x10;
    }
}

static void cb_store(u32 sector, u8 *va)
{
    u32 s = cow_find(sector, 1);
    if (s < COW_N) mcpy(g_data + s * SECT, va, SECT);
}
static void cb_overlay(u32 sector, u8 *va)
{
    u32 s = cow_find(sector, 0);
    if (s < COW_N) mcpy(va, g_data + s * SECT, SECT);
}

int g_hook(int q, int *req, int *outp);   /* forward (must be global) */

int g_hook(int q, int *req, int *outp)
{
    int   *dev = *(int **)((char *)(ulong)q + 4);
    int    sector, count, ret = 0;
    char  *fctx;
    if (!dev) return -0x13;
    sector = req[2];
    count  = req[4];
    fctx   = (char *)dev + 0x78;
    g_trace[7]++; g_trace[1] = req[0]; g_trace[2] = sector; g_trace[3] = count;

    g_trace[0] = 1;
    k_mutex_lock((char *)dev + 0x3c);
    g_trace[0] = 2;
    k_sg_init_table((void *)(ulong)req[5], 0x80);
    g_trace[0] = 3;
    k_map_rq(req);
    g_trace[0] = 4;
    { u8 *sg = (u8 *)(ulong)req[5]; g_trace[4] = *(u32 *)(sg + 0xc); g_trace[5] = *(u32 *)(sg + 8); }

    if (req[0] == 0) {                 /* READ */
        u32 nseg = sg_nseg((u8 *)(ulong)req[5], (u32)count);
        int flag = 0;
        g_trace[0] = 5;
        ret = k_read_scts(fctx, *(int *)fctx, sector, count, &nseg, &flag);
        g_trace[0] = 6; g_trace[6] = (u32)ret;
        if (ret == 0) {
            if (g_cow_count) walk_sg(req, cb_overlay);
            *outp = count;
        }
    } else {                           /* WRITE: capture, never touch the FTL */
        g_trace[0] = 15;
        walk_sg(req, cb_store);
        g_trace[0] = 16;
        *outp = count;
        ret = 0;
    }

    k_unmap_rq(req);
    g_trace[0] = 7;
    k_mutex_unlock((char *)dev + 0x3c);
    g_trace[0] = 8;
    return ret;
}

static int patch_cb(void *u)
{
    (void)u;
    g_mbr[0] = INSN_LDR_PC_M4;
    g_mbr[1] = (u32)(ulong)g_hook;
    if (g_flush) g_flush((ulong)g_mbr, (ulong)g_mbr + 8);
    return 0;
}
static int unpatch_cb(void *u)
{
    (void)u;
    g_mbr[0] = g_mbr_save[0];
    g_mbr[1] = g_mbr_save[1];
    if (g_flush) g_flush((ulong)g_mbr, (ulong)g_mbr + 8);
    return 0;
}

int init_module(void)
{
    ulong a;
    u32 i;
    printk("\na5k_nandguard: COW mode (block-layer write-guard)\n");
    g_flush         = (void (*)(ulong, ulong))kallsyms_lookup_name("v7_coherent_kern_range");
    k_stop_machine  = (void *)kallsyms_lookup_name("stop_machine");
    k_vmalloc       = (void *)kallsyms_lookup_name("vmalloc");
    k_vfree         = (void *)kallsyms_lookup_name("vfree");
    k_mutex_lock    = (void *)kallsyms_lookup_name("_mutex_lock");
    k_mutex_unlock  = (void *)kallsyms_lookup_name("_mutex_unlock");
    k_sg_init_table = (void *)kallsyms_lookup_name("sg_init_table");
    k_map_rq        = (void *)kallsyms_lookup_name("udif_bdev_map_rq");
    k_unmap_rq      = (void *)kallsyms_lookup_name("udif_bdev_unmap_rq");
    k_read_scts     = (void *)kallsyms_lookup_name("mumin_ext_read_scts");
    if (!k_stop_machine || !k_vmalloc || !k_vfree || !k_mutex_lock ||
        !k_mutex_unlock || !k_sg_init_table || !k_map_rq || !k_unmap_rq ||
        !k_read_scts) {
        printk("a5k_nandguard: helper resolve failed "
               "sm=%p vm=%p ml=%p sg=%p map=%p unmap=%p rd=%p\n",
               k_stop_machine, k_vmalloc, k_mutex_lock, k_sg_init_table,
               k_map_rq, k_unmap_rq, k_read_scts);
        return -2;
    }
    a = kallsyms_lookup_name("muminblk_request");
    if (!a) { printk("a5k_nandguard: muminblk_request NOT FOUND\n"); return -2; }
    g_mbr = (u32 *)(a & ~1UL);
    if (g_mbr[0] != 0xe1a0c00du) {
        printk("a5k_nandguard: unexpected prologue %08x\n", g_mbr[0]);
        return -22;
    }
    g_slot = (struct cow_slot *)k_vmalloc(COW_N * sizeof(struct cow_slot));
    g_data = (u8 *)k_vmalloc(COW_N * SECT);
    if (!g_slot || !g_data) {
        printk("a5k_nandguard: alloc failed\n");
        if (g_slot) k_vfree(g_slot);
        if (g_data) k_vfree(g_data);
        return -12;
    }
    for (i = 0; i < COW_N; i++) g_slot[i].used = 0;
    g_cow_count = 0; g_dumped = 0;
    g_mbr_save[0] = g_mbr[0];
    g_mbr_save[1] = g_mbr[1];
    k_stop_machine(patch_cb, 0, 0);
    printk("a5k_nandguard: COW active @ mbr %08lx hook %p trace %p\n", a, &g_hook, (void *)g_trace);
    return 0;
}

void cleanup_module(void)
{
    k_stop_machine(unpatch_cb, 0, 0);
    /* small theoretical race if a call is in flight; emulator test accepts it */
    k_vfree(g_slot);
    k_vfree(g_data);
    printk("a5k_nandguard: COW restored (%u sectors shadowed), unloaded\n", g_cow_count);
}

#else   /* PROBE build */

int init_module(void)
{
    int i;
    printk("\na5k_nandguard: probe start (no patching)\n");
    for (i = 0; TARGETS[i]; i++) {
        ulong a = kallsyms_lookup_name(TARGETS[i]);
        if (a) {
            u32 *p = (u32 *)(a & ~1UL);
            printk("a5k_nandguard: %s @ %08lx  %08x %08x %08x %08x\n",
                   TARGETS[i], a, p[0], p[1], p[2], p[3]);
        } else {
            printk("a5k_nandguard: %s NOT FOUND\n", TARGETS[i]);
        }
    }
    printk("a5k_nandguard: probe done\n");
    return 0;
}

void cleanup_module(void)
{
    printk("a5k_nandguard: unloaded\n");
}

#endif
