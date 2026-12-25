/* a5k_early -- first module of the handover kernel, EMULATOR PROTOTYPE (docs/RE/boot/0033 s7, s8).
 *
 * init loads it between lld.ko and nand.ko (a5k_handover edits init's driver table). In order:
 *   1. pm.sus_error = 1: no reset or power-off from here on can be taken for a HOT resume;
 *   2. check that the program/erase/mark leaves of lld.ko in memory are the sunk ones;
 *   3. start the NAND ARM7 the way the stock resume does (mode switch, devif_init, firm_reset);
 *   4. put the FTL table left in DDR into MUMIN's own read-only state before nand.ko adopts it.
 * Any failure restarts the SoC before nand.ko is loaded; with (1) that is a cold stock boot.
 *
 * It stays loaded. An oops or panic restarts too, and so does a start that has not got the guard up
 * after DEADLINE_S (an init that hangs on an unreadable NAND, for example). When the emuNAND guard
 * has replaced every leaf it returns the FTL to read-write: from then on FTL writes end on the card.
 * The sunk leaves stay underneath.
 */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned long ulong;

extern ulong kallsyms_lookup_name(const char *name);
extern int printk(const char *fmt, ...);

#include "../../../custom-binary-app/emunand/a5k_nohot.h"

#define SINK_RET   0xe3e00802u                 /* mvn r0, #0x20000: lld's own "unsupported" code */
/* what the guard puts there: a jump to its handler, or "return 0" where nothing is emulated */
#define GUARD_OWNS(p) ((p)[0] == 0xe51ff004u || ((p)[0] == 0xe3a00000u && (p)[1] == 0xe12fff1eu))
#define FTL        ((volatile u32 *)0x40000000u)   /* MUMIN table, PA 0x80000000 */
#define FTL_MAGIC  0x4d754d69u
#define FTL_STAT   (*(volatile u16 *)0x400000b0u)  /* 1 read-write, 2 read-only */

static const char *const LEAF[] = {            /* the first NGUARD are also the guard's */
    "mumin_devif_write_pages_in_pblk", "mumin_devif_write_pages_in_pblkgroup",
    "mumin_devif_erase_pblk", "mumin_devif_erase_pblkgroup",
    "mumin_devif_write_lowerpages_in_pblk", "mumin_devif_write_lowerpages_in_pblkgroup",
    "mumin_devif_write_extra_of_page", "mumin_devif_write_extra_of_lowerpage",
    "mumin_devif_dbg_write_raw_page", "PNAND_WritePage", "PNAND_ErasePBlock",
    "mumin_devif_mark_bad_pblk", "mumin_devif_mark_bad_pblkgroup", "mumin_devif_ldec_write",
    "boss_hw_nandc_WritePage", "boss_hw_nandc_ErasePBlock",
};
#define NLEAF  ((int)(sizeof(LEAF) / sizeof(LEAF[0])))
#define NGUARD 14

struct nb { int (*fn)(struct nb *, ulong, void *); struct nb *next; int prio; };

static u32 iparam[5], ireg[50];
static int opened;

static int sunk(void)
{
    int i;
    volatile u32 *m = (volatile u32 *)kallsyms_lookup_name("boss_hw_arm7_comm_set_firmware_api_param");
    for (i = 0; i < NLEAF; i++) {
        volatile u32 *p = (volatile u32 *)kallsyms_lookup_name(LEAF[i]);
        if (!p || p[0] != 0xe1a0c00du || p[3 - (p[2] == SINK_RET)] != SINK_RET ||
            (p[4 - (p[2] == SINK_RET)] >> 16) != 0xe89du) {
            printk("a5k_early: leaf %s not sunk\n", LEAF[i]);
            return 0;
        }
    }
    return m && m[7] == 0xe3011f0eu && m[8] == 0xe3401002u && m[13] == 0x0a00000au;
}

static int arm7_start(void)
{
    int (*mode)(int) = (void *)kallsyms_lookup_name("mumin_devif_mode_switch");
    int (*init)(u32 *) = (void *)kallsyms_lookup_name("mumin_devif_init");
    int (*reset)(void) = (void *)kallsyms_lookup_name("mumin_devif_firm_reset");
    ulong (*sram)(void) = (void *)kallsyms_lookup_name("boss_lld_get_base_addr_arm7_sram");
    volatile u32 *iram = (volatile u32 *)0xc0001500u, *st;
    u32 before; int i, a, b, c;

    if (!mode || !init || !reset || !sram || !sram()) return -2;
    /* the block nand.ko's set_devif_init_param() reads; the values that never change on this unit */
    if (iram[1] != 0xc0000c00u || iram[4] != 0xc0001514u || iram[2] > 64 || !iram[2]) {
        printk("a5k_early: IRAM init_param %08x %08x %08x\n", iram[1], iram[2], iram[4]);
        return -3;
    }
    for (i = 0; i < 5; i++) iparam[i] = iram[i];
    for (i = 0; i < 50; i++) ireg[i] = iram[5 + i];
    iparam[2] = 6;                             /* ibb_num (0) + 6, as in the stock resume */
    iparam[4] = (u32)(ulong)ireg;
    ireg[1] = ireg[2] = ireg[3] = 500;
    st = (volatile u32 *)(sram() + 0x3f40);
    before = *st;
    a = mode(1);
    b = a ? a : init(iparam);
    c = b ? b : reset();
    printk("a5k_early: ARM7 status %u -> %u, init %d reset %d\n", before, *st, b, c);
    return c;
}

static int on_module(struct nb *n, ulong state, void *mod)
{
    static const char GUARD[] = "a5k_nandguard";
    const char *name = (const char *)mod + 12;
    int i;
    for (i = 0; i < (int)sizeof(GUARD); i++) if (name[i] != GUARD[i]) return 0;
    if (state == 0 && FTL_STAT == 2) {         /* live: init_module returned 0 */
        for (i = 0; i < NGUARD; i++) {
            volatile u32 *p = (volatile u32 *)kallsyms_lookup_name(LEAF[i]);
            if (!p || !GUARD_OWNS(p)) {
                printk("a5k_early: guard loaded but %s is not hooked: FTL stays read-only\n", LEAF[i]);
                return 0;
            }
        }
        FTL_STAT = 1; opened = 1;
        printk("a5k_early: guard owns every leaf, FTL read-write\n");
    } else if (state == 2 && opened) {
        if (FTL_STAT == 1) FTL_STAT = 2;
        opened = 0;
        printk("a5k_early: guard gone, FTL read-only\n");
    }
    return 0;
}
static struct nb nb = { on_module, 0, 0 };

/* Sony's die() ends in an exception monitor that waits for a console key; panic() ends in die().
 * There is no console on a camera, so restart instead (to stock, by pm.sus_error). */
static void (*restart)(void);
static int on_die(struct nb *n, ulong why, void *args)
{
    printk("a5k_early: kernel died (%lu): restart to stock\n", why);
    restart();
    return 0;
}
static struct nb die_nb = { on_die, 0, 0x7fffffff };

#define DEADLINE_S 300
static void (*msleep_)(u32);
static int deadline(void *unused)
{
    int i;
    for (i = 0; i < DEADLINE_S; i++) { msleep_(1000); if (opened) return 0; }
    printk("a5k_early: no guard after %d s: restart to stock\n", DEADLINE_S);
    restart();
    return 0;
}

int init_module(void)
{
    struct nohot_id id;
    int (*reg)(struct nb *) = (void *)kallsyms_lookup_name("register_module_notifier");
    int (*reg_die)(struct nb *) = (void *)kallsyms_lookup_name("register_die_notifier");
    volatile u32 *setup = (volatile u32 *)kallsyms_lookup_name("cxd90014_pm_setup");
    void *(*create)(int (*)(void *), void *, int, const char *, ...) = (void *)kallsyms_lookup_name("kthread_create_on_node");
    int (*wake)(void *) = (void *)kallsyms_lookup_name("wake_up_process");
    void *t;
    int why, bad = 0;

    msleep_ = (void *)kallsyms_lookup_name("msleep");
    restart = (void *)kallsyms_lookup_name("emergency_restart");
    if (!restart || !reg_die || !create || !wake || !msleep_) return -2;       /* wrong kernel: a5k_handover never arms on one */
    reg_die(&die_nb);
    /* a5k_handover made pm_setup store 1 instead of 0; put the stock instruction back so that
     * the identity check here and in the guard sees stock code. pm_setup runs once, at boot. */
    if (setup && setup[0x78 / 4] == 0xe3a01001u) setup[0x78 / 4] = 0xe3a01000u;
    why = 1;
    if ((bad = nohot_identify(&id))) goto fail;
    printk("a5k_early: pm.sus_error %u -> 1\n", *id.word);
    *id.word = 1;
    why = 5;
    t = create(deadline, 0, -1, "a5k_deadline");
    if ((ulong)t >= (ulong)-4095) goto fail;
    wake(t);
    why = 2;
    if (!reg || !sunk()) goto fail;
    why = 3;
    if ((bad = arm7_start())) goto fail;
    why = 4;
    if (FTL[0] != FTL_MAGIC || (FTL_STAT != 1 && FTL_STAT != 2)) { bad = FTL_STAT; goto fail; }
    FTL_STAT = 2;
    __asm__ __volatile__("dsb" ::: "memory");
    reg(&nb);
    printk("a5k_early: NAND read-only, continuing\n");
    return 0;
fail:
    printk("a5k_early: STOP, step %d (%d): restart to stock\n", why, bad);
    restart();
    for (;;) ;
}
