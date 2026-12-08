/* a5k_nandguard — emuNAND NAND write-guard for the Sony a5000 (CXD90014).
 *
 * THIS BUILD = PROBE/TRIPWIRE ONLY. It patches NOTHING. It resolves the write
 * and erase choke points (docs/RE/boot/0007) via kallsyms_lookup_name and
 * prints each function's address + 4-word prologue, so the loadable-module
 * toolchain, symbol resolution and prologue capture are proven in the
 * emulator against the real stock nand.ko/lld.ko before any patching is added.
 *
 * Reversible by construction: no code or data of the kernel is modified.
 * Emulator-first (CLAUDE.md s1); never load on hardware without the owner.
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
