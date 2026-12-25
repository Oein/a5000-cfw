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

#elif defined(A5K_GUARD_SHADOW)

/* FTL physical page-shadow guard -- the PRODUCTION design (docs/RE/boot/0008,
 * 0007 s4.7). Unlike SINK (corrupts FTL meta) and COW (block-layer hang), this
 * hooks the lld.ko MUMIN *physical leaf* functions and makes each one SUCCEED
 * (return 0, ARM7 command NOT issued) while reading/writing a RAM page shadow
 * keyed by NAND row (pblk<<6 | page). The FTL above runs and completes normally
 * (it only consumes the leaf's synchronous return value), its logical->physical
 * map stays self-consistent (writes go to a fresh (pblk,page) which we also
 * serve on read), and the physical NAND is never programmed/erased -> the QEMU
 * oracle (do_write/erase_blk) stays flat and the module is rmmod-reversible.
 *
 * Leaves (all in lld.ko; resolved by kallsyms, which reinterprets the names the
 * nand.ko ELF leaves UND):
 *   write: mumin_devif_write_pages_in_pblk / _pblkgroup   (ARM7 cmd 9 / 8)
 *   read : mumin_devif_read_pages_in_pblk  / _pblkgroup   (ARM7 cmd 6 / 5)
 *   erase: mumin_devif_erase_pblk          / _pblkgroup   (ARM7 cmd 0xc / 0xb)
 * Both entry points of each op are hooked: the FTL reaches the leaf through an
 * indirect device-if ops vtable, so which one it uses can't be pinned
 * statically (0008 s8.2); hooking both is safe.
 *
 * Signatures (0008 s4/s6):
 *   write/read_pages_in_pblk(PPAGE* p, u32 npages, u32* out, SG* sg, u32* extra)
 *   write_pages_in_pblkgroup(PAGEGROUP* g, u32 npages, u32* out, SG* sg,
 *                            u32* extra, u32* out2)   // out2 = fail-block mask
 *   read_pages_in_pblkgroup (PAGEGROUP* g, u32 npages, u32* out, SG* sg, u32* extra)
 *   erase_pblk(PBLK* blk)        erase_pblkgroup(PBLKGROUP* grp, u32* out)
 *   PPAGE{PBLK* blk; u32 page}  PBLK{die;plane;pblk}  SG{u32 count; SGE* e}
 *   SGE{u32 len; u32 addr(kernel VA, lowmem -- memcpy directly)}
 *   PAGEGROUP{die;plane;page;PBLKGROUP*}  PBLKGROUP{g0;GINFO*}  GINFO{i0;n;pblks*}
 *   row = pblk<<6 | page ; page=4096B ; 64 pages/block ; extra(OOB)=8B/page.
 *
 * On a read that is NOT fully shadowed, the original leaf is invoked through a
 * 4-word trampoline stub in module_alloc'd RWX memory [saved0, saved1,
 * ldr pc,[pc,#-4], orig+8] (the saved prologue words mov ip,sp / push are
 * position-independent), then the shadowed pages are overlaid.
 *
 * Shadow store is RAM (vmalloc) here -- enough for an emulator session; the
 * production evolution backs it with the SD vdisk (loop_attach + vdisk_fat).
 * Acceptance (0007 s3 / 0008 s8.4): oracle delta 0, guest I/O clean, rmmod OK.
 */
typedef unsigned char u8;

#define PAGE_SZ   4096u
#define OOB_SZ    8u
#define ENT_SZ    (PAGE_SZ + OOB_SZ)
#define PPB       64u            /* pages per block (row = pblk<<6 | page) */
#define NBLK      2048u          /* total blocks (0x800) */
#ifndef SH_N
#define SH_N      2048u          /* shadow hash entries (~8.4 MB data); -DSH_N=N to override (tests) */
#endif

#define INSN_LDR_PC_M4  0xe51ff004u   /* ldr pc, [pc, #-4] */
#define INSN_MOV_R0_0   0xe3a00000u   /* mov r0, #0  (return 0 = success) */
#define INSN_BX_LR      0xe12fff1eu   /* bx  lr      */

enum { ST_EMPTY = 0, ST_DATA = 1, ST_TOMB = 2 };
struct sh_slot { u32 state; u32 row; };
static struct sh_slot *g_slot;        /* SH_N */
static u8             *g_data;         /* SH_N * ENT_SZ */
static u32             g_erased[NBLK / 32];   /* erased-block bitmap */
static u32             g_sh_count, g_sh_full;
/* GAP D (boot/0014 §6/§9.3): sticky fail-closed flag. Set the moment any page
 * (data or OOB) cannot be captured because the shadow table is full; once set,
 * every write leaf returns a non-zero FTL error instead of silently "succeeding"
 * with the bytes nowhere. Cleared only by re-init (rmmod/reboot) = the "stop". */
static u32             g_overflow;

/* debug trace (QEMU monitor `x/16x <va>`), for the 0008 s6 one-time runtime
 * verification of PBLK/PPAGE field offsets and pout_data meaning:
 * [0]=w_pblk [1]=w_grp [2]=r_pblk [3]=r_grp [4]=e_pblk [5]=e_grp calls
 * [6]=last pblk [7]=last page [8]=last npages
 * [9]=sh_count [10]=read served-whole [11]=read fell-through [12]=overflow drops
 * [13]=last ppage word0 [14]=last ppage word1 [15]=last SG.count */
static volatile u32 g_tr[16];

static void *(*k_vmalloc)(ulong);
static void  (*k_vfree)(const void *);
static int   (*k_stop_machine)(int (*)(void *), void *, const void *);
static void  (*g_flush)(ulong, ulong);
static void *(*k_module_alloc)(ulong);

static void mset(u8 *d, u8 v, u32 n) { while (n--) *d++ = v; }
static void mcpy(u8 *d, const u8 *s, u32 n) { while (n--) *d++ = *s++; }

static int blk_erased(u32 pblk) { return (g_erased[pblk >> 5] >> (pblk & 31)) & 1; }
static void set_erased(u32 pblk) { g_erased[pblk >> 5] |= 1u << (pblk & 31); }
/* clr_erased removed (GAP C): block-erased is now cleared only by a re-erase's
 * absence, never by a write; see do_write. */

/* tombstone-safe open addressing. create: reuse first tomb/empty. */
static u32 sh_find(u32 row, int create)
{
    u32 h = (row * 2654435761u) % SH_N, i, tomb = SH_N;
    for (i = 0; i < SH_N; i++) {
        u32 s = (h + i) % SH_N;
        if (g_slot[s].state == ST_DATA && g_slot[s].row == row) return s;
        if (g_slot[s].state == ST_TOMB) { if (tomb == SH_N) tomb = s; continue; }
        if (g_slot[s].state == ST_EMPTY) {
            if (!create) return SH_N;
            s = (tomb != SH_N) ? tomb : s;
            g_slot[s].state = ST_DATA; g_slot[s].row = row; g_sh_count++;
            return s;
        }
    }
    if (create && tomb != SH_N) {
        g_slot[tomb].state = ST_DATA; g_slot[tomb].row = row; g_sh_count++;
        return tomb;
    }
    g_sh_full++; return SH_N;
}
static void sh_del(u32 row)
{
    u32 s = sh_find(row, 0);
    if (s < SH_N) { g_slot[s].state = ST_TOMB; if (g_sh_count) g_sh_count--; }
}
static u8 *ent(u32 s) { return g_data + (ulong)s * ENT_SZ; }

#ifdef A5K_GUARD_SDBACK
/* ===================================================================
 * GAP E (boot/0014 §7, 0009 §3) — SD write-back serialization layer
 * -------------------------------------------------------------------
 * The shadow store (g_slot/g_data) is RAM-only (vmalloc), so emuNAND is a
 * volatile per-session guard. This layer is the PURE, host-testable half of
 * GAP E: it (a) tracks which shadow slots are dirty in a ring, (b) serializes
 * a slot to a fixed, LBA-aligned, CRC-checked record for an on-SD EMUNAND.SHD
 * extent, and (c) restores a record back into the table at insmod.
 *
 * The kernel-only half (a flush-kthread draining the ring, the raw block write
 * to the vdisk_fat-resolved extent via mmcd_blk_request/loop_attach, and the
 * insmod-time read-back) is deliberately kept OUT of this block — it needs the
 * external mmcd_blk_request caller RE'd first (boot/0014 §7) and is verified on
 * the emulator, not on the host. Everything here is deterministic byte logic.
 *
 * Record layout (SDB_REC_SZ bytes, little-endian, sector-aligned):
 *   [0]  u32 magic = SDB_MAGIC     [4]  u32 row = (pblk<<6)|page
 *   [8]  u32 state = ST_DATA|ST_TOMB (ST_EMPTY is never serialized)
 *   [12] u32 crc  = crc32(ent bytes)   [16..16+ENT_SZ) ent (4096 data + 8 OOB)
 * NOTE: the physical (pblk,page) key is incoherent across a cold FTL rescan
 * (0009 §6 CRITICAL) — this buys within-boot durability + removes the RAM cap,
 * it is explicitly NOT reboot-surviving.
 * =================================================================== */
#define SDB_MAGIC   0x53533553u                       /* 'S5SD' */
#define SDB_HDR     16u
#define SDB_REC_SZ  (((SDB_HDR + ENT_SZ) + 511u) & ~511u)   /* 4120 -> 4608 */
#define SDB_RING_N  4096u

static u32 g_dring[SDB_RING_N];      /* dirty slot indices pending flush */
static u32 g_dr_head, g_dr_tail;     /* head==tail empty; (head+1)%N==tail full */
static u32 g_dr_resync;              /* ring overflowed -> flush must walk all slots */
static u32 g_sdb_flushed, g_sdb_restored, g_sdb_badrec;

static u32 sdb_crc32(const u8 *p, u32 n)
{
    u32 c = 0xFFFFFFFFu, i, k;
    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (u32)(-(int)(c & 1)));
    }
    return ~c;
}
static void w32(u8 *b, u32 v) { b[0]=(u8)v; b[1]=(u8)(v>>8); b[2]=(u8)(v>>16); b[3]=(u8)(v>>24); }
static u32  r32(const u8 *b) { return b[0] | ((u32)b[1]<<8) | ((u32)b[2]<<16) | ((u32)b[3]<<24); }

/* record a dirty slot for the flush-kthread. Duplicates are harmless (the
 * drain re-serializes the slot's current bytes). Ring overflow sets a resync
 * flag so the drain walks every ST_DATA/ST_TOMB slot instead. */
static void sdb_mark(u32 s)
{
    u32 nh = (g_dr_head + 1u) % SDB_RING_N;
    if (nh == g_dr_tail) { g_dr_resync = 1; return; }
    g_dring[g_dr_head] = s;
    g_dr_head = nh;
}
static int sdb_ring_empty(void) { return g_dr_head == g_dr_tail; }
static u32 sdb_ring_pop(void)    /* caller checks !empty */
{
    u32 s = g_dring[g_dr_tail];
    g_dr_tail = (g_dr_tail + 1u) % SDB_RING_N;
    return s;
}

/* serialize slot s into buf (>= SDB_REC_SZ). returns SDB_REC_SZ, or 0 if the
 * slot is empty (nothing to persist). */
static u32 sdb_ser(u32 s, u8 *buf)
{
    if (s >= SH_N || g_slot[s].state == ST_EMPTY) return 0;
    mset(buf, 0, SDB_REC_SZ);
    w32(buf + 0, SDB_MAGIC);
    w32(buf + 4, g_slot[s].row);
    w32(buf + 8, g_slot[s].state);
    mcpy(buf + SDB_HDR, ent(s), ENT_SZ);
    w32(buf + 12, sdb_crc32(buf + SDB_HDR, ENT_SZ));
    g_sdb_flushed++;
    return SDB_REC_SZ;
}

/* restore one record into the shadow table. returns 1 applied, 0 rejected. */
static int sdb_deser(const u8 *buf)
{
    u32 row, state, crc, s;
    if (r32(buf + 0) != SDB_MAGIC) { g_sdb_badrec++; return 0; }
    crc = r32(buf + 12);
    if (sdb_crc32(buf + SDB_HDR, ENT_SZ) != crc) { g_sdb_badrec++; return 0; }
    row   = r32(buf + 4);
    state = r32(buf + 8);
    if (state == ST_TOMB) { sh_del(row); g_sdb_restored++; return 1; }
    if (state != ST_DATA) { g_sdb_badrec++; return 0; }
    s = sh_find(row, 1);
    if (s >= SH_N) { g_overflow = 1; return 0; }   /* table full on restore -> fail-closed */
    mcpy(ent(s), buf + SDB_HDR, ENT_SZ);
    g_sdb_restored++;
    return 1;
}

/* --- flush / restore engine (host-testable; block I/O is a pluggable sink/src) ---
 * Layout on the EMUNAND.SHD extent is a FIXED 1:1 map: slot s -> record at byte
 * offset s*SDB_REC_SZ. No journal needed — each record is self-describing
 * (magic+crc), empty slots never carry a valid magic so restore just skips them.
 * The sink writes one SDB_REC_SZ record for slot s; the src reads it back. Both
 * return 0 on success. The kernel build wires these to a bio-based block I/O
 * (below, !A5K_SHADOW_HOSTTEST); the host test wires an in-RAM array, so all of
 * the drain/dedup/offset/restore logic here is unit-tested off-target. */
static int  (*g_sdb_sink)(const u8 *rec, u32 slot);
static int  (*g_sdb_src)(u8 *rec, u32 slot);
static u8   g_sdb_recbuf[SDB_REC_SZ];     /* module BSS scratch (not on stack: 4.5 KB) */
static u32  g_sdb_synced, g_sdb_restore_runs, g_sdb_drain_runs;

/* serialize slot s and hand the record to the sink. returns 1 if written. */
static int sdb_flush_one(u32 s)
{
    if (!g_sdb_sink) return 0;
    if (!sdb_ser(s, g_sdb_recbuf)) return 0;          /* empty slot: nothing */
    if (g_sdb_sink(g_sdb_recbuf, s) == 0) { g_sdb_synced++; return 1; }
    return 0;
}

/* drain the dirty ring to the sink. On ring-overflow (g_dr_resync) fall back to a
 * full walk of every non-empty slot. Caller holds whatever serializes the ring. */
static void sdb_flush_drain(void)
{
    g_sdb_drain_runs++;
    if (g_dr_resync) {
        u32 s;
        g_dr_resync = 0;
        g_dr_head = g_dr_tail = 0;                     /* ring superseded by full walk */
        for (s = 0; s < SH_N; s++)
            if (g_slot[s].state != ST_EMPTY) sdb_flush_one(s);
        return;
    }
    while (!sdb_ring_empty()) sdb_flush_one(sdb_ring_pop());
}

/* read every record slot back through the src and apply it. returns #applied. */
static u32 sdb_restore_all(void)
{
    u32 s, n = 0;
    if (!g_sdb_src) return 0;
    g_sdb_restore_runs++;
    for (s = 0; s < SH_N; s++)
        if (g_sdb_src(g_sdb_recbuf, s) == 0 && sdb_deser(g_sdb_recbuf)) n++;
    return n;
}
#endif /* A5K_GUARD_SDBACK */

/* is (pblk,page) serviceable from shadow (written page, or page of an erased
 * block with no later write)? */
static int page_shadowed(u32 pblk, u32 page)
{
    if (sh_find((pblk << 6) | page, 0) < SH_N) return 1;
    return blk_erased(pblk);
}

/* copy npages*4096 bytes between the SG byte-stream and a per-page callback.
 * dir: 0 = SG->shadow (write capture), 1 = shadow->SG (read serve/overlay).
 * cb(pageidx, within_off, buf, len, to_sg): moves one contiguous chunk. */
struct sgw { u32 pblk, page0, npages; };
static void sg_stream(u32 *sg, u32 npages,
                      void (*cb)(struct sgw *, u32 pageidx, u32 within, u8 *p, u32 len),
                      struct sgw *ctx)
{
    u32 nseg = sg[0];
    u32 *e   = (u32 *)(ulong)sg[1];     /* SGE[] */
    u32 off  = 0, total = npages * PAGE_SZ, seg;
    for (seg = 0; seg < nseg && off < total; seg++) {
        u32 len = e[seg * 2 + 0];
        u8 *p   = (u8 *)(ulong)e[seg * 2 + 1];
        while (len && off < total) {
            u32 pageidx = off / PAGE_SZ, within = off % PAGE_SZ;
            u32 room = PAGE_SZ - within, chunk = len < room ? len : room;
            if (chunk > total - off) chunk = total - off;
            cb(ctx, pageidx, within, p, chunk);
            p += chunk; off += chunk; len -= chunk;
        }
    }
}

/* === on-device observability (boot/0014 §9, GAP G) ===
 * On real hardware the QEMU acceptance oracle (xp 0x2ff00 / the model counters)
 * does not exist, so the operator otherwise has NO way to confirm the guard is
 * live and not overflowing without rmmod'ing it (which tears down the shadow and
 * ends the protection). The heartbeat reports the guard's own counters to the
 * kernel log (read on-device with telnet `dmesg`) WITHOUT unloading it:
 *   - a one-shot *** OVERFLOW *** alert the instant the shadow table fills
 *     (= writes now fail-closed, the one on-device "stop now" signal), and
 *   - a periodic "HB live" summary (same field layout as the rmmod summary).
 * This is pure observation: it only reads volatile counters and printk()s (safe
 * from the hook's process/softirq context) and never mutates guard state, so it
 * cannot change the oracle-delta-0 contract. Gated so the verified production
 * SHADOW .ko stays byte-identical (built as the separate `hb` target). */
#ifdef A5K_GUARD_SDSTORE
static u32 g_sds_wr, g_sds_rd, g_sds_ioerr;   /* bios written / read / failed */
static u32 g_lovl_w, g_lovl_r, g_lovl_err;     /* logical-overlay requests */
static u32 g_lovl_defer;                       /* overlay writes NOT written through: older backlog pending, no marker */
static u32 g_ioc_n, g_ioc_rej;                 /* muminblk_ioctl calls seen / logical erases rejected */
static u32 g_gate_susp, g_gate_res;            /* SD gate: suspends / resumes seen */
#endif
#if defined(A5K_GUARD_SDSTORE) && !defined(A5K_SHADOW_HOSTTEST)
static void hb_sd(void);
#endif
#ifdef A5K_GUARD_HEARTBEAT
#ifndef A5K_HB_EVERY
#define A5K_HB_EVERY 128u          /* periodic summary every N sunk page-writes */
#endif
static u32 g_hb_ovf_said;          /* one-shot latch for the overflow alert */
static void hb_report(const char *tag)
{
    printk("a5k_nandguard: HB %s (%u pages shadowed, %u overflow), "
           "w=%u/%u r=%u/%u e=%u/%u served=%u orig=%u\n",
           tag, g_sh_count, g_tr[12], g_tr[0], g_tr[1], g_tr[2], g_tr[3],
           g_tr[4], g_tr[5], g_tr[10], g_tr[11]);
#if defined(A5K_GUARD_SDSTORE) && !defined(A5K_SHADOW_HOSTTEST)
    hb_sd();
#endif
}
static void hb_overflow(void)      /* call right after g_overflow is set */
{
    if (!g_hb_ovf_said) {
        g_hb_ovf_said = 1;
        printk("a5k_nandguard: *** OVERFLOW *** shadow table full (%u slots) -> "
               "writes FAIL-CLOSED (dropped=%u). STOP experiment; POWER-CYCLE to recover (never rmmod on a device).\n",
               (u32)SH_N, g_tr[12]);
    }
}
static void hb_tick(void)          /* call per write-entry */
{
    u32 n = g_tr[0] + g_tr[1];
    if (n == 1u || (A5K_HB_EVERY && (n % A5K_HB_EVERY) == 0u)) hb_report("live");
}
#else
#define hb_overflow() do {} while (0)
#define hb_tick()     do {} while (0)
#endif

static void cb_capture(struct sgw *c, u32 pi, u32 within, u8 *p, u32 len)
{
    u32 s = sh_find(((c->pblk) << 6) | (c->page0 + pi), 1);
    if (s < SH_N) {
        mcpy(ent(s) + within, p, len);
#ifdef A5K_GUARD_SDBACK
        sdb_mark(s);                        /* GAP E: queue for SD write-back */
#endif
    }
    else { g_overflow = 1; g_tr[12]++; hb_overflow(); }   /* GAP D: fail-closed, not silent drop */
}
static void cb_serve(struct sgw *c, u32 pi, u32 within, u8 *p, u32 len)
{
    u32 row = ((c->pblk) << 6) | (c->page0 + pi);
    u32 s = sh_find(row, 0);
    if (s < SH_N) mcpy(p, ent(s) + within, len);
    else if (blk_erased(c->pblk)) mset(p, 0xFF, len);   /* erased page reads 0xFF */
    /* else: not shadowed -> leave original flash bytes (overlay case) */
}

/* capture/serve the per-page 8B OOB (param_5 = contiguous npages*8 buffer) */
static void oob_capture(u32 pblk, u32 page0, u32 npages, u8 *extra)
{
    u32 i;
    if (!extra) return;
    for (i = 0; i < npages; i++) {
        u32 s = sh_find((pblk << 6) | (page0 + i), 1);
        if (s < SH_N) {
            mcpy(ent(s) + PAGE_SZ, extra + i * OOB_SZ, OOB_SZ);
#ifdef A5K_GUARD_SDBACK
            sdb_mark(s);                     /* GAP E: queue for SD write-back */
#endif
        }
        else { g_overflow = 1; g_tr[12]++; hb_overflow(); }   /* GAP D: OOB loss is also fail-closed */
    }
}
static void oob_serve(u32 pblk, u32 page0, u32 npages, u8 *extra)
{
    u32 i;
    if (!extra) return;
    for (i = 0; i < npages; i++) {
        u32 row = (pblk << 6) | (page0 + i), s = sh_find(row, 0);
        if (s < SH_N) mcpy(extra + i * OOB_SZ, ent(s) + PAGE_SZ, OOB_SZ);
        else if (blk_erased(pblk)) mset(extra + i * OOB_SZ, 0xFF, OOB_SZ);
    }
}

static int all_shadowed(u32 pblk, u32 page0, u32 npages)
{
    u32 i;
    for (i = 0; i < npages; i++)
        if (!page_shadowed(pblk, page0 + i)) return 0;
    return 1;
}

/* --- original read-leaf trampolines (module_alloc RWX) --- */
typedef int (*rdfn)(u32 *, u32, u32 *, u32 *, u32 *);
static rdfn g_orig_rd_pblk, g_orig_rd_grp;

static rdfn make_stub(ulong orig)
{
    u32 *p = (u32 *)(ulong)orig;
    u32 *st = (u32 *)k_module_alloc(16);
    if (!st) return 0;
    st[0] = p[0];                 /* saved mov ip,sp */
    st[1] = p[1];                 /* saved push {...} */
    st[2] = INSN_LDR_PC_M4;
    st[3] = (u32)(orig + 8);      /* continue at 3rd original insn */
    if (g_flush) g_flush((ulong)st, (ulong)st + 16);
    return (rdfn)st;
}

#define A5K_FTL_WRFAIL (-0x20001)   /* see the GAP D note below */
struct hk { const char *name; void *fn; u32 *addr; u32 save[2]; int on; };
static struct hk g_hk[20];
static int g_nhk;
#if defined(A5K_GUARD_SDSTORE) && !defined(A5K_SHADOW_HOSTTEST)
/* ===================================================================
 * SDSTORE — the emuNAND proper: page data on the SD card, index in RAM
 * (docs/RE/boot/0017). Replaces the 2048-slot RAM hash, which overflows after
 * ~4 MB of writes (boot/0016 s5), with a DIRECT-MAPPED store that covers the
 * whole NAND and therefore cannot overflow:
 *   row = (pblk<<6)|page, 0..NROWS-1          (2048 blocks x 64 pages)
 *   record(row) = SDS_REC_SECT sectors at  base_lba + SDS_HDR_SECT + row*SDS_REC_SECT
 *                 [0..4096) page data, [4096..4104) OOB, rest 0
 *   RAM: g_have[] bitmap (16 KB) = "this row lives on the card"; g_erased[] as before.
 * Pages of one block are adjacent rows => adjacent LBAs => ONE bio per leaf call.
 *
 * Session model: VOLATILE. g_have[] starts empty at every insmod, so stale records
 * from an earlier session are simply never referenced (the FTL's RAM map is rebuilt
 * from the physical NAND at each cold boot, so an old shadow would be incoherent
 * with it -- 0009 s6). Power-cycle = stock NAND, as with the RAM shadow.
 *
 * The extent is located by a patchable config word (g_sds_cfg, marker "A5KCFG01";
 * the deploy tool writes the LBA of the preallocated contiguous store file into the
 * .ko copy before insmod) and PROVEN by an on-card header at that LBA: magic +
 * its own LBA + length. No card / no header / too short => init fails BEFORE any
 * patching => stock behaviour (operator requirement: no SD card = stock boot).
 *
 * Concurrency: the camera's own card I/O (im.elf: block ioctl / char ioctl) and our
 * bios all serialize on the per-slot mutex inside mmc_drv.ko (boot/0017 s2). Our
 * handlers now sleep in I/O, so they take the same lock the stock leaves take
 * (boss_lld_udm_mutex) around every use of the shared bounce buffer/bitmap. */
#define NROWS         (NBLK * PPB)                 /* 131072 */
#define SDS_REC_SECT  9u                           /* 4608 B per record */
#define SDS_REC_SZ    (SDS_REC_SECT * 512u)
#define SDS_HDR_SECT  8u
#define SDS_NEED_SECT (SDS_HDR_SECT + NROWS * SDS_REC_SECT)   /* 1,179,656 = 576 MiB */
#ifndef SDS_BASE_LBA
#define SDS_BASE_LBA  2048u
#endif
#ifndef SDS_SD_DEV
#define SDS_SD_DEV    ((250u << 20) | 10u)         /* MKDEV(250,10) = mmca10 */
#endif
struct sds_cfg { char marker[8]; u32 base_lba; u32 dev; u32 lovl_lba; u32 lovl_start; u32 lovl_nsect; };
static volatile struct sds_cfg g_sds_cfg = { {'A','5','K','C','F','G','0','1'}, SDS_BASE_LBA, SDS_SD_DEV, 0, 0, 0 };
static const char SDS_MAGIC[12] = { 'A','5','K','E','M','U','N','A','N','D','0','1' };

static u32   g_have[NROWS / 32];
static u8   *g_sds_bounce;                         /* PPB * SDS_REC_SZ, vmalloc: leaf-context card I/O (lld mutex held) */
static u8   *g_wbounce;                            /* PPB * SDS_REC_SZ, vmalloc: worker-thread card I/O */
static void *g_sds_bdev;                           /* block_device of the card while UP, 0 while AWAY */
static u32   g_sds_base;
static void *(*ks_blkdev_get)(u32 dev, int mode, void *holder);
static int   (*ks_blkdev_put)(void *bdev, int mode);
static void *(*ks_bio_alloc)(u32 gfp, int nvec);
static int   (*ks_bio_add_page)(void *bio, void *page, u32 len, u32 off);
static void  (*ks_submit_bio)(int rw, void *bio);
static void  (*ks_bio_put)(void *bio);
static void *(*ks_vmalloc_to_page)(const void *addr);
static void  (*ks_msleep)(u32 ms);
static int   (*ks_lld_mutex)(int lock);

/* === CARD AWAY (docs/RE/boot/0021) =========================================================
 * The card can vanish while the guard is live: a warm power-off (suspend-to-RAM; after the wake
 * im.elf deletes and re-creates the SD gendisk, boot/0021 s7) or a physical removal. [Since
 * boot/0025 a power-off ENDS the guarded session (NOHOT below: the next power-on is stock, never a
 * HOT resume), so "after the wake" now only happens when a suspend is aborted after the device
 * phase, or in an emulator run that overrides the flag; the session-surviving-power-off results
 * of boot/0021-0022 are emulator history. What is not on the card at sdgate_suspend is lost.] Neither may
 * reach the FTL as an error (any FTL error = the stock FTL unmounts itself and the camera dies in
 * mumin_devif_ldec_read), and no leaf may wait for the card while holding boss_lld_udm_mutex
 * (the camera's own detach/attach handling does NAND I/O). So everything the card holds is ALSO
 * held in RAM, and the leaves only ever touch RAM:
 *   rows    : a RAM mirror of every store row (page + OOB), MIR_MAXCH chunks allocated at load
 *             (4096 rows, 16.8 MB); the leaf writes the mirror and marks the row dirty, the worker
 *             thread copies dirty rows to the card (write-back; rows are volatile per session, so
 *             a dirty row lost to a power cut costs nothing the next cold boot would use).
 *             Mirror full: a clean row is evicted (it is then "card-only", logged once: the away
 *             mode is degraded, a card-only row read while away LATCHES); no clean row: the leaf
 *             writes the card itself (UP) or latches (AWAY).
 *   overlay : a full RAM copy of the /setting image, read at load. Reads are served from it;
 *             writes go to it and, while UP, straight through to the card (same durability as
 *             the stock sync mount); while AWAY they are only marked dirty.
 * States: UP (card handle held, I/O allowed), AWAY (no handle; RAM only, re-acquire polled),
 * DETACHED (terminal for the session, a CARD problem: different card, away timeout, header changed
 * after the return flush -- the card is never touched again and the session runs on from RAM,
 * nothing persisted; see go_detached), LATCHED (= g_overflow, the old fail-closed state, terminal:
 * integrity doubts, or a write RAM cannot take / a read of an evicted row). The worker thread (a5k_sdstore) owns the transitions
 * except the suspend one: it watches the held disk (GENHD_FL_UP), turns any card I/O error into
 * AWAY, drops the handle at once (a handle kept across a re-attach breaks the card for everyone,
 * study rei/E5), polls blkdev_get_by_dev every 200 ms while AWAY, proves the identity of what comes
 * back (store header + self-LBA + per-session nonce written at load + overlay header) BEFORE
 * any write, then flushes the backlog (overlay: under a flush-in-progress marker, see flush_ovl).
 * Away longer than A5K_AWAY_MS (CLOCK_MONOTONIC, see now_ms; counted from the first removal of an episode, or from the
 * wake after a suspend) or a different card => DETACHED. A dirty backlog that no longer fits =>
 * LATCHED, which still serves reads from RAM but fails every NAND write to the FTL; the stock FTL
 * does not survive that (it unmounts itself): it trades the session for zero NAND writes. Locks: boss_lld_udm_mutex (sds_lock) guards all row state; g_olk (a sleeping flag
 * lock) guards the overlay mirror and serialises every overlay card write. Order: g_olk, then
 * sds_lock. Card I/O made without sds_lock held counts itself in g_cref so that the handle is
 * never put under an in-flight bio. */
#ifndef A5K_AWAY_MS
#define A5K_AWAY_MS   120000u                      /* card away longer than this => DETACHED */
#endif
#ifndef A5K_SETTLE_MS
#define A5K_SETTLE_MS 3000u                        /* after a wake: im.elf re-creates the gendisk first */
#endif
#define MIR_SHIFT     7u
#define MIR_CH        (1u << MIR_SHIFT)            /* 128 slots per chunk (525 KB) */
#ifndef MIR_MAXCH
#define MIR_MAXCH     32u                          /* cap 4096 rows = 16.8 MB */
#endif
#ifndef MIR_INIT
#define MIR_INIT      MIR_MAXCH                    /* the whole mirror at load: an evicted row cannot be
                                                      served while the card is away (R5: a pool grown on
                                                      demand fell behind the backup save, 257 rows evicted) */
#endif
#define MIR_NSLOT     (MIR_CH * MIR_MAXCH)
#define MIR_SLOT      ENT_SZ                       /* 4096 data + 8 OOB */
#define CS_UP   0u
#define CS_AWAY 1u
#define CS_DET  2u                                 /* DETACHED: card given up for this session, RAM only */
#define BD_DISK       0x5c                         /* block_device.bd_disk   (generic_make_request) */
#define GD_FLAGS      0x1bc                        /* gendisk.flags          (del_gendisk) */
#define GENHD_FL_UP   0x10u
static volatile u32 g_cs = CS_AWAY, g_card_err, g_susp, g_wgo;
enum { FORMAT_IDLE, FORMAT_WAITING, FORMAT_READY, FORMAT_FAILED };
static volatile u32 g_format_state;                 /* queued by proc; completed by the SD worker */
enum { DRAIN_NONE, DRAIN_FORMAT, DRAIN_USB };
enum { USB_CLAIMED = FORMAT_FAILED + 1 };
static volatile u32 g_drain_owner, g_usb_state;
static u32 g_usb_seq, g_usb_invalidated;            /* accepted USB request, under sds_lock */
static volatile u32 g_bio_timed_out;                 /* a leaked BIO may still finish */
static u32 g_drop_pending;                           /* handles being dropped outside sds_lock */
static u32  g_cref;                                /* card I/O in flight outside sds_lock */
static u32  g_away_ms, g_settle_ms, g_back_verify, g_n_away, g_n_back;
static volatile u32 g_away_t0, g_away_j0, g_away_m0; /* away / jiffies / monotonic clock (ms) when the away period started */
static u32  g_ret_n, g_ret_max, g_ret_last;        /* return attempts in this episode, longest / last one (ms) */
static unsigned long long (*ks_get_jiffies_64)(void);
static unsigned int (*ks_jiffies_to_msecs)(unsigned long j);
static void (*ks_ktime_get_ts)(u32 *ts);           /* struct timespec { long tv_sec; long tv_nsec; } */
static u32 jif_ms(void) { return ks_get_jiffies_64 && ks_jiffies_to_msecs ? ks_jiffies_to_msecs((unsigned long)ks_get_jiffies_64()) : 0; }
static u32 mono_ms(void) { u32 ts[2]; if (!ks_ktime_get_ts) return 0; ks_ktime_get_ts(ts); return ts[0] * 1000u + (ts[1] >> 20); }
/* The away clock, ms: CLOCK_MONOTONIC (ktime_get_ts, clocksource based; stops while suspended, and
 * the away clock restarts at a wake anyway). NOT jiffies: this kernel runs a periodic tick
 * (tick_periodic; no NO_HZ jiffies catch-up), so jiffies advance once per timer interrupt actually
 * taken. In the emulator ticks are lost (measured at host load 2-7) and jiffies ran at ~64 % of real time,
 * which made DETACHED come at 186-245 s instead of 120 s (docs/RE/boot/0026 s3). ns -> ms by >> 20
 * (no libgcc divide; the sub-second part reads up to 5 % low, still monotonic). Falls back to
 * jiffies if ktime_get_ts does not resolve. A5K_AWAY_CLOCK_JIFFIES (test builds) = the old clock. */
static u32 now_ms(void)
{
#ifndef A5K_AWAY_CLOCK_JIFFIES
    if (ks_ktime_get_ts) return mono_ms();
#endif
    return jif_ms();
}
static int have_clock(void)
{
#ifdef A5K_AWAY_CLOCK_JIFFIES
    return ks_get_jiffies_64 && ks_jiffies_to_msecs;
#else
    return ks_ktime_get_ts || (ks_get_jiffies_64 && ks_jiffies_to_msecs);
#endif
}
#ifdef A5K_AWAY_CLOCK_JIFFIES
static const char *clock_name(void) { return ks_jiffies_to_msecs ? "jiffies (test build)" : "loop-count"; }
#else
static const char *clock_name(void) { return ks_ktime_get_ts ? "monotonic" : ks_jiffies_to_msecs ? "jiffies" : "loop-count"; }
#endif
static const char *g_away_why = "";
static const char *g_det_why = "";
static u32  g_episode;                             /* 1 from going away until a return is fully verified */
static u32  g_nonce[2];
static u8  *g_mch[MIR_MAXCH];
static u32  g_mnch;
static unsigned short g_mslot[NROWS];              /* 0 = row not mirrored, else slot+1 */
static u32  g_mrow[MIR_NSLOT], g_mgen[MIR_NSLOT];
static unsigned short g_mfree[MIR_NSLOT];
static u32  g_mnfree, g_mcur, g_mevict, g_ncardonly, g_mndirty;
static u32  g_mdirty[NROWS / 32];                  /* mirror newer than the card */
static u8  *g_om;                                  /* overlay mirror, g_lovl_nsect * 512 */
static u32 *g_odirty;                              /* overlay sectors newer than the card */
static u32  g_ondirty;
static u32  g_omark, g_omarks;                     /* flush marker on the card now / times set */
static volatile u32 g_olk;
static void *g_wtask;
static void (*ks_wake)(void *);

static int  have(u32 row)     { return (g_have[row >> 5] >> (row & 31)) & 1; }
static void set_have(u32 row) { if (!have(row)) { g_have[row >> 5] |= 1u << (row & 31); g_sh_count++; } }
static void clr_have(u32 row) { if (have(row))  { g_have[row >> 5] &= ~(1u << (row & 31)); g_sh_count--; } }
static int  mdirty(u32 row)   { return (g_mdirty[row >> 5] >> (row & 31)) & 1; }
static void set_mdirty(u32 row) { if (!mdirty(row)) { g_mdirty[row >> 5] |= 1u << (row & 31); g_mndirty++; } }
static void clr_mdirty(u32 row) { if (mdirty(row))  { g_mdirty[row >> 5] &= ~(1u << (row & 31)); g_mndirty--; } }
static int  odirty(u32 s)     { return (g_odirty[s >> 5] >> (s & 31)) & 1; }
static void set_odirty(u32 s) { if (!odirty(s)) { g_odirty[s >> 5] |= 1u << (s & 31); g_ondirty++; } }
static void clr_odirty(u32 s) { if (odirty(s))  { g_odirty[s >> 5] &= ~(1u << (s & 31)); g_ondirty--; } }
static void sds_lock(void)    { ks_lld_mutex(1); }
static void sds_unlock(void)  { ks_lld_mutex(0); }
static u8  *mslotp(u32 s)     { return g_mch[s >> MIR_SHIFT] + (s & (MIR_CH - 1)) * MIR_SLOT; }
static const char *g_latch_why = "";
/* === USER-SPACE CONTROL + OWNERSHIP GATE (docs/RE/boot/0028) ================================
 * /proc/a5k_emunand (created last at load, see proc_init) reports the card state in one line and
 * takes a few root-only commands (mode 0644):
 *   detach <why>   M1: DETACHED now (the launcher / UI do this before anything hands the card away)
 *   format-detach  queue a strict drain before formatting; poll the format= field
 *   usb-detach <nonce> <seq>  queue an independent drain; poll usb= and usb_seq=
 *   usb-accept <nonce> <seq>  consume that ready receipt once
 *   usb-cancel <nonce> <seq>  invalidate that accepted drain without reacquiring the card
 *   hold <why>     the card is handed to someone else (USB mass storage): go AWAY, no return attempt
 *   release        that hand-over ended: return attempts resume (with every check below)
 *   verified <n>   the file-system ownership check of return token <n> passed (see g_vreq)
 *   ping           the ownership checker (a5kstore watch, started by the launcher) is alive
 * Return gate (M3): a card that comes back with the right headers and nonce is NOT written until
 * user space has re-resolved both files through the card's file system (directory entry, first
 * cluster, size, FAT chain / exFAT bitmap) and found the same extents: a computer that deleted or
 * moved them, or a format, leaves the headers intact (docs/RE/usb/0002 s3-4). No answer = no write;
 * the away timeout then ends in DETACHED. While UP, the checker repeats the check every 10 s and
 * the worker re-reads both headers every 10 s (M2); a mismatch detaches.
 * Hand-over detection (M4): the worker samples the card disk's open count (block_device.bd_openers)
 * while UP; the USB mass-storage gadget filp_open()s the card when it exports it (usbg_storage
 * storage_maincnt_setInitInfo case 1), see bdo_* below. */
static volatile u32 g_req_det, g_hold, g_vreq, g_vtok, g_vok, g_vok_ms, g_ping_ms, g_pinged, g_hdrchk, g_hchk_ms;
static char g_req_why[64], g_hold_why[64];
static void latch(const char *why)
{
    if (!g_overflow) {
        g_latch_why = why;
        g_overflow = 1;
        printk("a5k_nandguard: *** LATCHED: %s *** -> NAND writes FAIL-CLOSED. POWER-CYCLE to recover.\n", why);
    }
}
/* sleeping flag lock (ldrex/strex), for the overlay mirror */
static int olk_try(void)
{
    u32 old, fail = 1;
    __asm__ __volatile__("1: ldrex %0, [%2]\n"
                         "   cmp   %0, #0\n"
                         "   bne   2f\n"
                         "   strex %1, %3, [%2]\n"
                         "   cmp   %1, #0\n"
                         "   bne   1b\n"
                         "2: clrex\n"
                         "   dmb\n"
                         : "=&r"(old), "+&r"(fail) : "r"(&g_olk), "r"(1u) : "cc", "memory");
    return old == 0;
}
static void olock(void)   { while (!olk_try()) ks_msleep(1); }
static void ounlock(void) { __asm__ __volatile__("dmb" ::: "memory"); g_olk = 0; }

/* --- card I/O primitive: nsect sectors at absolute card LBA to/from a vmalloc buffer ---------
 * who: 0 = leaf (lld mutex held), 1 = worker, 2 = overlay path (g_olk held), 3 = init/suspend.
 * Each caller class has its own completion ring, so a leaked bio (no completion within tmo)
 * can only ever write into its own ring slot. 0 = ok, -1 = I/O error, -2 = timeout (bio leaked).
 * Never latches and never changes the card state: the caller decides. A leaked bio is kept in
 * its slot (bio, buf) so that a refused load can wait for it (load_refuse, docs/RE/boot/0031). */
struct cdone { volatile int done, err; void *bio; u8 *buf; };
static struct cdone g_cdn[4][16];
static u32 g_cdi[4];
static void cio_endio(void *bio, int err)
{ struct cdone *c = *(struct cdone **)((u8 *)bio + 0x40); c->err = err; c->done = 1; }
static int cio(int who, void *bd, u32 lba, u32 nsect, u8 *buf, int is_write, u32 tmo)
{
    u32 left = nsect * 512u, at = 0;
    if (!bd) return -1;
    while (left) {
        void *bio = ks_bio_alloc(0x10 /* GFP_NOIO */, 128);
        struct cdone *c = &g_cdn[who][g_cdi[who]++ & 15];
        u32 put = 0, i; int err;
        if (!bio) { g_sds_ioerr++; return -1; }
        *(u32  *)((u8 *)bio + 0x00) = lba;  *(u32 *)((u8 *)bio + 0x04) = 0;   /* bi_sector */
        *(void **)((u8 *)bio + 0x0c) = bd;                                   /* bi_bdev   */
        *(u32  *)((u8 *)bio + 0x10) |= 1;                                    /* UPTODATE  */
        *(void **)((u8 *)bio + 0x3c) = (void *)cio_endio;                    /* bi_end_io */
        *(void **)((u8 *)bio + 0x40) = c;                                    /* bi_private */
        c->done = 0; c->err = 0; c->bio = 0; c->buf = buf;
        while (put < left) {
            u8 *va = buf + at + put; u32 off = (u32)(ulong)va & 0xfffu, len = 0x1000u - off; void *pg;
            if (len > left - put) len = left - put;
            pg = ks_vmalloc_to_page(va);
            if (!pg || ks_bio_add_page(bio, pg, len, off) < (int)len) break;   /* queue limit: submit what fits */
            put += len;
        }
        if (!put) { ks_bio_put(bio); g_sds_ioerr++; return -1; }
        ks_submit_bio(is_write ? 1 : 0, bio);
        for (i = 0; i < tmo && !c->done; i++) ks_msleep(1);
        if (!c->done) { c->bio = bio; g_bio_timed_out = 1; g_sds_ioerr++; return -2; } /* still in flight: leak it */
        err = c->err;
        ks_bio_put(bio);
        if (err) { g_sds_ioerr++; return -1; }
        if (is_write) g_sds_wr++; else g_sds_rd++;
        lba += put >> 9; at += put; left -= put;
    }
    return 0;
}
#define TMO_LEAF   30000u                          /* polls of msleep(1) (>= 10 ms each at HZ 100) */
#define TMO_WORKER 1500u
#ifndef TMO_INIT
#define TMO_INIT   TMO_LEAF                        /* load-time card I/O; test builds may shorten it (EMUX) */
#endif
static u32 sds_lba(u32 row) { return g_sds_base + SDS_HDR_SECT + row * SDS_REC_SECT; }
/* the held disk is still registered (del_gendisk clears GENHD_FL_UP before the re-attach) */
static int disk_alive(void *bd)
{
    u8 *disk = bd ? *(u8 **)((u8 *)bd + BD_DISK) : 0;
    return disk && (*(u32 *)(disk + GD_FLAGS) & GENHD_FL_UP);
}
/* card ref for I/O made without sds_lock: returns the handle (0 = not UP) */
static void *cref_get(void) { void *bd = 0; sds_lock(); if (g_cs == CS_UP && !g_overflow && !g_card_err) { bd = g_sds_bdev; if (bd) g_cref++; } sds_unlock(); return bd; }
static void cref_put(void)  { sds_lock(); g_cref--; sds_unlock(); }
static void wkick(void)     { if (g_wtask && ks_wake) ks_wake(g_wtask); }
static int usb_drain_idle(void *bd);

/* UP -> AWAY: no new card I/O, wait for the in-flight one, put the handle. Process context,
 * neither lock held by the caller. Worker or sdgate_suspend only. DETACHED stays DETACHED. */
static void go_away(const char *why)
{
    void *bd;
    olock(); sds_lock();
    bd = g_sds_bdev;
    if (g_cs == CS_DET || (g_cs == CS_AWAY && !bd)) { sds_unlock(); ounlock(); return; }
    g_cs = CS_AWAY; g_sds_bdev = 0; g_settle_ms = 0; g_away_why = why; g_n_away++;
    if (!g_episode) { g_episode = 1; g_away_ms = 0; g_away_t0 = now_ms(); g_away_j0 = jif_ms(); g_away_m0 = mono_ms(); g_ret_n = g_ret_max = g_ret_last = 0; }   /* a card that keeps failing
                                                       after each return still reaches the timeout */
    if (bd) g_drop_pending++;
    sds_unlock(); ounlock();
    while (g_cref) ks_msleep(1);
    if (bd) {
        ks_blkdev_put(bd, 3);
        sds_lock(); g_drop_pending--; sds_unlock();
    }
    printk("a5k_nandguard: CARD AWAY #%u (%s): handle dropped; rows mirrored %u (dirty %u, card-only %u), overlay dirty %u\n",
           g_n_away, why, g_mnch * MIR_CH - g_mnfree, g_mndirty, g_ncardonly, g_ondirty);
}

/* -> DETACHED (terminal): a CARD problem (different card, away timeout, header changed after the
 * return flush). The card is never touched again in this session -- no re-acquire, no flush, it
 * keeps its last consistent state -- and the session goes on from the RAM mirrors. Nothing is
 * persisted from here on; a power cycle returns to the stock NAND / the card's state. Only a write
 * RAM cannot take (every slot dirty) or a read of an evicted row still latches (fail-closed).
 * Worker context, neither lock held. */
static int detach_card(const char *why, int purpose)
{
    void *bd; u32 tot, k, clean = 0;
    olock(); sds_lock();
    if (g_cs == CS_DET || g_overflow ||
        (purpose && (g_cs != CS_UP || !g_sds_bdev || g_req_det || g_susp || g_hold ||
                        g_back_verify || g_vreq || g_card_err || g_bio_timed_out ||
                        g_drop_pending || g_ncardonly || g_mndirty || g_ondirty)) ||
        (purpose == DRAIN_USB && (g_usb_state != FORMAT_WAITING || g_usb_invalidated || g_omark ||
                                  !usb_drain_idle(g_sds_bdev)))) {
        sds_unlock(); ounlock(); return 0;
    }
    if (purpose) g_req_det = 1;
    bd = g_sds_bdev;
    g_cs = CS_DET; g_sds_bdev = 0; g_det_why = why;
    tot = g_mnch * MIR_CH;
    for (k = 0; k < tot; k++)                          /* in-use slots that hold a clean (evictable) row */
        if (g_mslot[g_mrow[k]] == k + 1 && !mdirty(g_mrow[k])) clean++;
    if (bd) g_drop_pending++;
    sds_unlock(); ounlock();
    while (g_cref) ks_msleep(1);
    if (bd) {
        ks_blkdev_put(bd, 3);
        sds_lock(); g_drop_pending--; sds_unlock();
    }
    printk("a5k_nandguard: *** CARD DETACHED (%s): card given up for this session, changes are NOT being saved; "
           "power-cycle to re-attach. RAM capacity left: %u free rows (+%u clean rows evictable, %u card-only rows "
           "already unreadable); then fail-closed ***\n", why, g_mnfree, clean, g_ncardonly);
    return 1;
}

static void go_detached(const char *why) { detach_card(why, 0); }

/* --- row mirror (sds_lock held) --- */
static void mir_free(u32 row)
{
    u32 s = g_mslot[row];
    if (!s) return;
    s--; g_mslot[row] = 0; clr_mdirty(row);
    g_mfree[g_mnfree++] = (unsigned short)s;
}
static int mir_alloc(u32 row)
{
    u32 s, tot = g_mnch * MIR_CH, k;
    if (g_mnfree) s = g_mfree[--g_mnfree];
    else {
        if (!tot) return -1;
        s = g_mcur;
        for (k = 0; k < tot; k++) {                    /* evict a clean row: it stays readable from the card */
            if (++s >= tot) s = 0;
            if (!mdirty(g_mrow[s])) break;
        }
        if (k == tot) return -1;
        g_mcur = s; g_mslot[g_mrow[s]] = 0; g_ncardonly++;
        if (!g_mevict++)
            printk("a5k_nandguard: CARD AWAY degraded: row mirror full (%u rows), evicting clean rows; "
                   "an evicted row read while the card is away LATCHES\n", tot);
    }
    g_mrow[s] = row; g_mgen[s]++; g_mslot[row] = (unsigned short)(s + 1);
    return (int)s;
}
static void cb_mir_in(struct sgw *c, u32 pi, u32 within, u8 *p, u32 len)
{ mcpy(mslotp(g_mslot[(c->pblk << 6) | (c->page0 + pi)] - 1) + within, p, len); }
static void cb_sds_in(struct sgw *c, u32 pi, u32 within, u8 *p, u32 len)
{ (void)c; mcpy(g_sds_bounce + pi * SDS_REC_SZ + within, p, len); }
static void cb_sds_out(struct sgw *c, u32 pi, u32 within, u8 *p, u32 len)
{
    u32 row = (c->pblk << 6) | (c->page0 + pi);
    if (g_mslot[row]) mcpy(p, mslotp(g_mslot[row] - 1) + within, len);
    else if (have(row)) mcpy(p, g_sds_bounce + pi * SDS_REC_SZ + within, len);
    else if (blk_erased(c->pblk)) mset(p, 0xFF, len);
    /* else: not ours -> leave the flash bytes the original leaf put there */
}
static int sds_range_ok(u32 pblk, u32 page0, u32 npages)
{ return pblk < NBLK && page0 < PPB && npages >= 1 && npages <= PPB - page0; }

static void sds_write(u32 pblk, u32 page0, u32 npages, u32 *sg, u8 *extra)
{
    struct sgw c; u32 i, row0 = (pblk << 6) | page0; int ok = 1;
    c.pblk = pblk; c.page0 = page0; c.npages = npages;
    if (!sds_range_ok(pblk, page0, npages)) {
        if (!g_overflow) printk("a5k_nandguard: *** write geometry out of range (pblk %u page %u n %u) *** FAIL-CLOSED\n", pblk, page0, npages);
        g_overflow = 1; g_tr[12]++; return;
    }
    sds_lock();
    if (g_overflow) { sds_unlock(); return; }
    for (i = 0; i < npages; i++) {                     /* a page is written once per erase: drop stale state */
        u32 row = row0 + i;
        if (g_mslot[row]) mir_free(row);
        else if (have(row) && g_ncardonly) g_ncardonly--;
        clr_have(row);
    }
    for (i = 0; i < npages && ok; i++) {               /* dirty at once: an eviction for a later page of */
        if (mir_alloc(row0 + i) < 0) ok = 0;           /* this call must never pick an earlier one */
        else set_mdirty(row0 + i);
    }
    if (!ok) { i--; while (i--) mir_free(row0 + i); }
    if (ok) {
        for (i = 0; i < npages; i++) {
            u8 *r = mslotp(g_mslot[row0 + i] - 1);
            mset(r, 0xFF, PAGE_SZ + OOB_SZ);
            if (extra) mcpy(r + PAGE_SZ, extra + i * OOB_SZ, OOB_SZ);
        }
        sg_stream(sg, npages, cb_mir_in, &c);
        for (i = 0; i < npages; i++) set_have(row0 + i);
        sds_unlock();
        wkick();
        return;
    }
    /* mirror full of not-yet-flushed rows: write the card directly (UP) or give up (AWAY) */
    while (g_cref && g_cs == CS_UP && !g_card_err) {   /* a worker bio may carry an older copy of these rows: */
        sds_unlock(); ks_msleep(1); sds_lock();          /* let it land first (never wait with the mutex held) */
    }
    if (g_cs == CS_UP && g_sds_bdev && !g_card_err && !g_overflow) {
        for (i = 0; i < npages; i++) {
            u8 *r = g_sds_bounce + i * SDS_REC_SZ;
            mset(r, 0xFF, PAGE_SZ + OOB_SZ); mset(r + PAGE_SZ + OOB_SZ, 0, SDS_REC_SZ - PAGE_SZ - OOB_SZ);
            if (extra) mcpy(r + PAGE_SZ, extra + i * OOB_SZ, OOB_SZ);
        }
        sg_stream(sg, npages, cb_sds_in, &c);
        if (cio(0, g_sds_bdev, sds_lba(row0), npages * SDS_REC_SECT, g_sds_bounce, 1, TMO_LEAF) == 0) {
            for (i = 0; i < npages; i++) set_have(row0 + i);
            g_ncardonly += npages;
        } else { g_card_err = 1; latch("card write failed while the RAM mirror was full"); g_tr[12]++; }
    } else { latch(g_cs == CS_DET ? "RAM mirror full while the card is detached" : "RAM mirror full while the card is away"); g_tr[12]++; }
    sds_unlock();
}
static int sds_read(u32 pblk, u32 page0, u32 npages, u32 *out, u32 *sg, u8 *extra, rdfn orig, u32 *raw)
{
    struct sgw c; u32 i, row0 = (pblk << 6) | page0, ncard = 0, nserv = 0, first = 0, last = 0; int r = 0;
    c.pblk = pblk; c.page0 = page0; c.npages = npages;
    if (!sds_range_ok(pblk, page0, npages)) return orig ? orig(raw, npages, out, sg, (u32 *)extra) : A5K_FTL_WRFAIL;
    sds_lock();
    for (i = 0; i < npages; i++) {
        u32 row = row0 + i;
        if (g_mslot[row]) nserv++;
        else if (have(row)) { if (!ncard) first = i; last = i; ncard++; nserv++; }
        else if (blk_erased(pblk)) nserv++;
    }
    if (nserv != npages) {                 /* some pages are still the flash's: read them first */
        sds_unlock();
        g_tr[11]++;
        if (!orig) return A5K_FTL_WRFAIL;
        r = orig(raw, npages, out, sg, (u32 *)extra);
        if (!nserv) return r;
        sds_lock();
    } else g_tr[10]++;
    if (ncard) {                           /* evicted rows: only the card has them */
        if (g_cs != CS_UP || !g_sds_bdev || g_card_err) {
            latch(g_cs == CS_DET ? "an evicted row was read while the card is detached" : "an evicted row was read while the card is away");
            sds_unlock(); return A5K_FTL_WRFAIL;
        }
        if (cio(0, g_sds_bdev, sds_lba(row0 + first), (last - first + 1) * SDS_REC_SECT,
                g_sds_bounce + first * SDS_REC_SZ, 0, TMO_LEAF) != 0) {
            g_card_err = 1; latch("card read of an evicted row failed");
            sds_unlock(); return A5K_FTL_WRFAIL;   /* cannot serve a page we own: hard error, never stale data */
        }
    }
    sg_stream(sg, npages, cb_sds_out, &c);
    if (extra) for (i = 0; i < npages; i++) {
        u32 row = row0 + i;
        if (g_mslot[row]) mcpy(extra + i * OOB_SZ, mslotp(g_mslot[row] - 1) + PAGE_SZ, OOB_SZ);
        else if (have(row)) mcpy(extra + i * OOB_SZ, g_sds_bounce + i * SDS_REC_SZ + PAGE_SZ, OOB_SZ);
        else if (blk_erased(pblk)) mset(extra + i * OOB_SZ, 0xFF, OOB_SZ);
    }
    sds_unlock();
    if (nserv == npages) { if (out) *out = npages; return 0; }
    return r;
}
static void sds_erase(u32 pblk)
{
    u32 i;
    if (pblk >= NBLK) { latch("erase geometry out of range"); g_tr[12]++; return; }
    sds_lock();
    for (i = 0; i < PPB; i++) {
        u32 row = (pblk << 6) | i;
        if (g_mslot[row]) mir_free(row);
        else if (have(row) && g_ncardonly) g_ncardonly--;
        clr_have(row);
    }
    set_erased(pblk);
    sds_unlock();
}


/* === LOGICAL OVERLAY (boot/0018 "D2"): a reboot-surviving writable partition =================
 * The physical store above is only coherent within one boot (the FTL map is rebuilt by the
 * bootloader). What CAN survive is the partition's LOGICAL content: sector numbers of a
 * partition are fixed. muminblk_request(q, req, out) is wrapped (the original always runs,
 * so the FTL completes normally and its physical writes land in the store above):
 *   WRITE into the covered range: the sectors are also written to an image on the card.
 *   READ  of the covered range:   the data returned is replaced by the image's.
 * The image is a full copy of the partition, made by userland BEFORE this module loads and
 * while the partition is unmounted (dd + a5kstore lovl); the module only checks its header.
 *   image header (1 sector at cfg.lovl_lba): "A5KLOVL01\0\0\0" u32 lovl_lba, u32 start,
 *   u32 nsect; data from cfg.lovl_lba + 8.
 * req[0]=write flag, req[2]=first sector, req[4]=count, req[5]=sg (stride 16: length @8,
 * bus address of the buffer @0xc, left there by the original's map; VA = bus - 0x40000000).
 * cfg.lovl_lba == 0: overlay off; the wrapper then only logs the first requests (tap). */
static int (*g_mbr_orig)(int, int *, int *);
static u32 g_lovl_on, g_lovl_data, g_lovl_start, g_lovl_nsect;
static u32 g_lovl_tap;
#define OHDR_MARK 0x20                             /* overlay header: flush-in-progress marker offset */
static u8   g_ohdr[512];                           /* overlay header sector as read at load */
static u8  *g_ohbuf;                               /* vmalloc bounce for header writes */
#define LOVL_BUS2VA 0x40000000u   /* sg dma_address is the bus address; lowmem VA = bus - 0x40000000 (as in sg_stream) */
/* Serve / capture the covered part of a request from / into the RAM mirror of the image.
 * Writes go through to the card while UP (g_olk held across the bio, so overlay card writes are
 * strictly ordered); otherwise, or if that write fails, the sectors stay dirty for the worker.
 * Never fails because of the card: only a malformed sg list returns an error. */
static int lovl_xfer(int *req, int is_write)
{
    u32 sector = (u32)req[2], count = (u32)req[4], a, b, skip, n, i, seg_off = 0;
    u8 *sg = (u8 *)(ulong)req[5], *m; void *bd;
    a = sector > g_lovl_start ? sector : g_lovl_start;
    b = sector + count < g_lovl_start + g_lovl_nsect ? sector + count : g_lovl_start + g_lovl_nsect;
    if (a >= b) return 0;
    skip = (a - sector) * 512u; n = (b - a) * 512u; m = g_om + (a - g_lovl_start) * 512u;
    olock();
    for (i = 0; i < skip + n; ) {                        /* walk the sg list over the request */
        u8 *va = (u8 *)(ulong)(*(u32 *)(sg + 0xc) - LOVL_BUS2VA) + seg_off;
        u32 len = *(u32 *)(sg + 8) - seg_off, take;
        if (!len) { ounlock(); return -5; }
        take = skip + n - i; if (take > len) take = len;
        if (i + take > skip) {                           /* the part of this segment inside [skip, skip+n) */
            u32 from = i < skip ? skip - i : 0;
            if (is_write) mcpy(m + (i + from - skip), va + from, take - from);
            else          mcpy(va + from, m + (i + from - skip), take - from);
        }
        i += take; seg_off += take;
        if (seg_off == *(u32 *)(sg + 8)) { sg += 0x10; seg_off = 0; }
    }
    if (is_write) {
        u32 pre = g_ondirty, already = 0;
        for (i = a; i < b; i++) { if (odirty(i - g_lovl_start)) already++; else set_odirty(i - g_lovl_start); }
        /* Write order on the card (power-cut consistency, docs/RE/boot/0026 s4): write through only
         * when the card already holds every older write (no OTHER sector dirty) or the flush marker
         * is on the card (a backlog flush is in progress and the marker covers out-of-order data).
         * Otherwise -- the card is back after an away period and its backlog is not flushed yet --
         * this newer write would reach the card before older dirty sectors, and a power cut in that
         * window would leave a torn image WITHOUT the marker. Such a write stays dirty; the worker
         * (or the suspend) flushes it with the backlog, under the marker. */
        if (pre != already && !g_omark) { if (g_cs == CS_UP && !g_lovl_defer++) printk("a5k_nandguard: LOVL write deferred behind a %u-sector backlog (flushed under the marker)\n", pre - already); wkick(); }
        else if ((bd = cref_get()) != 0) {
            int e = cio(2, bd, g_lovl_data + (a - g_lovl_start), b - a, m, 1, TMO_LEAF);
#ifdef A5K_TEST_CARDW_DELAY_MS                       /* TEST builds only (boot/0026 s4): widen the power-cut window */
            ks_msleep(A5K_TEST_CARDW_DELAY_MS);
#endif
            cref_put();
            if (e == 0) for (i = a; i < b; i++) clr_odirty(i - g_lovl_start);
            else { g_card_err = 1; wkick(); }
        }
    }
    ounlock();
    return 0;
}
int lovl_hook(int q, int *req, int *out);
int lovl_hook(int q, int *req, int *out)
{
    int ret = g_mbr_orig(q, req, out);
    u32 sector = (u32)req[2], count = (u32)req[4];
    if (!g_lovl_on) {
        if (g_lovl_tap < 48) { u8 *sg = (u8 *)(ulong)req[5]; g_lovl_tap++;
            printk("a5k_nandguard: TAP %s sect %u n %u ret %d out %d sg0 va %08x len %u\n", req[0] ? "W" : "R",
                   sector, count, ret, out ? *out : -1, *(u32 *)(sg + 0xc), *(u32 *)(sg + 8)); }
        return ret;
    }
    if (ret != 0 || !count || sector + count <= g_lovl_start || sector >= g_lovl_start + g_lovl_nsect) return ret;
    if (req[0]) g_lovl_w++; else g_lovl_r++;
    if (lovl_xfer(req, req[0] != 0) != 0) {
        if (!g_lovl_err++) printk("a5k_nandguard: *** LOGICAL OVERLAY request malformed (sect %u n %u) *** request failed\n", sector, count);
        return -5;
    }
    return ret;
}

/* === LOGICAL-IOCTL GUARD (boot/0018 open item "lerase ioctls hitting covered ranges") ===========
 * muminblk_ioctl(bd, ic) (nand.ko) is the /dev/nflasha 'n' ioctl dispatcher: ic[0] = cmd,
 * ic[1] = user pointer to the cmd's argument struct; dev = **(bd + 4). Its switch (cmd 0x6e01..0x6e0d):
 *   0x6e01 perase_safe / 0x6e03 pwrite_safe   physical, mutating -> PNAND_* leaves (sunk)
 *   0x6e04 perase_normal / 0x6e06 pwrite_normal physical, mutating -> mumin_devif_* leaves (store)
 *   0x6e02 pread_safe / 0x6e05 pread_normal    physical, read-only
 *   0x6e07 get_lblkinfo, 0x6e09 get_devinfo, 0x6e0a conv2pblk,
 *   0x6e0b get_safe_phys_blocks, 0x6e0c get_normal_phys_blocks   info only, no flash access
 *   0x6e08 lerase       LOGICAL, mutating: arg {s32 ret; u32 lblk}
 *   0x6e0d lerase_sct   LOGICAL, mutating: arg {s32 ret; u32 sector}, lblk = sector / dev[2]
 *   other              -ENOTTY
 * Both logical erases reach mumin_ext_erase_lblk() without passing muminblk_request, so the
 * overlay image on the card would silently go stale. While the overlay is on, a lerase whose
 * target may touch the overlaid sectors is REJECTED (-EINVAL, original never called). Every other
 * cmd, and every cmd while the overlay is off, goes to the original untouched.
 * The target is decoded exactly as the original does: access_ok against addr_limit, then
 * __copy_from_user of the 8-byte struct. The lblk -> sector unit is not proven, so the check is
 * a superset: it uses both candidate units, dev[2] (= dev[10] >> 9, the divisor lerase_sct uses)
 * and mumin[5] >> 9 (the unit the FTL's own erase/cache-invalidate uses; mumin = dev[13]), with the
 * largest of these and mumin[13] >> 9 as the span. Any decode failure also rejects.
 * Not covered: a second user thread rewriting the struct between our copy and the original's
 * (double fetch). The callers are the camera's own tools, not an adversary. */
#define NIOC_LERASE      0x6e08u
#define NIOC_LERASE_SCT  0x6e0du
typedef unsigned long long u64;
static int (*g_ioc_orig)(int, u32 *, int, int);
static ulong (*ks_copy_from_user)(void *to, const void *from, ulong n);
static u32 g_ioc_geo_said;
static u32 udiv32(u32 n, u32 d)             /* no libgcc in this module: shift-subtract */
{
    u32 q = 0, r = 0; int i;
    for (i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) { r -= d; q |= 1u << i; }
    }
    return q;
}
static int lovl_span_hits(u64 s0, u64 len)
{ return len && s0 < (u64)g_lovl_start + g_lovl_nsect && s0 + len > (u64)g_lovl_start; }
/* 1 = the erase may touch the overlay (or cannot be decoded): reject. *val = decoded field. */
static int ioc_may_hit(u32 *dev, u32 cmd, u32 uarg, u32 *val)
{
    u32 kb[2], lim, ua, ub = 0, uc = 0, span, L; u32 *m;
    lim = *(u32 *)((((ulong)kb) & ~0x1fffUL) + 8);       /* current_thread_info()->addr_limit */
    if (lim && (uarg + 8u < uarg || uarg + 8u > lim)) return 1;   /* __range_ok (KERNEL_DS = 0 passes); the original would -EFAULT */
    if (ks_copy_from_user(kb, (const void *)(ulong)uarg, 8) != 0) return 1;
    *val = kb[1];
    ua = dev[2];
    m = (u32 *)(ulong)dev[13];
    if (m) { ub = m[5] >> 9; uc = m[13] >> 9; }
    if (!g_ioc_geo_said) {
        g_ioc_geo_said = 1;
        printk("a5k_nandguard: IOC geometry: dev[2]=%u dev[10]=%u dev[11]=%u dev[12]=%u mumin[5]>>9=%u mumin[13]>>9=%u\n",
               ua, dev[10], dev[11], dev[12], ub, uc);
    }
    if (!ua) return 1;
    L = (cmd == NIOC_LERASE) ? kb[1] : udiv32(kb[1], ua);
    span = ua; if (ub > span) span = ub; if (uc > span) span = uc;
    if (lovl_span_hits((u64)L * ua, span)) return 1;
    if (ub && lovl_span_hits((u64)L * ub, span)) return 1;
    return 0;
}
int lovl_ioc_hook(int bd, u32 *ic, int r2, int r3);
int lovl_ioc_hook(int bd, u32 *ic, int r2, int r3)
{
    u32 *dev, cmd, val = 0;
    g_ioc_n++;
    if (!g_lovl_on || !ic) return g_ioc_orig(bd, ic, r2, r3);
    cmd = ic[0];
    if (cmd != NIOC_LERASE && cmd != NIOC_LERASE_SCT) return g_ioc_orig(bd, ic, r2, r3);
    dev = *(u32 **)(ulong)(*(u32 *)(ulong)(bd + 4));
    if (!dev) return g_ioc_orig(bd, ic, r2, r3);         /* the original returns -ENODEV */
    if (!ioc_may_hit(dev, cmd, ic[1], &val)) return g_ioc_orig(bd, ic, r2, r3);
    if (!g_ioc_rej++)
        printk("a5k_nandguard: *** logical erase ioctl %#x (arg %u) REJECTED: target may touch overlay sectors %u..%u ***\n",
               cmd, val, g_lovl_start, g_lovl_start + g_lovl_nsect - 1);
    return -22;
}
/* Resolve, byte-check and prepare the muminblk_ioctl wrapper; appended to g_hk[] so it is part
 * of the same all-or-nothing stop_machine install. <0 = refuse to load. */
static int lovl_ioc_init(void)
{
    ulong a = kallsyms_lookup_name("muminblk_ioctl"); u32 *p = (u32 *)(a & ~1UL);
    ks_copy_from_user = (void *)kallsyms_lookup_name("__copy_from_user");
    if (!a || (a & 1UL) || !ks_copy_from_user || p[0] != 0xe1a0c00du || p[1] != 0xe92dd878u) {
        printk("a5k_nandguard: LOVL muminblk_ioctl %08lx (cfu %p) prologue/resolve unexpected -- not loading\n",
               a, (void *)ks_copy_from_user);
        return -22;
    }
    if (g_nhk >= (int)(sizeof(g_hk) / sizeof(g_hk[0]))) { printk("a5k_nandguard: LOVL hook table full -- not loading\n"); return -22; }
    g_ioc_orig = (void *)make_stub(a);
    if (!g_ioc_orig) return -12;
    g_hk[g_nhk].name = "muminblk_ioctl"; g_hk[g_nhk].fn = (void *)lovl_ioc_hook; g_hk[g_nhk].addr = p; g_hk[g_nhk].on = 0; g_nhk++;
    printk("a5k_nandguard: LOVL ioctl guard prepared (muminblk_ioctl @ %08lx): logical erases into the overlay are rejected\n", a);
    return 0;
}
/* 0 = hook prepared (overlay on or tap-only); <0 = refuse to load */
static int lovl_init(void)
{
    ulong a = kallsyms_lookup_name("muminblk_request"); u32 *p = (u32 *)(a & ~1UL); u8 *h = g_sds_bounce; u32 i;
    static const char M[12] = { 'A','5','K','L','O','V','L','0','1',0,0,0 };
    if (!a || p[0] != 0xe1a0c00du || (p[1] & 0xffff0000u) != 0xe92d0000u) {
        printk("a5k_nandguard: LOVL muminblk_request %08lx prologue unexpected -- not loading\n", a); return -22; }
    g_mbr_orig = (void *)make_stub(a);
    if (!g_mbr_orig) return -12;
    g_hk[g_nhk].name = "muminblk_request"; g_hk[g_nhk].fn = (void *)lovl_hook; g_hk[g_nhk].addr = p; g_hk[g_nhk].on = 0; g_nhk++;
    g_lovl_on = 0;
    if (!g_sds_cfg.lovl_lba) { printk("a5k_nandguard: LOVL off (tap only)\n"); return 0; }
    if (cio(3, g_sds_bdev, g_sds_cfg.lovl_lba, 1, h, 0, TMO_INIT) != 0) return -5;
    for (i = 0; i < 12; i++) if (h[i] != (u8)M[i]) { printk("a5k_nandguard: LOVL no image header at lba %u -- not loading\n", g_sds_cfg.lovl_lba); return -19; }
    if ((h[12] | h[13] << 8 | h[14] << 16 | (u32)h[15] << 24) != g_sds_cfg.lovl_lba ||
        (h[16] | h[17] << 8 | h[18] << 16 | (u32)h[19] << 24) != g_sds_cfg.lovl_start ||
        (h[20] | h[21] << 8 | h[22] << 16 | (u32)h[23] << 24) != g_sds_cfg.lovl_nsect || !g_sds_cfg.lovl_nsect) {
        printk("a5k_nandguard: LOVL image header mismatch -- not loading\n"); return -19; }
    g_lovl_data = g_sds_cfg.lovl_lba + 8; g_lovl_start = g_sds_cfg.lovl_start; g_lovl_nsect = g_sds_cfg.lovl_nsect;
    for (i = 0; i < 512; i++) g_ohdr[i] = h[i];       /* clearing the flush marker restores exactly this */
    if (h[OHDR_MARK] == 'A' && h[OHDR_MARK + 1] == '5' && h[OHDR_MARK + 3] == 'F' && h[OHDR_MARK + 4] == 'L')
        printk("a5k_nandguard: LOVL *** overlay header carries a flush-in-progress marker from an earlier session "
               "(image may be torn; the launcher should fsck/re-enroll) -- kept as found ***\n");
    { int ir = lovl_ioc_init(); if (ir != 0) return ir; }   /* overlay on => the ioctl guard is mandatory */
    g_lovl_on = 1;
    printk("a5k_nandguard: LOVL on: sectors %u..%u -> card lba %u\n", g_lovl_start, g_lovl_start + g_lovl_nsect - 1, g_lovl_data);
    return 0;
}
/* Open the card and PROVE the extent. 0 = ready; <0 = nothing touched, do not load. */
static int sds_init(void)
{
    void *bd; u8 *h; u32 i, hb, hl; int r;
    ks_blkdev_get      = (void *)kallsyms_lookup_name("blkdev_get_by_dev");
    ks_bio_alloc       = (void *)kallsyms_lookup_name("bio_alloc");
    ks_bio_add_page    = (void *)kallsyms_lookup_name("bio_add_page");
    ks_submit_bio      = (void *)kallsyms_lookup_name("submit_bio");
    ks_bio_put         = (void *)kallsyms_lookup_name("bio_put");
    ks_vmalloc_to_page = (void *)kallsyms_lookup_name("vmalloc_to_page");
    ks_msleep          = (void *)kallsyms_lookup_name("msleep");
    ks_lld_mutex       = (void *)kallsyms_lookup_name("boss_lld_udm_mutex");
    ks_blkdev_put      = (void *)kallsyms_lookup_name("blkdev_put");
    if (!ks_blkdev_get || !ks_bio_alloc || !ks_bio_add_page || !ks_submit_bio || !ks_bio_put ||
        !ks_vmalloc_to_page || !ks_msleep || !ks_lld_mutex || !ks_blkdev_put) {
        printk("a5k_nandguard: SDSTORE helper resolve failed\n"); return -2;
    }
    g_sds_bounce = (u8 *)k_vmalloc(PPB * SDS_REC_SZ);
    if (!g_sds_bounce) { printk("a5k_nandguard: SDSTORE bounce alloc failed\n"); return -12; }
    g_sds_base = g_sds_cfg.base_lba;
    bd = ks_blkdev_get(g_sds_cfg.dev, 3 /* FMODE_READ|FMODE_WRITE */, 0);
    if ((ulong)bd >= (ulong)-4095) {
        printk("a5k_nandguard: SDSTORE no SD card (blkdev_get %x -> %ld) -- not loading, stock behaviour\n",
               g_sds_cfg.dev, (long)bd);
        k_vfree(g_sds_bounce); g_sds_bounce = 0; return -19;
    }
    g_sds_bdev = bd;
    for (i = 0; i < NROWS / 32; i++) g_have[i] = 0;
    h = g_sds_bounce;
    if ((r = cio(3, g_sds_bdev, g_sds_base, SDS_HDR_SECT, h, 0, TMO_INIT)) != 0) {
        printk("a5k_nandguard: SDSTORE header read at lba %u %s -- not loading\n",
               g_sds_base, r == -2 ? "TIMED OUT (bio still in flight)" : "failed");
        goto bad;
    }
    for (i = 0; i < 12; i++) if (h[i] != (u8)SDS_MAGIC[i]) goto nohdr;
    hb = h[12] | (h[13] << 8) | (h[14] << 16) | ((u32)h[15] << 24);
    hl = h[16] | (h[17] << 8) | (h[18] << 16) | ((u32)h[19] << 24);
    if (hb != g_sds_base || hl < SDS_NEED_SECT) {
        printk("a5k_nandguard: SDSTORE header mismatch (hdr lba %u len %u; cfg lba %u need %u)\n",
               hb, hl, g_sds_base, (u32)SDS_NEED_SECT);
        goto bad;
    }
    printk("a5k_nandguard: SDSTORE ready: dev %x lba %u len %u sectors (%u rows x %u B)\n",
           g_sds_cfg.dev, g_sds_base, hl, (u32)NROWS, (u32)SDS_REC_SZ);
    return 0;
nohdr:
    printk("a5k_nandguard: SDSTORE no A5KEMUNAND01 header at lba %u -- not loading, stock behaviour\n", g_sds_base);
bad:
    g_overflow = 0;                         /* extent unproven: never write there */
    return -19;                             /* load_refuse() puts the handle (rei/E5) and the bounce */
}

/* === CARD AWAY worker (see the CARD AWAY note above) =============================== */
static void *(*ks_kthread_create)(int (*fn)(void *), void *data, int node, const char *fmt, ...);
static void  (*ks_get_random_bytes)(void *buf, int n);
static int   (*ks_kthread_stop)(void *task);
static u32 hdr32(const u8 *h, u32 o) { return h[o] | (h[o + 1] << 8) | (h[o + 2] << 16) | ((u32)h[o + 3] << 24); }
#define HDR_NONCE 0x20                             /* store header: per-session nonce (8 bytes) */

/* the card in bd is OUR store of THIS session: store header + self-LBA + length + nonce,
 * and the overlay header. 1 = proven, 0 = a different/unknown card, -1 = could not read. */
static int card_is_ours(void *bd, u8 *buf)
{
    static const char LM[12] = { 'A','5','K','L','O','V','L','0','1',0,0,0 };
    u32 i;
    if (cio(1, bd, g_sds_base, 1, buf, 0, TMO_WORKER) != 0) return -1;
    for (i = 0; i < 12; i++) if (buf[i] != (u8)SDS_MAGIC[i]) return 0;
    if (hdr32(buf, 12) != g_sds_base || hdr32(buf, 16) < SDS_NEED_SECT ||
        hdr32(buf, HDR_NONCE) != g_nonce[0] || hdr32(buf, HDR_NONCE + 4) != g_nonce[1]) return 0;
    if (g_lovl_on) {
        if (cio(1, bd, g_sds_cfg.lovl_lba, 1, buf, 0, TMO_WORKER) != 0) return -1;
        for (i = 0; i < 12; i++) if (buf[i] != (u8)LM[i]) return 0;
        if (hdr32(buf, 12) != g_sds_cfg.lovl_lba || hdr32(buf, 16) != g_lovl_start || hdr32(buf, 20) != g_lovl_nsect) return 0;
    }
    return 1;
}
/* copy up to PPB dirty rows (one run of adjacent rows = one bio) to the card. 1 = did work. */
static int flush_rows(void)
{
    static u32 cur;
    u32 w, row0 = 0, n = 0, i, slot[PPB], gen[PPB]; void *bd; int e;
    sds_lock();
    if (!g_mndirty || g_cs != CS_UP || !g_sds_bdev || g_card_err || g_overflow) { sds_unlock(); return 0; }
    for (w = 0; w < NROWS / 32 && !n; w++) {           /* next dirty row from the cursor */
        u32 wi = (cur + w) & (NROWS / 32 - 1);
        if (g_mdirty[wi]) for (i = 0; i < 32; i++) if ((g_mdirty[wi] >> i) & 1) { row0 = wi * 32 + i; n = 1; break; }
    }
    if (!n) { sds_unlock(); return 0; }
    while (n < PPB && row0 + n < NROWS && ((row0 + n) & (PPB - 1)) && mdirty(row0 + n) && g_mslot[row0 + n]) n++;
    for (i = 0; i < n; i++) {
        u32 s = g_mslot[row0 + i] - 1; u8 *r = g_wbounce + i * SDS_REC_SZ;
        mcpy(r, mslotp(s), PAGE_SZ + OOB_SZ); mset(r + PAGE_SZ + OOB_SZ, 0, SDS_REC_SZ - PAGE_SZ - OOB_SZ);
        slot[i] = s; gen[i] = g_mgen[s];
    }
    bd = g_sds_bdev; g_cref++;
    cur = row0 >> 5;
    sds_unlock();
    e = cio(1, bd, sds_lba(row0), n * SDS_REC_SECT, g_wbounce, 1, TMO_WORKER);
    sds_lock();
    g_cref--;
    if (e == 0) {
        for (i = 0; i < n; i++)                        /* clean only if the row was not rewritten meanwhile */
            if (g_mslot[row0 + i] == slot[i] + 1 && g_mgen[slot[i]] == gen[i]) clr_mdirty(row0 + i);
    } else g_card_err = 1;
    sds_unlock();
    return 1;
}
/* copy dirty overlay sectors to the card (runs of up to 256). 1 = did work. */
/* Overlay backlog flush with a "flush in progress" marker in the overlay header sector
 * (offset OHDR_MARK: "A5KFLUSH", u32 dirty sectors at start, u32 nonce[0]). The backlog is written
 * in ascending sector order, not in the order the filesystem wrote it, so a power cut mid-flush can
 * leave a torn FAT: the marker is written (and completed) BEFORE the first backlog sector and
 * cleared only after the last one completed. A launcher that finds the marker must treat the image
 * as possibly torn (fsck or re-enroll). Write-through while UP needs no marker (in order, like the
 * stock sync mount). g_olk held by the caller. 0 = ok. */
static int ohdr_write(int who, void *bd, int mark, u32 tmo)
{
    u32 i;
    for (i = 0; i < 512; i++) g_ohbuf[i] = g_ohdr[i];
    if (mark) {
        static const char FM[8] = { 'A','5','K','F','L','U','S','H' };
        for (i = 0; i < 8; i++) g_ohbuf[OHDR_MARK + i] = (u8)FM[i];
        for (i = 0; i < 4; i++) { g_ohbuf[OHDR_MARK + 8 + i] = (u8)(g_ondirty >> (i * 8)); g_ohbuf[OHDR_MARK + 12 + i] = (u8)(g_nonce[0] >> (i * 8)); }
    }
    return cio(who, bd, g_sds_cfg.lovl_lba, 1, g_ohbuf, 1, tmo);
}
static int flush_ovl(int who, u32 tmo)
{
    u32 s, n, did = 0; void *bd;
    if (!g_lovl_on) return 0;
    olock();
    for (s = 0; s < g_lovl_nsect && g_ondirty && did < 16; s++) {
        if (!(g_odirty[s >> 5] >> (s & 31) & 1)) { if (!g_odirty[s >> 5]) s |= 31; continue; }
        for (n = 1; n < 256 && s + n < g_lovl_nsect && odirty(s + n); n++) ;
        if (!(bd = cref_get())) break;
        if (!g_omark) {
            if (ohdr_write(who, bd, 1, tmo) != 0) { cref_put(); g_card_err = 1; break; }
            g_omark = 1; g_omarks++;
        }
        if (cio(who, bd, g_lovl_data + s, n, g_om + s * 512u, 1, tmo) != 0) { cref_put(); g_card_err = 1; break; }
#ifdef A5K_TEST_CARDW_DELAY_MS                       /* TEST builds only (boot/0026 s4): widen the power-cut window */
        ks_msleep(A5K_TEST_CARDW_DELAY_MS);
#endif
        cref_put();
        while (n--) clr_odirty(s++);
        s--; did++;
    }
    if (g_omark && !g_ondirty && (bd = cref_get()) != 0) {   /* backlog complete: clear the marker */
        if (ohdr_write(who, bd, 0, tmo) == 0) g_omark = 0; else g_card_err = 1;
        cref_put();
        did++;
    }
    ounlock();
    return did != 0;
}
/* grow the row mirror ahead of demand (vmalloc may reclaim: no lock held here) */
static void mir_grow(void)
{
    u8 *p; u32 i, k;
    for (k = 0; k < 4 && g_mnch < MIR_MAXCH && g_mnfree < MIR_CH; k++) {
        p = (u8 *)k_vmalloc(MIR_CH * MIR_SLOT);
        if (!p) return;
        sds_lock();
        g_mch[g_mnch] = p;
        for (i = 0; i < MIR_CH; i++) g_mfree[g_mnfree++] = (unsigned short)(g_mnch * MIR_CH + i);
        g_mnch++;
        sds_unlock();
    }
}
#define VOK_MS 15000u                              /* a granted ownership check is used within this time */
static void try_return(void)
{
    void *bd = ks_blkdev_get(g_sds_cfg.dev, 3 /* FMODE_READ|FMODE_WRITE */, 0);
    int r;
    if ((ulong)bd >= (ulong)-4095) { g_vreq = 0; g_vok = 0; return; }   /* not there (yet): a pending check is void */
    if (!disk_alive(bd)) { ks_blkdev_put(bd, 3); g_vreq = 0; g_vok = 0; return; }
    r = card_is_ours(bd, g_wbounce);
    if (r < 0) { ks_blkdev_put(bd, 3); return; }       /* not readable yet: retry */
    if (r == 0) {
        ks_blkdev_put(bd, 3);                          /* nothing was written to it */
        go_detached("a different card (or another session's store) was inserted");
        return;
    }
    /* M3: headers and nonce match, but a computer may have deleted / moved the files (the headers
     * survive that) or the card may have been formatted. Nothing is written until user space has
     * re-resolved both files and found the same extents (proc "verified <token>"). */
    if (!(g_vreq && g_vok == g_vtok && now_ms() - g_vok_ms < VOK_MS)) {
        ks_blkdev_put(bd, 3);
        if (!g_vreq || (g_vok == g_vtok && now_ms() - g_vok_ms >= VOK_MS)) {
            g_vok = 0; g_vtok++; g_vreq = 1;
            printk("a5k_nandguard: CARD BACK #%u pending: headers and session nonce match; waiting for the file-system ownership "
                   "check of both files (token %u, a5kstore watch) before any write\n", g_n_back + 1, g_vtok);
        }
        return;
    }
    sds_lock();
    if (g_susp || g_overflow || g_cs != CS_AWAY || g_req_det || g_hold) { sds_unlock(); ks_blkdev_put(bd, 3); return; }   /* a suspend / detach / hold began meanwhile */
    g_sds_bdev = bd; g_card_err = 0; g_cs = CS_UP; g_n_back++; g_back_verify = 1; g_vreq = 0;
    sds_unlock();
    printk("a5k_nandguard: CARD BACK #%u after ~%u ms: store + overlay headers and session nonce match, file-system ownership verified (token %u); flushing %u rows, %u overlay sectors\n",
           g_n_back, g_away_ms, g_vtok, g_mndirty, g_ondirty);
}
/* M4 diagnostics / signal: open count of the card disk (struct block_device: bd_dev @0, bd_openers @4,
 * bd_part_count @0x54, bd_disk @0x5c = BD_DISK), sampled by the worker while it holds the handle. */
static volatile int g_bdo, g_bdo_pc, g_bdo_base = -1, g_bdo_said, g_bdo_hi;
static volatile u32 g_probe_ms;                    /* the ownership checker has the disk open ("probe"), 5 s at most */
/* openers allowed above the base: the checker's own short read-only open while it says so */
static int bdo_allow(void) { u32 p = g_probe_ms; return p && now_ms() - p < 5000u ? 1 : 0; }
/* Check the current opener count under sds_lock, before the drain drops its
 * handle. The worker's previous sample can predate a new opener. */
static int usb_drain_idle(void *bd)
{
    int base = g_bdo_base;
    return bd && *(u32 *)bd == g_sds_cfg.dev && base > 0 &&
           *(volatile int *)((u8 *)bd + 4) == base && !bdo_allow();
}
static void bdo_sample(void *bd)
{
    if (!bd || *(u32 *)bd != g_sds_cfg.dev) { g_bdo = -1; return; }
    g_bdo = *(int *)((u8 *)bd + 4); g_bdo_pc = *(int *)((u8 *)bd + 0x54);
}
/* The worker runs this between its own operations, so every prior local
 * card open is closed before it can acknowledge the terminal transition. */
static void strict_detach(int purpose)
{
    int usb = purpose == DRAIN_USB;
    volatile u32 *state = usb ? &g_usb_state : &g_format_state;
    int detached = detach_card(usb ? "explicit USB detach" : "explicit Format detach", purpose);
    int ready;
    sds_lock();
    ready = detached && g_cs == CS_DET && !g_overflow && !g_susp &&
            !g_bio_timed_out && !g_cref && !g_drop_pending && !g_sds_bdev;
    if (usb)
        ready = ready && !g_usb_invalidated && !g_omark && !g_mndirty && !g_ondirty;
    *state = ready ? FORMAT_READY : FORMAT_FAILED;
    sds_unlock();
    __sync_lock_release(&g_drain_owner);
    printk("a5k_nandguard: %s drain %s (detached=%d, timed-out bio=%u)\n",
           usb ? "USB" : "Format", ready ? "ready" : "failed", detached, g_bio_timed_out);
}

int sds_worker(void *arg);
int sds_worker(void *arg)
{
    (void)arg;
    for (;;) {
        u32 nap = 200;
        if (g_format_state == FORMAT_WAITING) { strict_detach(DRAIN_FORMAT); continue; }
        if (g_usb_state == FORMAT_WAITING) { strict_detach(DRAIN_USB); continue; }
        if (g_overflow) {                              /* LATCHED: give the card back to the camera, idle */
            if (g_sds_bdev) go_away("latched");
            ks_msleep(1000); continue;
        }
        if (g_req_det && g_cs != CS_DET) {             /* M1: user space asked (proc "detach") */
            go_detached(g_req_why[0] ? g_req_why : "requested from user space");
            continue;
        }
        if (g_susp) { ks_msleep(50); continue; }
        if (g_cs == CS_DET) { ks_msleep(1000); continue; }   /* DETACHED: never touch the card again */
        if (g_cs == CS_UP) {
            if (g_hold) { go_away(g_hold_why[0] ? g_hold_why : "card handed over (user space)"); continue; }
            if (g_card_err || !disk_alive(g_sds_bdev)) { go_away(g_card_err ? "card I/O error" : "card disk deleted"); continue; }
            {   /* M4: the card disk gained an opener (the USB mass-storage gadget opens it to export it) */
                void *bd = cref_get(); int o, b;
                if (bd) { bdo_sample(bd); cref_put(); }
                o = g_bdo; b = g_bdo_base;
                if (o >= 0 && b < 0) g_bdo_base = o;
#ifndef A5K_BDO_DIAG_ONLY
                /* 3 samples in a row (~0.6 s): a stray short open (a shell `dd`, the launcher of
                 * an earlier run) is not a hand-over; the export lasts as long as the cable */
                else if (o >= 0 && o > b + bdo_allow() && ++g_bdo_hi >= 3) {
                    g_bdo_hi = 0;
                    printk("a5k_nandguard: CARD HANDED OVER: the card disk gained an opener (open count %d, was %d; "
                           "USB mass storage exports the card this way) -- stopping card writes\n", o, b);
                    go_away("card opened by another driver (USB mass storage)");
                    g_hold = 2;                        /* released when the open count is back (worker, AWAY) */
                    continue;
                }
#endif
                else {
                    if (o >= 0 && o <= b + bdo_allow()) g_bdo_hi = 0;
                    if (o >= 0 && o != b && g_bdo_said != o) { g_bdo_said = o; printk("a5k_nandguard: card disk open count %d (base %d)\n", o, b); }
                }
            }
            mir_grow();
#ifdef A5K_TEST_NO_WORKER_OVL                   /* TEST build (boot/0026 s4 case b2): leave the overlay backlog to the suspend */
            if (flush_rows()) nap = 1;
#else
            if (flush_ovl(1, TMO_WORKER) | flush_rows()) nap = 1;
#endif
            else if (g_back_verify && !g_mndirty && !g_ondirty && !g_card_err) {
                void *bd = cref_get(); int r = bd ? card_is_ours(bd, g_wbounce) : -1;
                if (bd) cref_put();
                if (r == 1) { g_back_verify = 0; g_episode = 0; g_hchk_ms = now_ms(); printk("a5k_nandguard: CARD BACK #%u: backlog flushed, headers read back OK (wr %u)\n", g_n_back, g_sds_wr); }
                else if (r == 0) go_detached("store header changed after the return flush");
                else g_card_err = 1;
            } else if (!g_card_err && now_ms() - g_hchk_ms >= 10000u) {   /* M2: both headers, every 10 s while UP */
                void *bd = cref_get(); int r = bd ? card_is_ours(bd, g_wbounce) : -1;
                if (bd) cref_put();
                g_hchk_ms = now_ms(); g_hdrchk++;
                if (r == 0) go_detached("the store or overlay header on the card changed while the session was writing it");
                else if (r < 0 && bd) g_card_err = 1;
            }
        } else {                                       /* AWAY */
            /* the deadline is checked before AND after a return attempt, so an attempt that blocks
             * (blkdev open / identity read of a card that is half there) cannot push DETACHED out
             * by more than its own duration; the attempt itself never holds a lock the leaves take */
            if (have_clock()) g_away_ms = now_ms() - g_away_t0;   /* real time */
            else g_away_ms += nap;                     /* fallback: loop count (runs slow) */
            if (g_hold == 2) {                         /* M4 hand-over: ends when the extra opener is gone */
                void *bd = ks_blkdev_get(g_sds_cfg.dev, 3, 0);
                if ((ulong)bd < (ulong)-4095) {
                    if (disk_alive(bd)) {
                        bdo_sample(bd);                /* includes our own open, as the base does */
                        if (g_bdo >= 0 && g_bdo <= g_bdo_base + bdo_allow()) {
                            g_hold = 0;
                            printk("a5k_nandguard: CARD HAND-OVER ended (open count %d, base %d): return attempts resume (headers, nonce, ownership check)\n", g_bdo, g_bdo_base);
                        }
                    }
                    ks_blkdev_put(bd, 3);
                }
            }
            if (g_away_ms <= A5K_AWAY_MS && g_away_ms >= g_settle_ms && !g_hold) {
                u32 t = now_ms();
                try_return();
                g_ret_last = now_ms() - t; g_ret_n++;
                if (g_ret_last > g_ret_max) g_ret_max = g_ret_last;
                if (have_clock()) g_away_ms = now_ms() - g_away_t0;
            }
#ifdef A5K_AWAY_DIAG
            { static u32 said; if (g_away_ms / 10000u != said) { said = g_away_ms / 10000u;
                printk("a5k_nandguard: AWAY diag: away %u ms by the %s clock; monotonic %u ms, jiffies %u ms; %u return attempts, longest %u ms, last %u ms\n",
                       g_away_ms, clock_name(), mono_ms() - g_away_m0, jif_ms() - g_away_j0, g_ret_n, g_ret_max, g_ret_last); } }
#endif
            if (g_cs == CS_AWAY && g_away_ms > A5K_AWAY_MS) {
                go_detached("card away longer than the timeout");
                printk("a5k_nandguard: CARD DETACHED timing: away %u ms by the %s clock (monotonic %u ms, jiffies %u ms), timeout %u ms, %u return attempts (longest %u ms)\n",
                       g_away_ms, clock_name(), mono_ms() - g_away_m0, jif_ms() - g_away_j0, A5K_AWAY_MS, g_ret_n, g_ret_max);
            }
        }
        ks_msleep(nap);
    }
    return 0;
}
/* load-time: nonce into the store header, overlay mirror, initial row mirror, worker thread.
 * 0 = ready, <0 = refuse to load (nothing patched yet). */
static int away_init(void)
{
    u8 *h = g_sds_bounce; u32 i;
    u8 *disk = *(u8 **)((u8 *)g_sds_bdev + BD_DISK);
    ks_blkdev_put       = (void *)kallsyms_lookup_name("blkdev_put");
    ks_kthread_create   = (void *)kallsyms_lookup_name("kthread_create_on_node");
    ks_wake             = (void *)kallsyms_lookup_name("wake_up_process");
    ks_get_random_bytes = (void *)kallsyms_lookup_name("get_random_bytes");
    ks_kthread_stop     = (void *)kallsyms_lookup_name("kthread_stop");
    ks_get_jiffies_64   = (void *)kallsyms_lookup_name("get_jiffies_64");
    ks_jiffies_to_msecs = (void *)kallsyms_lookup_name("jiffies_to_msecs");
    if (!ks_get_jiffies_64 || !ks_jiffies_to_msecs) { ks_get_jiffies_64 = 0; ks_jiffies_to_msecs = 0; }
    ks_ktime_get_ts     = (void *)kallsyms_lookup_name("ktime_get_ts");
    if (!ks_blkdev_put || !ks_kthread_create || !ks_wake || !ks_get_random_bytes || !ks_kthread_stop) { printk("a5k_nandguard: AWAY resolve failed\n"); return -2; }
    /* struct offsets (3.0.27 disassembly): the held disk must be the card disk, registered */
    if (!disk || *(int *)disk != (int)(g_sds_cfg.dev >> 20) || !(*(u32 *)(disk + GD_FLAGS) & GENHD_FL_UP)) {
        printk("a5k_nandguard: AWAY gendisk check failed (disk %p major %d flags %x) -- not loading\n",
               disk, disk ? *(int *)disk : -1, disk ? *(u32 *)(disk + GD_FLAGS) : 0);
        return -22;
    }
    g_wbounce = (u8 *)k_vmalloc(PPB * SDS_REC_SZ);
    if (!g_wbounce) return -12;
    g_ohbuf = (u8 *)k_vmalloc(4096);
    if (!g_ohbuf) return -12;
    for (i = 0; i < MIR_INIT; i++) {
        u8 *p = (u8 *)k_vmalloc(MIR_CH * MIR_SLOT); u32 k;
        if (!p) return -12;
        g_mch[g_mnch] = p;
        for (k = 0; k < MIR_CH; k++) g_mfree[g_mnfree++] = (unsigned short)(g_mnch * MIR_CH + k);
        g_mnch++;
    }
    for (i = 0; i < NROWS; i++) g_mslot[i] = 0;
    for (i = 0; i < NROWS / 32; i++) g_mdirty[i] = 0;
    g_mndirty = g_ncardonly = g_mevict = 0;
    if (g_lovl_on) {                                   /* the whole image into RAM */
        g_om = (u8 *)k_vmalloc(g_lovl_nsect * 512u);
        g_odirty = (u32 *)k_vmalloc(((g_lovl_nsect + 31) / 32) * 4u);
        if (!g_om || !g_odirty) { printk("a5k_nandguard: AWAY overlay mirror alloc (%u KB) failed -- not loading\n", g_lovl_nsect / 2); return -12; }
        for (i = 0; i < (g_lovl_nsect + 31) / 32; i++) g_odirty[i] = 0;
        g_ondirty = 0;
        if (cio(3, g_sds_bdev, g_lovl_data, g_lovl_nsect, g_om, 0, TMO_INIT) != 0) { printk("a5k_nandguard: AWAY overlay image read failed -- not loading\n"); return -5; }
    }
    /* per-session nonce: proves on return that the card is this session's store */
    ks_get_random_bytes(g_nonce, 8);
    if (cio(3, g_sds_bdev, g_sds_base, 1, h, 0, TMO_INIT) != 0) return -5;
    for (i = 0; i < 8; i++) h[HDR_NONCE + i] = (u8)(g_nonce[i >> 2] >> ((i & 3) * 8));
    if (cio(3, g_sds_bdev, g_sds_base, 1, h, 1, TMO_INIT) != 0) { printk("a5k_nandguard: AWAY nonce write failed -- not loading\n"); return -5; }
    for (i = 0; i < 512; i++) h[i] = 0;
    if (cio(3, g_sds_bdev, g_sds_base, 1, h, 0, TMO_INIT) != 0 || hdr32(h, HDR_NONCE) != g_nonce[0] || hdr32(h, HDR_NONCE + 4) != g_nonce[1]) {
        printk("a5k_nandguard: AWAY nonce read-back failed -- not loading\n"); return -5; }
    g_wtask = ks_kthread_create(sds_worker, 0, -1, "a5k_sdstore");   /* created, not started: */
    if ((ulong)g_wtask >= (ulong)-4095) { g_wtask = 0; printk("a5k_nandguard: AWAY worker thread failed -- not loading\n"); return -12; }
    /* woken by away_start() once the hooks are live; kthread_stop()ped if a later load step fails */
    printk("a5k_nandguard: AWAY ready: overlay mirror %u KB, row mirror %u/%u rows (%u KB/chunk), away timeout %u ms (%s clock), nonce %08x%08x\n",
           g_lovl_on ? g_lovl_nsect / 2 : 0, g_mnch * MIR_CH, MIR_NSLOT, MIR_CH * MIR_SLOT / 1024, A5K_AWAY_MS, clock_name(), g_nonce[0], g_nonce[1]);
    return 0;
}
static void hb_sd(void)
{
    printk("a5k_nandguard: HB sd bios wr=%u rd=%u ioerr=%u lovl w=%u r=%u err=%u defer=%u ioc=%u rej=%u gate s=%u r=%u | card %s%s%s%s away=%u back=%u mirror %u/%u free=%u dirty=%u conly=%u evict=%u odirty=%u omark=%u/%u\n", g_sds_wr, g_sds_rd, g_sds_ioerr, g_lovl_w, g_lovl_r, g_lovl_err, g_lovl_defer, g_ioc_n, g_ioc_rej, g_gate_susp, g_gate_res,
           g_overflow ? "LATCHED" : g_cs == CS_UP ? "UP" : g_cs == CS_DET ? "DETACHED" : "AWAY",
           g_cs == CS_DET ? " (" : "", g_cs == CS_DET ? g_det_why : "", g_cs == CS_DET ? ")" : "", g_n_away, g_n_back, g_mnch * MIR_CH - g_mnfree, g_mnch * MIR_CH, g_mnfree, g_mndirty, g_ncardonly, g_mevict, g_ondirty, g_omark, g_omarks);
}
/* === /proc/a5k_emunand (see the USER-SPACE CONTROL note at latch()) ====================== */
static int   (*ks_snprintf)(char *buf, u32 n, const char *fmt, ...);
static ulong (*ks_copy_to_user)(void *to, const void *from, ulong n);
static void *(*ks_proc_create_data)(const char *name, u32 mode, void *parent, const void *fops, void *data);
static void *g_pfops[32];                          /* struct file_operations (3.0): owner, llseek, read @8, write @12, ... */
static u32   g_proc_on;
static const char *cs_name(void)
{ return g_overflow ? "LATCHED" : g_cs == CS_UP ? "UP" : g_cs == CS_DET ? "DETACHED" : "AWAY"; }
static const char *format_status(void)
{
    u32 state = g_format_state;
    __sync_synchronize();
    switch (state) {
    case FORMAT_WAITING: return "waiting";
    case FORMAT_READY: return g_cs == CS_DET && !g_overflow && !g_susp ? "ready" : "failed";
    case FORMAT_FAILED: return "failed";
    default: return "idle";
    }
}
/* The caller holds sds_lock. Only an unconsumed, clean drain is ready. */
static int usb_receipt_ready(void)
{
    return !g_usb_invalidated && g_usb_state == FORMAT_READY &&
           g_cs == CS_DET && !g_susp && !g_overflow && !g_bio_timed_out &&
           !g_cref && !g_drop_pending && !g_sds_bdev && !g_omark && !g_mndirty && !g_ondirty;
}

static int proc_line(char *b, u32 n)
{
    const char *sub = g_overflow || g_cs == CS_DET ? "-" : g_hold ? "hold" : g_vreq ? "verify" : g_back_verify ? "flush" : "-";
    const char *why = g_overflow ? g_latch_why : g_cs == CS_DET ? g_det_why : g_hold ? g_hold_why : g_cs == CS_AWAY ? g_away_why : "";
    int w = g_pinged ? (int)((now_ms() - g_ping_ms) / 1000u) : -1;
    const char *usb = "idle";
    u32 usb_seq = 0;
    if (g_usb_state != FORMAT_IDLE) {
        sds_lock();
        usb_seq = g_usb_seq;
        usb = "failed";
        if (!g_usb_invalidated && g_usb_state == FORMAT_WAITING)
            usb = "waiting";
        if (usb_receipt_ready())
            usb = "ready";
        if (!g_usb_invalidated && g_usb_state == USB_CLAIMED && !g_overflow)
            usb = "claimed";
        sds_unlock();
    }
    return ks_snprintf(b, n, "state=%s sub=%s away=%u back=%u dirty=%u odirty=%u wr=%u rd=%u hdrchk=%u vtok=%u vok=%u hold=%u watch=%d "
                       "opn=%d base=%d prb=%d awayms=%u nonce=%08x%08x usb=%s usb_seq=%08x format=%s why=%s\n",
                       cs_name(), sub, g_n_away, g_n_back, g_mndirty, g_ondirty, g_sds_wr, g_sds_rd, g_hdrchk, g_vtok, g_vok, g_hold, w,
                       g_bdo, g_bdo_base, bdo_allow(), g_cs == CS_AWAY ? g_away_ms : 0,
                       g_nonce[0], g_nonce[1], usb, usb_seq, format_status(), why ? why : "");
}
int a5k_proc_read(void *f, char *ubuf, u32 n, long long *pos);
int a5k_proc_read(void *f, char *ubuf, u32 n, long long *pos)
{
    char b[400]; int len; u32 k;
    (void)f;
    len = proc_line(b, sizeof b);
    if (len < 0) return -5;
    if (len > (int)sizeof b - 1) len = sizeof b - 1;
    if (*pos >= len) return 0;
    k = (u32)(len - *pos); if (k > n) k = n;
    if (ks_copy_to_user(ubuf, b + *pos, k)) return -14;
    *pos += k;
    return (int)k;
}
static int pfx(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static void scpy(char *d, const char *s, u32 n) { u32 i = 0; while (s[i] && i < n - 1) { d[i] = s[i]; i++; } d[i] = 0; }
/* wait (process context) until cond() holds or tmo ms passed; 1 = held */
static int pwait(int (*cond)(void), u32 tmo)
{ u32 t = 0; while (!cond() && t < tmo) { wkick(); ks_msleep(50); t += 50; } return cond(); }
static int c_det(void)  { return g_cs == CS_DET || g_overflow; }
static int c_off(void)  { return g_cs != CS_UP || g_overflow; }
static int parse_hex8(const char *s, u32 *value)
{
    u32 i, v = 0;
    for (i = 0; i < 8; i++) {
        unsigned c = s[i];
        if (c >= '0' && c <= '9') c -= '0';
        else if (c >= 'a' && c <= 'f') c = c - 'a' + 10;
        else return 0;
        v = (v << 4) | c;
    }
    *value = v;
    return 1;
}

/* The acknowledgement covers the guard's SD references only. It cannot
 * authorize export or attest to settings persistence or checker exit. */
static int usb_request_sequence(const char *b, u32 n, u32 *seq)
{
    u32 nonce[2];
    return (n == 36 || (n == 37 && b[36] == '\n')) &&
           b[10] == ' ' && b[27] == ' ' &&
           parse_hex8(b + 11, &nonce[0]) && parse_hex8(b + 19, &nonce[1]) &&
           parse_hex8(b + 28, seq) && *seq &&
           nonce[0] == g_nonce[0] && nonce[1] == g_nonce[1];
}

static int request_usb_detach(const char *b, u32 n)
{
    u32 seq;
    int rc;
    if (!usb_request_sequence(b, n, &seq)) return -22;
    if (!__sync_bool_compare_and_swap(&g_drain_owner, DRAIN_NONE, DRAIN_USB)) return -16;
    sds_lock();
    if (g_overflow || g_bio_timed_out) rc = -5;
    else if (seq <= g_usb_seq || g_cs != CS_UP || g_susp || g_usb_state == FORMAT_READY ||
             !usb_drain_idle(g_sds_bdev))
        rc = -16;
    else {
        g_usb_seq = seq;
        g_usb_invalidated = 0;
        g_usb_state = FORMAT_WAITING;
        rc = (int)n;
    }
    sds_unlock();
    if (rc < 0) __sync_lock_release(&g_drain_owner);
    else wkick();
    return rc;
}

static int cancel_usb_detach(const char *b, u32 n)
{
    u32 seq;
    int rc = -16;
    if (!usb_request_sequence(b, n, &seq)) return -22;
    sds_lock();
    if (seq == g_usb_seq && !g_usb_invalidated &&
        (g_usb_state == FORMAT_WAITING || g_usb_state == FORMAT_READY ||
         g_usb_state == USB_CLAIMED)) {
        g_usb_invalidated = 1;
        rc = (int)n;
    }
    sds_unlock();
    if (rc >= 0) wkick();
    return rc;
}

static int accept_usb_detach(const char *b, u32 n)
{
    u32 seq;
    int rc = -16;
    if (!usb_request_sequence(b, n, &seq)) return -22;
    sds_lock();
    if (seq == g_usb_seq && usb_receipt_ready()) {
        g_usb_state = USB_CLAIMED;
        rc = (int)n;
    }
    sds_unlock();
    return rc;
}

int a5k_proc_write(void *f, const char *ubuf, u32 n, long long *pos);
int a5k_proc_write(void *f, const char *ubuf, u32 n, long long *pos)
{
    char b[80]; u32 k = n < sizeof b - 1 ? n : sizeof b - 1, v = 0; const char *a;
    (void)f; (void)pos;
    if (ks_copy_from_user(b, ubuf, k)) return -14;
    b[k] = 0;
    if (pfx(b, "usb-detach")) return request_usb_detach(b, n);
    if (pfx(b, "usb-accept")) return accept_usb_detach(b, n);
    if (pfx(b, "usb-cancel")) return cancel_usb_detach(b, n);
    while (k && (b[k - 1] == '\n' || b[k - 1] == ' ' || b[k - 1] == '\r')) b[--k] = 0;
    if (pfx(b, "ping")) { g_ping_ms = now_ms(); g_pinged = 1; return (int)n; }
    if (pfx(b, "probe end")) { g_probe_ms = 0; return (int)n; }
    if (pfx(b, "probe")) { u32 t = now_ms(); g_probe_ms = t ? t : 1; return (int)n; }
    if (k == sizeof("format-detach") - 1 && pfx(b, "format-detach")) {
        u32 previous = g_format_state;
        /* The UI submits a request and polls. No storage or NAND lock here.
         * The worker rechecks these conditions under both locks. */
        if (g_bio_timed_out || g_overflow) return -5;
        if (previous == FORMAT_FAILED &&
            (g_cs != CS_UP || g_susp || *(volatile u32 *)&g_mndirty ||
             *(volatile u32 *)&g_ondirty)) return -16;
        if ((previous != FORMAT_IDLE && previous != FORMAT_FAILED) ||
            !__sync_bool_compare_and_swap(&g_drain_owner, DRAIN_NONE, DRAIN_FORMAT))
            return -16;
        if (!__sync_bool_compare_and_swap(&g_format_state, previous, FORMAT_WAITING)) {
            __sync_lock_release(&g_drain_owner);
            return -16;
        }
        wkick();
        return (int)n;
    }
    if (pfx(b, "detach")) {                            /* M1 */
        a = b[6] == ' ' ? b + 7 : "";
        if (!g_req_det) {
            scpy(g_req_why, *a ? a : "requested from user space", sizeof g_req_why);
            printk("a5k_nandguard: DETACH requested from user space (%s)\n", g_req_why);
            g_req_det = 1;
        }
        return pwait(c_det, 30000) ? (int)n : -11;    /* waits for a terminal state; I/O may still be draining */
    }
    if (pfx(b, "hold")) {
        a = b[4] == ' ' ? b + 5 : "";
        if (g_cs == CS_DET || g_overflow) return (int)n;
        scpy(g_hold_why, *a ? a : "card handed over (user space)", sizeof g_hold_why);
        if (!g_hold) { printk("a5k_nandguard: HOLD requested from user space (%s): no card write until 'release'\n", g_hold_why); g_hold = 1; }
        return pwait(c_off, 30000) ? (int)n : -11;
    }
    if (pfx(b, "release")) {                           /* a user-space hold only: the kernel's hand-over hold (2) ends by itself */
        if (g_hold == 1) { printk("a5k_nandguard: HOLD released from user space: return attempts resume (headers, nonce, ownership check)\n"); g_hold = 0; }
        wkick(); return (int)n;
    }
    if (pfx(b, "verified ")) {
        for (a = b + 9; *a >= '0' && *a <= '9'; a++) v = v * 10 + (u32)(*a - '0');
        if (!g_vreq || v != g_vtok) return -22;       /* stale or unknown token */
        g_vok_ms = now_ms(); g_vok = v;
        printk("a5k_nandguard: ownership check %u passed (user space): both files still own their extents\n", v);
        wkick(); return (int)n;
    }
    return -22;
}
/* last step of the load, cannot fail the load (an entry created earlier would dangle if a later step
 * refused). Without the node: the UI falls back to the kernel log, and a card return can never pass the
 * ownership gate, so a removal ends in DETACHED (fail-safe). */
static void proc_init(void)
{
    void *pde;
    ks_snprintf         = (void *)kallsyms_lookup_name("snprintf");
    ks_copy_to_user     = (void *)kallsyms_lookup_name("__copy_to_user");
    ks_copy_from_user   = (void *)kallsyms_lookup_name("__copy_from_user");
    ks_proc_create_data = (void *)kallsyms_lookup_name("proc_create_data");
    if (!ks_snprintf || !ks_copy_to_user || !ks_copy_from_user || !ks_proc_create_data) {
        printk("a5k_nandguard: *** PROC resolve failed: no /proc/a5k_emunand (card returns cannot be verified -> DETACHED on a removal) ***\n");
        return;
    }
    g_pfops[2] = (void *)a5k_proc_read;
    g_pfops[3] = (void *)a5k_proc_write;
    pde = ks_proc_create_data("a5k_emunand", 0100644u /* S_IFREG | 0644: root writes */, 0, g_pfops, 0);
    if (!pde) { printk("a5k_nandguard: *** PROC /proc/a5k_emunand not created (card returns cannot be verified -> DETACHED on a removal) ***\n"); return; }
    g_proc_on = 1;
    printk("a5k_nandguard: PROC /proc/a5k_emunand ready (state line; detach / hold / release / verified / ping)\n");
}
/* after the hooks are live: the card is UP, start the worker */
static void away_start(void)
{
    sds_lock(); g_cs = CS_UP; sds_unlock();
    g_wgo = 1;
    ks_wake(g_wtask);
}
/* === LOAD REFUSAL WITH A CARD BIO IN FLIGHT (docs/RE/boot/0031) ============================
 * cio() leaves a bio that has not completed within its timeout in flight (-2). That bio still
 * owns its buffer (the card DMA writes those pages when it ends) and its end_io is cio_endio,
 * which writes g_cdn: both belong to this module. A refused load frees the buffers and then the
 * kernel frees the module, so a late completion would DMA card data into freed pages and call
 * freed code (a crash needing a power cycle; no flash write). So every refusal (load_refuse)
 * first waits for the leaked bios, at most A5K_LOAD_SETTLE polls: several times the mmc_drv
 * request timeouts (1 s command, 10 s data; RE_STORAGE_USB 3.3), on top of the cio timeout
 * already spent. Still in flight after that = the module stays resident and INERT: init returns
 * 0 with nothing patched (no leaf hook, no UDIF node, no syscore hook, no worker, no
 * /proc/a5k_emunand), so the camera runs stock and the guard never writes the NAND; the buffers
 * those bios target are kept for good, the rest is freed and the card handle is put. There is no
 * "SHADOW active" line: the launcher treats the load as refused (LAUNCH.SH step 4). Load-time
 * cio() calls pass buffer bases, so a buffer is "targeted" when a leaked bio's buf equals it. */
#ifndef A5K_LOAD_SETTLE
#define A5K_LOAD_SETTLE 6000u                      /* polls of msleep(10): 20 ms each (2 jiffies at HZ 100), ~2 min */
#endif
static u32 load_bios_pending(const u8 *buf)        /* leaked bios still in flight (on buf; 0 = any buffer) */
{
    u32 i, n = 0;
    for (i = 0; i < 4 * 16; i++) {
        struct cdone *c = &g_cdn[i >> 4][i & 15];
        if (c->bio && !c->done && (!buf || c->buf == buf)) n++;
    }
    return n;
}
/* 1 = no leaked bio is in flight (the completed ones are put), 0 = still in flight after the wait */
static int load_bios_done(void)
{
    u32 i, w;
    if (!g_bio_timed_out) return 1;
    for (w = 0; w < A5K_LOAD_SETTLE && load_bios_pending(0); w++) ks_msleep(10);
    if (load_bios_pending(0)) return 0;
    ks_msleep(100);                                /* the completing context has left cio_endio */
    for (i = 0; i < 4 * 16; i++) {
        struct cdone *c = &g_cdn[i >> 4][i & 15];
        if (c->bio) { ks_bio_put(c->bio); c->bio = 0; }
    }
    g_bio_timed_out = 0;
    printk("a5k_nandguard: load: the timed-out card bio completed after %u polls of 10 ms; releasing\n", w);
    return 1;
}
static void vfree_idle(u8 *p) { if (p && !load_bios_pending(p)) k_vfree(p); }   /* else kept for good */
/* undo sds_init/away_init when a later load step refuses (nothing patched yet); a buffer that a
 * leaked bio still targets is not freed */
static void sds_release(void)
{
    u32 i;
    if (g_wtask) { ks_kthread_stop(g_wtask); g_wtask = 0; }
    if (g_sds_bdev && ks_blkdev_put) ks_blkdev_put(g_sds_bdev, 3);
    g_sds_bdev = 0;
    for (i = 0; i < g_mnch; i++) vfree_idle(g_mch[i]);
    g_mnch = g_mnfree = 0;
    vfree_idle(g_om);
    vfree_idle((u8 *)g_odirty);
    vfree_idle(g_wbounce);
    vfree_idle(g_ohbuf);
    vfree_idle(g_sds_bounce);
    g_om = 0; g_odirty = 0; g_wbounce = 0; g_sds_bounce = 0; g_ohbuf = 0;
}
/* every load refusal once sds_init has run: rc after a full release, or 0 = resident INERT */
static int load_refuse(int rc)
{
    int idle = load_bios_done();
    sds_release();
    if (idle) return rc;
    printk("a5k_nandguard: *** REFUSED (rc %d) with %u card bio(s) still in flight after the load timeout: "
           "staying resident and INERT (nothing patched, stock NAND path, no /proc/a5k_emunand; the bio "
           "buffers are kept). Power-cycle before the next launch ***\n", rc, load_bios_pending(0));
    return 0;
}

/* === SD GATE: keep the card powered until the last NAND user has suspended (docs/RE/boot/0021) ===
 * The camera's power-off is a suspend-to-RAM. After the Linux device phase, the platform
 * prepare hook (cxd90014_pm_prepare) calls udif_driver_suspend(), which walks Sony's UDIF driver
 * list BACKWARDS (newest first) and calls each driver's ops->suspend; udif_driver_resume()
 * (from cxd90014_pm_finish) walks it FORWARDS. Stock order: mmc_drv (the SD host driver; its
 * suspend unmounts the card and powers it off via mmc_hwip_system_off) comes long before
 * backup (whose suspend saves the settings file to /setting) and mumindrv (nand.ko). Once
 * mmc_drv has suspended, the host's busy flag stays set until resume and every card request
 * sleeps in mmcd_blk_request, so with this guard resident the first NAND access after it
 * (backup's save) blocks the suspend forever.
 * Fix, no code patched: move the mmc_drv node of the UDIF list so it sits right before the
 * mumindrv node, and insert our own node (ops: suspend/resume only) between the two:
 *   forward/resume : ... lld, mmc_drv, a5k_sdgate, mumindrv, b-252.., backup, ...
 *   backward/suspend: ... backup, .., b-252.., mumindrv, a5k_sdgate, mmc_drv, lld, ...
 * The UDIF core itself then calls mmc_drv's suspend/resume exactly once per cycle with its
 * usual arguments and error handling, only at a different position. mmc_drv's suspend/resume
 * path needs only gpio/clock/DMA/IRQ services (mcmn_drv's own suspend just unregisters an OSAL
 * callback), and gpio, hwtimer, dmac stay up until after lld. On resume the card comes back
 * before mumindrv_resume, which re-inits the FTL and may read pages that live on the card.
 * The gate node closes the window in between: its suspend flushes the /setting overlay backlog
 * (the card is still powered) and marks the card down (any card I/O from then on fails closed at
 * once instead of deadlocking). Since boot/0025 that suspend is the last moment card data can be
 * saved: the power-off ends the session (NOHOT). Its resume (aborted suspends only) reads the store
 * header back (this read waits for mmc_drv's deferred re-mount) and only then reopens the
 * store; a failed read or a different card latches the fail-closed flag.
 * udif_driver_add/suspend/resume and both driver nodes are identity-checked first; any
 * mismatch refuses the load (stock camera) because without the reorder a power-off would hang.
 * The list is edited under the UDIF list mutex, held from the check until the edit, which
 * happens after the leaf hooks are live: no failure path exists after the node is linked. */
#define UDIF_NODE_WORDS 25u                    /* udif driver node = 0x64 bytes */
static u32   g_gate_node[UDIF_NODE_WORDS];
static void *g_gate_ops[8];                    /* 0 init 1 exit 2 probe 3 remove 4 suspend 5 resume 6 shutdown */
static u32  *g_udif_base, *g_udif_mmc, *g_udif_nand;
static int   g_gate_held;
static void (*ks_mutex_lock)(void *);
static void (*ks_mutex_unlock)(void *);
#define UDIF_HEAD(b)  ((u32 *)((u8 *)(b) + 0x14))   /* list_head of all UDIF drivers */
#define UDIF_MTX(b)   ((void *)((u8 *)(b) + 0x1c))  /* mutex taken by add/del/suspend/resume */
static int node_named(const u32 *n, const char *s)  /* node name: char[12] at +8 */
{
    const char *p = (const char *)n + 8; int i;
    for (i = 0; i < 12; i++) { if (p[i] != s[i]) return 0; if (!s[i]) return 1; }
    return 0;
}
static const char *node_name(const u32 *n)
{
    const char *p = (const char *)n + 8; int i;
    for (i = 0; i < 12; i++) if (!p[i]) return p;
    return "?";
}
static u32 g_nohot_old, g_nohot_res, g_nohot_res_said;   /* NOHOT state (below), reported by sdgate_resume */
int sdgate_suspend(void *dev, int ch, void *data);
int sdgate_suspend(void *dev, int ch, void *data)
{
    int k;
    (void)dev; (void)ch; (void)data;
    /* the card is still powered (mmc_drv suspends right after us): persist the overlay backlog.
     * DETACHED: nothing to do (no handle, the card is not touched again); go_away() keeps the state. */
    for (k = 0; k < 64 && g_ondirty && g_cs == CS_UP && !g_card_err && !g_overflow; k++) flush_ovl(3, TMO_LEAF);
    sds_lock();
    g_susp = 1;                                   /* the worker stops re-acquiring from here on */
    if (g_usb_state != FORMAT_IDLE) g_usb_invalidated = 1;
    sds_unlock();
    go_away("warm power-off");                     /* waits for the worker's in-flight bio, puts the handle */
    g_gate_susp++;
    printk("a5k_nandguard: SDGATE suspend #%u (%s): NAND users done, card handle dropped (bios wr=%u rd=%u ioerr=%u lovl w=%u r=%u, rows dirty %u kept in RAM, overlay dirty %u, latched=%u)\n",
           g_gate_susp, g_cs == CS_DET ? "DETACHED" : "AWAY", g_sds_wr, g_sds_rd, g_sds_ioerr, g_lovl_w, g_lovl_r, g_mndirty, g_ondirty, g_overflow);
    /* the power-off ends the session (NOHOT, docs/RE/boot/0025): what is not on the card now is gone */
    if (g_ondirty)
        printk("a5k_nandguard: *** SDGATE suspend: %u /setting overlay sector(s) could NOT be written to the card (%s): "
               "they are LOST with this power-off (the next power-on is stock and starts from the card as it is) ***\n",
               g_ondirty, g_cs == CS_DET ? "card DETACHED" : (g_overflow ? "LATCHED" : "card away"));
    return 0;                                      /* never fail: a UDIF suspend error aborts the power-off */
}
int sdgate_resume(void *dev, int ch, void *data);
int sdgate_resume(void *dev, int ch, void *data)
{
    (void)dev; (void)ch; (void)data;
    /* no card I/O here: after the wake im.elf deletes and re-creates the SD gendisk; the worker
     * waits A5K_SETTLE_MS, then re-acquires and proves the card. The away clock restarts now.
     * DETACHED stays DETACHED (terminal for the session): the worker never re-acquires. */
    sds_lock(); g_away_ms = 0; g_away_t0 = now_ms(); g_away_j0 = jif_ms(); g_away_m0 = mono_ms(); g_ret_n = g_ret_max = g_ret_last = 0; g_settle_ms = A5K_SETTLE_MS; g_susp = 0; sds_unlock();
    g_gate_res++;
    /* With NOHOT a guarded power-off never comes back here through a power-on; this runs when the
     * suspend was aborted (a later UDIF node or a pending wakeup), or if a power-on resumed in place
     * despite pm.sus_error = 1 (bootloader not as inferred, or an emulator run that overrides it). */
    if (g_nohot_res != g_nohot_res_said) {
        g_nohot_res_said = g_nohot_res;
        printk("a5k_nandguard: *** NOHOT: this session RESUMED IN PLACE after the no-resume flag was set (power-off "
               "aborted after the device phase, or the power-on ignored pm.sus_error); flag restored to %u, re-armed "
               "for the next power-off ***\n", g_nohot_old);
    }
    if (g_cs == CS_DET)
        printk("a5k_nandguard: SDGATE resume #%u: card stays DETACHED (%s), session continues from RAM\n", g_gate_res, g_det_why);
    else
        printk("a5k_nandguard: SDGATE resume #%u: card stays AWAY until re-acquired and proven (settle %u ms, timeout %u ms)\n",
               g_gate_res, A5K_SETTLE_MS, A5K_AWAY_MS);
    return 0;                                      /* never fail: an error here would re-suspend mmc_drv */
}
/* Check everything, take the UDIF list mutex. 0 = ready (mutex HELD, sdgate_commit must follow);
 * <0 = refuse to load, nothing changed, mutex not held. */
static int sdgate_prepare(void)
{
    static const u32 ADD[8] = { 0xe1a0c00du, 0xe92dd8f0u, 0xe24cb004u, 0xe59f5030u,
                                0xe1a04000u, 0xe285601cu, 0xe2857014u, 0xe1a00006u };
    u32 *add = (u32 *)kallsyms_lookup_name("udif_driver_add");
    u32 *sus = (u32 *)kallsyms_lookup_name("udif_driver_suspend");
    u32 *res = (u32 *)kallsyms_lookup_name("udif_driver_resume");
    /* the driver nodes (udif_mmc in mmc_drv.ko, udif_nand in nand.ko) are data symbols, which module
     * kallsyms does not carry; they are found in the list by name AND by their ops->suspend/resume,
     * which must be exactly the (text, resolvable) mmc_suspend/mmc_resume, mumindrv_suspend/resume */
    u32 *mmc = 0, *nand = 0;
    ulong ms = kallsyms_lookup_name("mmc_suspend"), mr = kallsyms_lookup_name("mmc_resume");
    ulong ns = kallsyms_lookup_name("mumindrv_suspend"), nr = kallsyms_lookup_name("mumindrv_resume");
    u32 *b, *head, *n, **ops; u32 i, cnt = 0, imm = 0, inn = 0, nmm = 0, nnn = 0; int bad = 0;
    ks_mutex_lock   = (void *)kallsyms_lookup_name("_mutex_lock");
    ks_mutex_unlock = (void *)kallsyms_lookup_name("_mutex_unlock");
    if (!add || !sus || !res || !ms || !mr || !ns || !nr || !ks_mutex_lock || !ks_mutex_unlock ||
        (((ulong)add | (ulong)sus | (ulong)res) & 3)) {
        printk("a5k_nandguard: SDGATE resolve failed (add %p sus %p res %p mmc_suspend %08lx mumindrv_suspend %08lx) -- not loading\n",
               add, sus, res, ms, ns);
        return -2;
    }
    for (i = 0; i < 8; i++) if (add[i] != ADD[i]) bad = 1;
    b = (u32 *)(ulong)add[0x44 / 4];            /* udif_driver_add's literal: the UDIF list block */
    /* udif_driver_suspend: walks head.prev -> .prev calling ops+0x10; resume: head.next -> .next, ops+0x14 */
    if (sus[0] != 0xe1a0c00du || sus[3] != 0xe59f40e8u || sus[0xfc / 4] != (u32)(ulong)b ||
        sus[0x110 / 4] != (u32)(ulong)UDIF_MTX(b) || sus[0x40 / 4] != 0xe5944018u || sus[0x88 / 4] != 0xe5943028u ||
        sus[0x98 / 4] != 0xe5931010u || sus[0xc0 / 4] != 0xe5944004u) bad |= 2;
    if (res[0] != 0xe1a0c00du || res[4] != 0xe59f40d4u || res[0xec / 4] != (u32)(ulong)b ||
        res[0xfc / 4] != (u32)(ulong)UDIF_HEAD(b) || res[0x100 / 4] != (u32)(ulong)UDIF_MTX(b) ||
        res[0x2c / 4] != 0xe5944014u || res[0x48 / 4] != 0xe5943028u || res[0x58 / 4] != 0xe5931014u ||
        res[0xb0 / 4] != 0xe5944000u) bad |= 4;
    if (bad || (ulong)b < 0x40000000UL || ((ulong)b & 3)) {
        printk("a5k_nandguard: SDGATE UDIF core identity check failed (mask %#x) -- not loading (a power-off would hang)\n", bad);
        return -22;
    }
    g_udif_base = b; head = UDIF_HEAD(b);
    ks_mutex_lock(UDIF_MTX(b));
    for (n = (u32 *)(ulong)head[0]; n != head; n = (u32 *)(ulong)n[0]) {   /* forward walk, integrity-checked */
        u32 *nx = (u32 *)(ulong)n[0];
        if (++cnt > 512 || (ulong)nx < 0x3f000000UL || ((ulong)nx & 3) || (u32 *)(ulong)nx[1] != n) { bad = 32; break; }
        if (n == g_gate_node) { bad = 64; break; }
        ops = (u32 **)(ulong)n[10];                                   /* node+0x28 = ops */
        if ((ulong)ops < 0x3f000000UL || ((ulong)ops & 3)) continue;
        if ((ulong)ops[4] == ms || (ulong)ops[5] == mr) {             /* mmc_drv's callbacks */
            nmm++; imm = cnt; mmc = n;
            if (!node_named(n, "mmc_drv") || (ulong)ops[4] != ms || (ulong)ops[5] != mr) bad |= 8;
        }
        if ((ulong)ops[4] == ns || (ulong)ops[5] == nr) {             /* nand.ko's callbacks */
            nnn++; inn = cnt; nand = n;
            if (!node_named(n, "mumindrv") || (ulong)ops[4] != ns || (ulong)ops[5] != nr) bad |= 16;
        }
    }
    if (!bad && (nmm != 1 || nnn != 1 || inn >= imm)) bad |= 128; /* each exactly once, mumindrv older */
    if (bad) {
        ks_mutex_unlock(UDIF_MTX(b));
        printk("a5k_nandguard: SDGATE list check failed (mask %#x, %u nodes, mmc_drv x%u #%u, mumindrv x%u #%u) -- not loading\n",
               bad, cnt, nmm, imm, nnn, inn);
        return -22;
    }
    for (i = 0; i < UDIF_NODE_WORDS; i++) g_gate_node[i] = 0;
    for (i = 0; i < 8; i++) g_gate_ops[i] = 0;
    { static const char NM[12] = { 'a','5','k','_','s','d','g','a','t','e',0,0 };
      u8 *p = (u8 *)g_gate_node + 8;
      for (i = 0; i < 12; i++) p[i] = (u8)NM[i];
      p[12] = '1'; }                               /* +0x14: version string */
    g_gate_ops[4] = (void *)sdgate_suspend;
    g_gate_ops[5] = (void *)sdgate_resume;
    g_gate_node[10] = (u32)(ulong)g_gate_ops;      /* +0x28 ops; devtable/ndev/data/deps all 0 */
    g_udif_mmc = mmc; g_udif_nand = nand; g_gate_held = 1;
    printk("a5k_nandguard: SDGATE prepared: %u UDIF nodes, mmc_drv #%u (newer) -> before mumindrv #%u (prev %s), ssboot node %s\n",
           cnt, imm, inn, node_name((u32 *)(ulong)nand[1]),
           b[0x34 / 4] ? node_name((u32 *)(ulong)b[0x34 / 4]) : "-");
    return 0;
}
/* Called after the leaf hooks are live; cannot fail. Edits the list and drops the mutex. */
static void sdgate_commit(void)
{
    u32 *m = g_udif_mmc, *nd = g_udif_nand, *g = g_gate_node, *p;
    if (!g_gate_held) return;
    p = (u32 *)(ulong)m[1];                        /* unlink mmc_drv */
    p[0] = m[0]; ((u32 *)(ulong)m[0])[1] = (u32)(ulong)p;
    p = (u32 *)(ulong)nd[1];                       /* p <-> mmc_drv <-> gate <-> mumindrv */
    m[1] = (u32)(ulong)p; m[0] = (u32)(ulong)g;
    g[1] = (u32)(ulong)m; g[0] = (u32)(ulong)nd;
    nd[1] = (u32)(ulong)g; p[0] = (u32)(ulong)m;
    g_gate_held = 0;
    ks_mutex_unlock(UDIF_MTX(g_udif_base));
    printk("a5k_nandguard: SDGATE on: resume order %s, mmc_drv, a5k_sdgate, mumindrv, %s (suspend = reverse)\n",
           node_name(p), node_name((u32 *)(ulong)nd[0]));
}

/* === NO HOT RESUME after a guarded session (docs/RE/boot/0025) ==============================
 * A camera power-off is a suspend-to-RAM; at the next power-on the bootloader either resumes the
 * kept DDR image in place (HOT, boot mode 2), or restores the factory snapshot (SS, mode 11), or
 * cold-boots (mode 1). A guarded session must never be HOT-resumed: its RAM (FTL tables, the
 * guard's store state) describes NAND writes that never reached the flash, and the first device
 * run (boot/0024) showed a guarded switch-off -> switch-on hanging until a battery pull. So the
 * end of every guarded power-off arms the stock "do not resume" signal, after which the next
 * power-on rebuilds RAM (stock), and the launcher is run again to pick the settings up from the
 * card.
 * The signal: the hand-off word pm.sus_error (kernel parameter, PA 0x80021060 on firmware 1.10).
 * The kernel clears it at init (cxd90014_pm_setup) and writes 1 when the UDIF suspend fails
 * (cxd90014_pm_prepare, then powers off anyway); upm writes 1 for every cold-type off (battery,
 * heat, mode switch; k_upm_set_sus_error). The bootloader reads it at power-on [inferred: the
 * bootloader has not been dumped; RE_WARM_RESUME.md 1.3/2.1]. Writing 1 here produces exactly
 * the state of the kernel's own "suspend failed" path (warm off data + sus_error 1), and the
 * factory snapshot carries 0 in that word, so an SS boot starts clean again.
 * When: a syscore_ops suspend hook. suspend_enter runs ops->prepare (cxd90014_pm_prepare ->
 * udif_driver_suspend: backup's settings save to the card, then a5k_sdgate's flush and AWAY),
 * dpm_suspend_noirq, disable_nonboot_cpus, irqs off, syscore_suspend, and then ops->enter
 * (cxd90014_pm_enter -> sleep code -> p0.10 low). So the hook runs after the save has reached the
 * card and before the power line drops; nothing between them touches the word. No NAND write,
 * no printk (irqs off, one CPU). If the power-off does not happen after all (wakeup pending:
 * pm_enter is skipped), syscore_resume puts the old value back and the next power-off arms it
 * again. syscore_shutdown (kernel reboot / power-off) sets it too.
 * Load-time checks (all must pass, or the module refuses to load and the camera stays stock):
 * cxd90014_pm_prepare and cxd90014_pm_setup are the expected code, both address the same
 * parameter block, its pm.sus_error and pm.resume PAs are set and lie in one page of lowmem,
 * and the pm.resume word holds an entry of the stock cpu_resume stub chain.
 * The checks live in a5k_nohot.h, shared with the one-shot device check module a5k_nohotprobe.c
 * (docs/RE/boot/0026), so the probe and the guard arm the word under identical conditions. */
struct a5k_syscore_ops {                       /* include/linux/syscore_ops.h (3.0): list_head + 3 hooks */
    u32 node[2];
    int  (*suspend)(void);
    void (*resume)(void);
    void (*shutdown)(void);
};
static struct a5k_syscore_ops g_nohot_ops;
static volatile u32 *g_nohot_word;             /* lowmem VA of pm.sus_error (VA = PA - 0x40000000, as the kernel) */
static u32 g_nohot_pa, g_nohot_set, g_nohot_vec, g_nohot_kind;   /* vec / kind: logged at arming (docs/RE/boot/0032) */
static void (*ks_register_syscore_ops)(struct a5k_syscore_ops *ops);
int nohot_suspend(void);
int nohot_suspend(void)
{
    g_nohot_old = *g_nohot_word;
    *g_nohot_word = 1;                         /* the kernel's own "suspend failed: do not resume" value */
    g_nohot_set++;
    return 0;                                  /* never fail: a syscore error aborts the power-off */
}
void nohot_resume(void);
void nohot_resume(void)
{
    /* reached only if this power-off did not happen (pm_enter skipped), or if a power-on resumed
     * the image in place despite the flag: the old value goes back; the next power-off re-arms */
    *g_nohot_word = g_nohot_old;
    g_nohot_res++;
}
void nohot_shutdown(void);
void nohot_shutdown(void) { *g_nohot_word = 1; }
#include "a5k_nohot.h"                      /* nohot_identify(): the checks, shared with a5k_nohotprobe.c */
static int nohot_prepare(void)
{
    struct nohot_id id;
    int bad = nohot_identify(&id);
    ks_register_syscore_ops = (void (*)(struct a5k_syscore_ops *))id.syscore;
    g_nohot_pa = id.pa;
    if (bad) {
        printk("a5k_nandguard: *** NOHOT cannot be armed (mask %#x: prepare %p setup %p cpu_resume %08lx syscore %p, "
               "pm.sus_error %08x pm.resume %08x res_vec %08x) -- not loading: a guarded session must never be HOT-resumed ***\n",
               bad, id.prep, id.setup, id.resume, id.syscore, id.pa, id.pa_res, id.res_word);
        return -22;
    }
    g_nohot_word = id.word;
    g_nohot_vec = id.res_word;
    g_nohot_kind = *(volatile u32 *)(id.resume - 0x2c);   /* cxd90014_ssboot_stat: the word before the checked chain */
    g_nohot_ops.suspend = nohot_suspend;
    g_nohot_ops.resume = nohot_resume;
    g_nohot_ops.shutdown = nohot_shutdown;
    return 0;
}
/* cannot fail; registered after the guard is live (the hook only touches the hand-off word) */
static void nohot_commit(void)
{
    ks_register_syscore_ops(&g_nohot_ops);
    printk("a5k_nandguard: NOHOT armed: pm.sus_error @PA %08x (now %u) := 1 at the end of every power-off "
           "(syscore, after the UDIF suspend: settings save + SDGATE). The power-off ENDS this session: the "
           "next power-on is stock (no HOT resume); run the launcher again (docs/RE/boot/0025); "
           "res_vec %08x ssboot_stat %u\n",
           g_nohot_pa, *g_nohot_word, g_nohot_vec, g_nohot_kind);
}
#endif /* A5K_GUARD_SDSTORE */

/* === write hooks === */
static void do_write(u32 pblk, u32 page0, u32 npages, u32 *sg, u32 *extra)
{
    struct sgw c; c.pblk = pblk; c.page0 = page0; c.npages = npages;
    g_tr[6] = pblk; g_tr[7] = page0; g_tr[8] = npages;
#if defined(A5K_GUARD_SDSTORE) && !defined(A5K_SHADOW_HOSTTEST)
    (void)c; sds_write(pblk, page0, npages, sg, (u8 *)extra); g_tr[9] = g_sh_count; return;
#endif
    sg_stream(sg, npages, cb_capture, &c);
    oob_capture(pblk, page0, npages, (u8 *)extra);
    /* GAP C (boot/0014 §5): do NOT clear the whole-block erased flag here. A
     * written page is served from its ST_DATA shadow slot (sh_find has
     * precedence in cb_serve/oob_serve), while the still-unwritten pages of an
     * erased block must keep reading 0xFF -- clearing the block flag made them
     * fall through to stale pre-erase flash. Page-granularity is thus implicit:
     * shadow slot = written, else erased-flag = 0xFF, else flash overlay. */
    g_tr[9] = g_sh_count;
}
/* GAP D fail-closed code (boot/0014 §9 step 9, resolved by RE of nand.ko/lld.ko).
 * The FTL routes the write-leaf return value as: 0=success; -0x20007=program-fail
 * -> retire-and-RETRY the block in a loop (mumin_ebm_write_ltus / FUN_00018114);
 * -0x20001=FATAL write fault -> FUN_0001f980 @0x1f980 remaps it to the terminal
 * -0x10005, SKIPS retirement (set_ppeb) and the retry loop, and it propagates
 * mumin_ext_write_scts -> muminblk_request -> block layer -> write()=-EIO.
 * So fail-closed MUST be -0x20001: a positive value like 1 is outside the FTL's
 * negative-errno domain and is NOT seen as a hard error at completion -> the
 * request never terminates -> write() HANGS (observed on the emulator); -0x20007
 * would trigger the infinite retire/retry on a permanently-full shadow (= hang
 * too). -0x20001 is the one value that yields a clean, terminal -EIO with no retry
 * and no block retirement. (-0x10005 direct is an equivalent alternative.) */
#ifndef A5K_FTL_WRFAIL
#define A5K_FTL_WRFAIL (-0x20001)
#endif
int sh_w_pblk(u32 *ppage, u32 npages, u32 *out, u32 *sg, u32 *extra);
int sh_w_pblk(u32 *ppage, u32 npages, u32 *out, u32 *sg, u32 *extra)
{
    u32 pblk, page0;
    g_tr[0]++; g_tr[13] = ppage[0]; g_tr[14] = ppage[1]; g_tr[15] = sg ? sg[0] : 0;
    page0 = ppage[1];                       /* PPAGE.page */
    pblk  = ((u32 *)(ulong)ppage[0])[2];    /* PPAGE.blk -> PBLK.pblk */
    do_write(pblk, page0, npages, sg, extra);
    hb_tick();
    if (g_overflow) return A5K_FTL_WRFAIL;                   /* GAP D: fail-closed (g_tr[12]=drop count) */
    if (out) *out = npages;
    return 0;
}
int sh_w_grp(u32 *pg, u32 npages, u32 *out, u32 *sg, u32 *extra, u32 *out2);
int sh_w_grp(u32 *pg, u32 npages, u32 *out, u32 *sg, u32 *extra, u32 *out2)
{
    u32 pblk, page0, *pbg, *ginfo, *pblks;
    g_tr[1]++;
    page0 = pg[2];                           /* PAGEGROUP.page */
    pbg   = (u32 *)(ulong)pg[3];             /* PBLKGROUP* */
    ginfo = (u32 *)(ulong)pbg[1];            /* GINFO* */
    pblks = (u32 *)(ulong)ginfo[2];          /* pblks[] */
    pblk  = pblks[0];
    do_write(pblk, page0, npages, sg, extra);
    hb_tick();
    if (g_overflow) return A5K_FTL_WRFAIL;                   /* GAP D: fail-closed (g_tr[12]=drop count) */
    if (out)  *out  = npages;
    if (out2) *out2 = 0;                      /* no failed block */
    return 0;
}

/* === read hooks === */
static int do_read(u32 pblk, u32 page0, u32 npages, u32 *out, u32 *sg,
                   u32 *extra, rdfn orig, u32 *raw)
{
    struct sgw c; c.pblk = pblk; c.page0 = page0; c.npages = npages;
    g_tr[6] = pblk; g_tr[7] = page0; g_tr[8] = npages;
#if defined(A5K_GUARD_SDSTORE) && !defined(A5K_SHADOW_HOSTTEST)
    (void)c; return sds_read(pblk, page0, npages, out, sg, (u8 *)extra, orig, raw);
#endif
    if (all_shadowed(pblk, page0, npages)) {
        g_tr[10]++;
        sg_stream(sg, npages, cb_serve, &c);
        oob_serve(pblk, page0, npages, (u8 *)extra);
        if (out) *out = npages;
        return 0;
    }
    /* partial: read real flash, then overlay the shadowed pages */
    g_tr[11]++;
    if (!orig) { if (out) *out = 0; return 0; }   /* no stub: serve what we have */
    { int r = orig(raw, npages, out, sg, extra);
      sg_stream(sg, npages, cb_serve, &c);        /* overlay shadowed only */
      oob_serve(pblk, page0, npages, (u8 *)extra);
      return r; }
}
int sh_r_pblk(u32 *ppage, u32 npages, u32 *out, u32 *sg, u32 *extra);
int sh_r_pblk(u32 *ppage, u32 npages, u32 *out, u32 *sg, u32 *extra)
{
    u32 pblk = ((u32 *)(ulong)ppage[0])[2], page0 = ppage[1];
    g_tr[2]++;
    return do_read(pblk, page0, npages, out, sg, extra, g_orig_rd_pblk, ppage);
}
int sh_r_grp(u32 *pg, u32 npages, u32 *out, u32 *sg, u32 *extra);
int sh_r_grp(u32 *pg, u32 npages, u32 *out, u32 *sg, u32 *extra)
{
    u32 *pbg   = (u32 *)(ulong)pg[3];
    u32 *ginfo = (u32 *)(ulong)pbg[1];
    u32 *pblks = (u32 *)(ulong)ginfo[2];
    u32 pblk = pblks[0], page0 = pg[2];
    g_tr[3]++;
    return do_read(pblk, page0, npages, out, sg, extra, g_orig_rd_grp, pg);
}

/* === erase hooks === */
static void do_erase(u32 pblk)
{
    u32 i;
#if defined(A5K_GUARD_SDSTORE) && !defined(A5K_SHADOW_HOSTTEST)
    (void)i; sds_erase(pblk); g_tr[6] = pblk; return;
#endif
    for (i = 0; i < PPB; i++) sh_del((pblk << 6) | i);  /* invalidate page data */
    set_erased(pblk);                                   /* reads now 0xFF */
    g_tr[6] = pblk;
}
int sh_e_pblk(u32 *blk);
int sh_e_pblk(u32 *blk) { g_tr[4]++; do_erase(blk[2]); return 0; }
int sh_e_grp(u32 *grp, u32 *out);
int sh_e_grp(u32 *grp, u32 *out)
{
    u32 *ginfo = (u32 *)(ulong)grp[1];
    u32 *pblks = (u32 *)(ulong)ginfo[2];
    g_tr[5]++; do_erase(pblks[0]);
    if (out) *out = 0;
    return 0;
}

/* --- leaf trampoline install --- */
/* fn != NULL -> trampoline to our handler; fn == NULL -> sink-patch
 * (mov r0,#0; bx lr): the leaf returns success without touching NAND.
 * Sink is used for the auxiliary write/erase leaves (lowerpages / extra /
 * dbg_raw / PNAND_*) that the SINK diagnostic proved also reach the ARM7
 * NAND command path but that the main data path does NOT route normal
 * /setting writes through. Sinking them guarantees oracle == 0 on every
 * physical path; see boot/0008 §8.2. (If the native-QEMU acceptance test
 * ever shows real data flowing through a sunk leaf -- a shadowed read of
 * those pages would then miss -- that leaf must be upgraded to a full
 * shadow handler like the main write path.) */

static int patch_cb(void *u)
{
    int i; (void)u;
    for (i = 0; i < g_nhk; i++) {
        g_hk[i].save[0] = g_hk[i].addr[0];
        g_hk[i].save[1] = g_hk[i].addr[1];
        if (g_hk[i].fn) {                       /* trampoline to handler */
            g_hk[i].addr[0] = INSN_LDR_PC_M4;
            g_hk[i].addr[1] = (u32)(ulong)g_hk[i].fn;
        } else {                                /* sink: return 0, no NAND cmd */
            g_hk[i].addr[0] = INSN_MOV_R0_0;
            g_hk[i].addr[1] = INSN_BX_LR;
        }
        if (g_flush) g_flush((ulong)g_hk[i].addr, (ulong)g_hk[i].addr + 8);
        g_hk[i].on = 1;
    }
    return 0;
}
static int unpatch_cb(void *u)
{
    int i; (void)u;
    for (i = 0; i < g_nhk; i++) {
        if (!g_hk[i].on) continue;
        g_hk[i].addr[0] = g_hk[i].save[0];
        g_hk[i].addr[1] = g_hk[i].save[1];
        if (g_flush) g_flush((ulong)g_hk[i].addr, (ulong)g_hk[i].addr + 8);
    }
    return 0;
}

static void add_hook(const char *name, void *fn)
{
    ulong a = kallsyms_lookup_name(name);
    u32 *p;
    if (!a) { printk("a5k_nandguard: %s NOT FOUND, skip\n", name); return; }
    p = (u32 *)(a & ~1UL);
    if (p[0] != 0xe1a0c00du) {
        printk("a5k_nandguard: %s prologue %08x unexpected, skip\n", name, p[0]);
        return;
    }
    g_hk[g_nhk].name = name; g_hk[g_nhk].fn = fn; g_hk[g_nhk].addr = p;
    g_hk[g_nhk].on = 0; g_nhk++;
    printk("a5k_nandguard: hook %s @ %08lx\n", name, a);
}

/* sink-patch an auxiliary write/erase leaf: overwrite its first two words
 * with (mov r0,#0; bx lr) so it returns success without issuing an ARM7
 * NAND command. No trampoline, no call to the original, so (unlike add_hook)
 * it does not require the standard mov-ip,sp prologue -- any resolved entry
 * is accepted and its two words saved for restore. */
static void add_sink(const char *name)
{
    ulong a = kallsyms_lookup_name(name);
    u32 *p;
    if (g_nhk >= (int)(sizeof(g_hk) / sizeof(g_hk[0]))) {
        printk("a5k_nandguard: hook table full, skip sink %s\n", name);
        return;
    }
    if (!a) { printk("a5k_nandguard: sink %s NOT FOUND, skip\n", name); return; }
    p = (u32 *)(a & ~1UL);
    g_hk[g_nhk].name = name; g_hk[g_nhk].fn = 0; g_hk[g_nhk].addr = p;
    g_hk[g_nhk].on = 0; g_nhk++;
    printk("a5k_nandguard: sink %s @ %08lx (was %08x %08x)\n", name, a, p[0], p[1]);
}

#if defined(A5K_GUARD_STRICT) && !defined(A5K_SHADOW_HOSTTEST)
/* --- STRICT (real-device) install: ALL-OR-NOTHING + byte-identity ---------------
 * The lenient install above skips a leaf it cannot resolve/verify and patches the
 * rest. On the emulator that is a diagnostic convenience; on a real camera a PARTIAL
 * hook set is the worst state (some writes shadowed, some reaching flash => an
 * inconsistent on-flash FTL image, with no recovery path). STRICT therefore:
 *   1. requires EVERY leaf in the table to resolve, and its first two words to equal
 *      the stock lld.ko bytes (firmware 1.10 kmod/lld.ko md5 eeae7b58..., symbol
 *      offsets == the live addresses seen on the device, boot/0016) -- i.e. it proves
 *      it is patching exactly the code that was reverse-engineered and emulated;
 *   2. patches nothing unless all of them pass (and the helpers/stubs exist);
 *   3. also takes mumin_devif_ldec_write (cmd 1, compressed write -- the one mutating
 *      leaf the lenient set leaves live) as a FAIL-CLOSED tripwire: it returns the FTL
 *      write error and counts, so no compressed write can reach flash while guarded.
 * Build: -DA5K_GUARD_SHADOW -DA5K_GUARD_STRICT (Makefile target `dev`).
 * -DA5K_STRICT_SELFTEST_BAD makes one expected word wrong: the negative test that the
 * refuse path really patches nothing. */
static volatile u32 g_ldecw;                  /* blocked compressed-write attempts */
int sh_ldec_w(void);
int sh_ldec_w(void)
{
    if (g_ldecw++ == 0)
        printk("a5k_nandguard: *** ldec_write BLOCKED (compressed write attempted while guarded) ***\n");
    return -0x20001;                          /* == A5K_FTL_WRFAIL: fail closed */
}
struct strict_leaf { const char *name; u32 w0, w1; void *fn; };   /* fn==0 -> sink */
static const struct strict_leaf STRICT[] = {
    { "mumin_devif_write_pages_in_pblk",           0xe1a0c00du, 0xe92dddf0u, (void *)sh_w_pblk },
    { "mumin_devif_write_pages_in_pblkgroup",      0xe1a0c00du, 0xe92ddff0u, (void *)sh_w_grp  },
    { "mumin_devif_read_pages_in_pblk",            0xe1a0c00du, 0xe92dddf0u, (void *)sh_r_pblk },
    { "mumin_devif_read_pages_in_pblkgroup",       0xe1a0c00du, 0xe92ddff0u, (void *)sh_r_grp  },
    { "mumin_devif_erase_pblk",                    0xe1a0c00du, 0xe92dd818u, (void *)sh_e_pblk },
    { "mumin_devif_erase_pblkgroup",               0xe1a0c00du, 0xe92dd9f0u, (void *)sh_e_grp  },
    { "mumin_devif_write_lowerpages_in_pblk",      0xe1a0c00du, 0xe92dd800u, 0 },
    { "mumin_devif_write_lowerpages_in_pblkgroup", 0xe1a0c00du, 0xe92dd800u, 0 },
    { "mumin_devif_write_extra_of_page",           0xe1a0c00du, 0xe92dd9f8u, 0 },
    { "mumin_devif_write_extra_of_lowerpage",      0xe1a0c00du, 0xe92dd800u, 0 },
    { "mumin_devif_dbg_write_raw_page",            0xe1a0c00du, 0xe92dd9f8u, 0 },
    { "PNAND_WritePage",                           0xe1a0c00du, 0xe92dd9f8u, 0 },
    { "PNAND_ErasePBlock",                         0xe1a0c00du, 0xe92dd830u, 0 },
    { "mumin_devif_mark_bad_pblk",                 0xe1a0c00du, 0xe92dd878u, 0 },
    { "mumin_devif_mark_bad_pblkgroup",            0xe1a0c00du, 0xe92dddf0u, 0 },
#ifdef A5K_STRICT_SELFTEST_BAD
    { "mumin_devif_ldec_write",                    0xe1a0c00du, 0xdeadbeefu, (void *)sh_ldec_w },
#else
    { "mumin_devif_ldec_write",                    0xe1a0c00du, 0xe92ddff0u, (void *)sh_ldec_w },
#endif
};
#define STRICT_N ((int)(sizeof(STRICT) / sizeof(STRICT[0])))

/* Returns 0 and fills g_hk[] with all STRICT_N leaves, or -1 having touched NOTHING. */
static int strict_collect(void)
{
    int i, bad = 0;
    if (STRICT_N > (int)(sizeof(g_hk) / sizeof(g_hk[0]))) return -1;
    g_nhk = 0;
    for (i = 0; i < STRICT_N; i++) {
        ulong a = kallsyms_lookup_name(STRICT[i].name);
        u32 *p = (u32 *)(a & ~1UL);
        if (!a) { printk("a5k_nandguard: STRICT %s NOT FOUND\n", STRICT[i].name); bad++; continue; }
        if (a & 1UL) { printk("a5k_nandguard: STRICT %s is Thumb (%08lx)\n", STRICT[i].name, a); bad++; continue; }
        if (p[0] != STRICT[i].w0 || p[1] != STRICT[i].w1) {
            printk("a5k_nandguard: STRICT %s @%08lx bytes %08x %08x != expected %08x %08x\n",
                   STRICT[i].name, a, p[0], p[1], STRICT[i].w0, STRICT[i].w1);
            bad++; continue;
        }
        g_hk[g_nhk].name = STRICT[i].name; g_hk[g_nhk].fn = STRICT[i].fn;
        g_hk[g_nhk].addr = p; g_hk[g_nhk].on = 0; g_nhk++;
    }
    if (bad || g_nhk != STRICT_N) {
        printk("a5k_nandguard: STRICT REFUSED: %d of %d leaves failed identity check -- NOTHING PATCHED\n",
               bad, STRICT_N);
        g_nhk = 0;
        return -1;
    }
    return 0;
}
#endif /* A5K_GUARD_STRICT */

#if defined(A5K_GUARD_SDBACK) && !defined(A5K_SHADOW_HOSTTEST)
/* --- GAP E kernel block-I/O binding (bio) — see docs/RE/boot/0014 §7 ---
 * The sink/src of the flush/restore engine (host-tested, above) are wired here to
 * real bio reads/writes of one SDB_REC_SZ record per slot on the SD block device
 * (major 250 minor 10 = mmca10, subsystems/0015). bio struct offsets are the ones
 * usbg_storage.ko (FUN_0001067c) uses on THIS 3.0.27 kernel:
 *   bi_sector @0x00 (u64), bi_bdev @0x0c, bi_flags @0x10, bi_end_io @0x3c,
 *   bi_private @0x40; bio_alloc(gfp, nvec); bio_add_page(bio, page*, len, off);
 *   submit_bio(rw, bio) is ASYNC (rw: 1=write 0=read).
 * Minimal durability model: restore on insmod, flush dirty on rmmod (a periodic
 * kthread is the production refinement). Completion = a bi_end_io flag + msleep
 * poll (process context only — cleanup_module/insmod, never the atomic hook path). */
#ifndef SDB_SD_MAJOR
#define SDB_SD_MAJOR 250
#endif
#ifndef SDB_SD_MINOR
#define SDB_SD_MINOR 10
#endif
#ifndef SDB_EXTENT_LBA
#define SDB_EXTENT_LBA 2048u            /* record area starts 1 MiB into the SD */
#endif
#define SDB_DEV (((u32)(SDB_SD_MAJOR) << 20) | (u32)(SDB_SD_MINOR))   /* Linux MKDEV */
#define BIO_OFF_SECTOR 0x00
#define BIO_OFF_BDEV   0x0c
#define BIO_OFF_FLAGS  0x10
#define BIO_OFF_ENDIO  0x3c
#define BIO_OFF_PRIV   0x40

static void *(*k_blkdev_get)(u32 dev, int mode, void *holder);
static void  (*k_blkdev_put)(void *bdev, int mode);
static void *(*k_bio_alloc)(u32 gfp, int nvec);
static int   (*k_bio_add_page)(void *bio, void *page, u32 len, u32 off);
static void  (*k_submit_bio)(int rw, void *bio);
static void  (*k_bio_put)(void *bio);
static void *(*k_vmalloc_to_page)(const void *addr);
static void  (*k_msleep)(u32 ms);
static int   (*k_blkdev_issue_flush)(void *bdev, u32 gfp, void *err_sector);
static int   (*k_sync_blockdev)(void *bdev);
static void *g_sdb_bdev;                /* struct block_device* */
static void *g_sdb_bounce;              /* vmalloc'd, page-aligned bio buffer */
static volatile int g_sdb_bio_done;

static void sdb_endio(void *bio, int err) { (void)bio; (void)err; g_sdb_bio_done = 1; }

/* one record (SDB_REC_SZ bytes, = 9 sectors) at slot*9 + SDB_EXTENT_LBA. */
static int sdb_bio_rw(u8 *rec, u32 slot, int is_write)
{
    void *bio, *pg; int added, i; u32 len, off;
    if (!g_sdb_bdev || !g_sdb_bounce) return -1;
    if (is_write) mcpy(g_sdb_bounce, rec, SDB_REC_SZ);
    bio = k_bio_alloc(0x20 /*GFP_ATOMIC, as usbg*/, 4);
    if (!bio) return -1;
    *(u32  *)((u8 *)bio + BIO_OFF_SECTOR)     = SDB_EXTENT_LBA + slot * (SDB_REC_SZ >> 9);
    *(u32  *)((u8 *)bio + BIO_OFF_SECTOR + 4) = 0;              /* bi_sector high */
    *(void **)((u8 *)bio + BIO_OFF_BDEV)      = g_sdb_bdev;
    *(u32  *)((u8 *)bio + BIO_OFF_FLAGS)     |= 1;              /* BIO_UPTODATE, as usbg */
    *(void **)((u8 *)bio + BIO_OFF_ENDIO)     = (void *)sdb_endio;
    *(void **)((u8 *)bio + BIO_OFF_PRIV)      = 0;
    for (off = 0; off < SDB_REC_SZ; off += 0x1000) {
        len = SDB_REC_SZ - off; if (len > 0x1000) len = 0x1000;
        pg = k_vmalloc_to_page((u8 *)g_sdb_bounce + off);
        if (!pg) { k_bio_put(bio); return -1; }
        added = k_bio_add_page(bio, pg, len, 0);
        if (added < (int)len) { k_bio_put(bio); return -1; }
    }
    g_sdb_bio_done = 0;
    k_submit_bio(is_write ? 1 : 0, bio);
    for (i = 0; i < 5000 && !g_sdb_bio_done; i++) k_msleep(1);  /* <=5 s */
    k_bio_put(bio);
    if (!g_sdb_bio_done) return -1;
    if (!is_write) mcpy(rec, g_sdb_bounce, SDB_REC_SZ);
    return 0;
}
static int sdb_bio_write(const u8 *rec, u32 slot) { return sdb_bio_rw((u8 *)rec, slot, 1); }
static int sdb_bio_read (u8 *rec, u32 slot)       { return sdb_bio_rw(rec, slot, 0); }

static void sdb_kernel_init(void)
{
    void *bd;
    k_blkdev_get      = (void *)kallsyms_lookup_name("blkdev_get_by_dev");
    k_blkdev_put      = (void *)kallsyms_lookup_name("blkdev_put");
    k_bio_alloc       = (void *)kallsyms_lookup_name("bio_alloc");
    k_bio_add_page    = (void *)kallsyms_lookup_name("bio_add_page");
    k_submit_bio      = (void *)kallsyms_lookup_name("submit_bio");
    k_bio_put         = (void *)kallsyms_lookup_name("bio_put");
    k_vmalloc_to_page = (void *)kallsyms_lookup_name("vmalloc_to_page");
    k_msleep          = (void *)kallsyms_lookup_name("msleep");
    k_blkdev_issue_flush = (void *)kallsyms_lookup_name("blkdev_issue_flush");
    k_sync_blockdev   = (void *)kallsyms_lookup_name("sync_blockdev");
    g_sdb_bounce      = k_vmalloc(SDB_REC_SZ);
    if (!k_blkdev_get || !k_blkdev_put || !k_bio_alloc || !k_bio_add_page ||
        !k_submit_bio || !k_bio_put || !k_vmalloc_to_page || !k_msleep || !g_sdb_bounce) {
        printk("a5k_nandguard: SDBACK helper resolve failed\n");
        return;
    }
    bd = k_blkdev_get(SDB_DEV, 3 /*FMODE_READ|WRITE*/, 0);
    if ((ulong)bd >= (ulong)-4095) {   /* IS_ERR */
        printk("a5k_nandguard: SDBACK blkdev_get(%x) failed %p\n", SDB_DEV, bd);
        return;
    }
    g_sdb_bdev = bd;
    g_sdb_sink = sdb_bio_write;
    g_sdb_src  = sdb_bio_read;
    printk("a5k_nandguard: SDBACK bdev %x open, restoring...\n", SDB_DEV);
    { u32 n = sdb_restore_all();
      printk("a5k_nandguard: SDBACK restored %u recs (badrec %u)\n", n, g_sdb_badrec); }
}
static void sdb_kernel_exit(void)
{
    if (g_sdb_bdev) {
        int fr = -1;
        sdb_flush_drain();
        /* push writes through any block-layer / mmc-driver write buffer to the
         * backing store (bio writes alone stayed above the QEMU SD device). */
        if (k_sync_blockdev) k_sync_blockdev(g_sdb_bdev);
        if (k_blkdev_issue_flush) fr = k_blkdev_issue_flush(g_sdb_bdev, 0xd0, 0);
        printk("a5k_nandguard: SDBACK flush: synced %u (drain runs %u) issue_flush=%d\n",
               g_sdb_synced, g_sdb_drain_runs, fr);
        k_blkdev_put(g_sdb_bdev, 3);
        g_sdb_bdev = 0;
    }
    if (g_sdb_bounce) { k_vfree(g_sdb_bounce); g_sdb_bounce = 0; }
}
#endif /* A5K_GUARD_SDBACK && !A5K_SHADOW_HOSTTEST */

#ifndef A5K_SHADOW_HOSTTEST    /* host unit test (test_shadow.c) supplies its own main */
int init_module(void)
{
    ulong rdp, rdg; u32 i;
    printk("\na5k_nandguard: SHADOW mode (FTL physical page-shadow)\n");
    g_flush        = (void (*)(ulong, ulong))kallsyms_lookup_name("v7_coherent_kern_range");
    k_vmalloc      = (void *)kallsyms_lookup_name("vmalloc");
    k_vfree        = (void *)kallsyms_lookup_name("vfree");
    k_stop_machine = (void *)kallsyms_lookup_name("stop_machine");
    k_module_alloc = (void *)kallsyms_lookup_name("module_alloc");
    if (!k_vmalloc || !k_vfree || !k_stop_machine || !k_module_alloc) {
        printk("a5k_nandguard: helper resolve failed vm=%p vf=%p sm=%p ma=%p\n",
               k_vmalloc, k_vfree, k_stop_machine, k_module_alloc);
        return -2;
    }
#ifdef A5K_GUARD_SDSTORE
    g_sh_count = g_sh_full = g_overflow = 0;
    { int sr = sds_init(); if (sr != 0) return load_refuse(sr); }   /* no card / no proven extent => stock */
    g_slot = (struct sh_slot *)k_vmalloc(16); g_data = (u8 *)k_vmalloc(16);   /* unused placeholders */
#else
    g_slot = (struct sh_slot *)k_vmalloc(SH_N * sizeof(struct sh_slot));
    g_data = (u8 *)k_vmalloc((ulong)SH_N * ENT_SZ);
#endif
    if (!g_slot || !g_data) {
        printk("a5k_nandguard: shadow alloc failed\n");
        if (g_slot) k_vfree(g_slot);
        if (g_data) k_vfree(g_data);
#if defined(A5K_GUARD_SDSTORE) && !defined(A5K_SHADOW_HOSTTEST)
        return load_refuse(-12);
#endif
        return -12;
    }
#ifndef A5K_GUARD_SDSTORE
    for (i = 0; i < SH_N; i++) g_slot[i].state = ST_EMPTY;
    g_sh_count = g_sh_full = g_overflow = 0;
#endif
    for (i = 0; i < NBLK / 32; i++) g_erased[i] = 0;
    for (i = 0; i < 16; i++) g_tr[i] = 0;

    /* original read-leaf trampolines (for partial-shadow reads) */
    rdp = kallsyms_lookup_name("mumin_devif_read_pages_in_pblk");
    rdg = kallsyms_lookup_name("mumin_devif_read_pages_in_pblkgroup");
    g_orig_rd_pblk = rdp ? make_stub(rdp) : 0;
    g_orig_rd_grp  = rdg ? make_stub(rdg) : 0;

#ifdef A5K_GUARD_STRICT
    if (!g_flush || !g_orig_rd_pblk || !g_orig_rd_grp || strict_collect() != 0) {
        printk("a5k_nandguard: STRICT abort (flush=%p stubs=%p/%p) -- stock NAND path untouched\n",
               (void *)g_flush, (void *)g_orig_rd_pblk, (void *)g_orig_rd_grp);
        k_vfree(g_slot); k_vfree(g_data);
#ifdef A5K_GUARD_SDSTORE
        return load_refuse(-22);
#endif
        return -22;
    }
    printk("a5k_nandguard: STRICT identity OK: %d/%d leaves match stock lld.ko\n", g_nhk, STRICT_N);
#ifdef A5K_GUARD_SDSTORE
    { int lr = lovl_init(); if (lr == 0) lr = away_init(); if (lr == 0) lr = nohot_prepare(); if (lr != 0) { k_vfree(g_slot); k_vfree(g_data); return load_refuse(lr); } }
    /* last fallible step: on success the UDIF list mutex stays held until sdgate_commit() */
    { int gr = sdgate_prepare(); if (gr != 0) { k_vfree(g_slot); k_vfree(g_data); return load_refuse(gr); } }
#endif
#else
    g_nhk = 0;
    add_hook("mumin_devif_write_pages_in_pblk",      (void *)sh_w_pblk);
    add_hook("mumin_devif_write_pages_in_pblkgroup", (void *)sh_w_grp);
    add_hook("mumin_devif_read_pages_in_pblk",       (void *)sh_r_pblk);
    add_hook("mumin_devif_read_pages_in_pblkgroup",  (void *)sh_r_grp);
    add_hook("mumin_devif_erase_pblk",               (void *)sh_e_pblk);
    add_hook("mumin_devif_erase_pblkgroup",          (void *)sh_e_grp);
    /* auxiliary physical write/erase leaves: sink to 0 so NO path reaches the
     * ARM7 NAND command engine (oracle must stay 0). See boot/0008 §8.2 and
     * the g_hk sink note above. NOT FOUND is harmless (skipped). */
    add_sink("mumin_devif_write_lowerpages_in_pblk");
    add_sink("mumin_devif_write_lowerpages_in_pblkgroup");
    add_sink("mumin_devif_write_extra_of_page");
    add_sink("mumin_devif_write_extra_of_lowerpage");
    add_sink("mumin_devif_dbg_write_raw_page");
    add_sink("PNAND_WritePage");
    add_sink("PNAND_ErasePBlock");
    /* GAP A (boot/0014 §3/§9.1): sink the FTL bad-block RETIRE leaves (cmd 3/2,
     * live ~0x3f013d40/0x3f013dd0). The design's end-state (0008 §8.2) requires
     * no NAND-mutating leaf reach the ARM7 engine; these two were the last
     * unsunk mutators. Pure sink (returns 0); any retire ATTEMPT is made visible
     * model-side by the cxd90014_nand oracle counter (GAP B). NOT FOUND = skipped. */
    add_sink("mumin_devif_mark_bad_pblk");
    add_sink("mumin_devif_mark_bad_pblkgroup");
    if (g_nhk == 0) {
        printk("a5k_nandguard: no leaves hooked, abort\n");
        k_vfree(g_slot); k_vfree(g_data);
        return -2;
    }
#endif
    k_stop_machine(patch_cb, 0, 0);
#if defined(A5K_GUARD_SDSTORE) && !defined(A5K_SHADOW_HOSTTEST)
    sdgate_commit();       /* card suspend/resume reordered around mumindrv (docs/RE/boot/0021) */
    nohot_commit();        /* every power-off ends the session: no HOT resume (docs/RE/boot/0025) */
    away_start();          /* card UP, worker thread running (docs/RE/boot/0021) */
    proc_init();           /* /proc/a5k_emunand: state + user-space control (docs/RE/boot/0028) */
#endif
    printk("a5k_nandguard: SHADOW active, %d leaves hooked, trace %p\n",
           g_nhk, (void *)g_tr);
#ifdef A5K_GUARD_SDBACK
    sdb_kernel_init();     /* open SD, restore prior records (GAP E, boot/0014 §7) */
#endif
    return 0;
}

#ifndef A5K_NO_UNLOAD   /* device build has NO teardown code at all (boot/0016 s3.1) */
void cleanup_module(void)
{
    k_stop_machine(unpatch_cb, 0, 0);     /* hooks off first: no concurrent sdb_mark */
#ifdef A5K_GUARD_SDBACK
    sdb_kernel_exit();     /* flush dirty records to SD (reads g_slot/g_data), close */
#endif
    k_vfree(g_slot);
    k_vfree(g_data);
#ifdef A5K_GUARD_STRICT
    printk("a5k_nandguard: ldec_write blocked %u time(s)\n", g_ldecw);
#endif
    printk("a5k_nandguard: SHADOW restored (%u pages shadowed, %u overflow), "
           "w=%u/%u r=%u/%u e=%u/%u served=%u orig=%u\n",
           g_sh_count, g_tr[12], g_tr[0], g_tr[1], g_tr[2], g_tr[3],
           g_tr[4], g_tr[5], g_tr[10], g_tr[11]);
}
#endif /* !A5K_NO_UNLOAD */
#endif /* !A5K_SHADOW_HOSTTEST */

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
