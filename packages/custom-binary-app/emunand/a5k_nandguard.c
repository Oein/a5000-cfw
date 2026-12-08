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
