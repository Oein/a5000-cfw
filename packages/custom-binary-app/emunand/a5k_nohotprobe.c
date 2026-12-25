/* a5k_nohotprobe -- one-shot check module for the stock "do not resume" hand-off word
 * pm.sus_error (docs/RE/boot/0025 "smallest safe camera check", docs/RE/boot/0026 s2).
 *
 * Purpose: find out on the camera, WITHOUT the emuNAND guard, whether the Sony bootloader honours
 * pm.sus_error = 1 at the next switch-on (fresh boot instead of a HOT resume). The guard relies
 * on exactly that (a5k_nandguard.c, NOHOT); nothing of ours is in RAM when this check is made.
 *
 * Three builds of this file (Makefile target `nohotprobe`), all one-shot: init_module does its
 * work and always returns an error, so the module is never kept loaded (no hook, no thread, no
 * memory left behind):
 *   a5k_nohotprobe.ko  SET   : checks, then pm.sus_error := 1             (insmod rc EAGAIN)
 *   a5k_nohotpeek.ko   PEEK  : checks, then only reads and prints the word (insmod rc EAGAIN)
 *   a5k_nohotclear.ko  CLEAR : checks, then pm.sus_error := 0             (insmod rc EAGAIN)
 * Any failed check: nothing is written, insmod rc EINVAL. Result = ONE kernel-log line starting
 * "a5k_nohotprobe: RESULT " (dmesg | grep a5k_nohotprobe).
 *
 * The checks are the guard's own (a5k_nohot.h, shared source). The word is written only if it
 * holds 0 or 1 (the only values the stock kernel and upm ever store there).
 *
 * Why a single write at insmod is enough (no syscore hook, unlike the guard): after kernel init
 * the only code that stores to pm.sus_error is cxd90014_pm_prepare (writes 1 when the UDIF suspend
 * fails) and upm's k_upm_set_sus_error (writes 1 for cold-type offs); the only store of 0 is
 * cxd90014_pm_setup, called once from the __init cxd90014_core_init. The suspend path
 * (pm_begin, pm_prepare, the stock syscore ops, pm_enter, the sleep entry) does not touch it
 * [code: firmware 1.10 vmlinux, boot/0025 s2.2-2.3, 0026 s2.1]. Measured in the emulator: the
 * value written at insmod is the value the board reads at the power-off (0026 s2.3).
 * The guard uses a syscore hook for a different reason: a guarded session must keep the word at
 * its old value while the session runs and put it back if a suspend is aborted.
 *
 * What it changes: one 32-bit word in the kernel's hand-off page, in RAM. No NAND, no /setting,
 * no card, no UDIF list, no FTL leaf. A HOT-resumed camera keeps the value; a fresh boot (SS or
 * COLD) re-initialises it (factory snapshot / pm_setup = 0).
 *
 * Build: arm-linux-gnueabi, freestanding, ld -r with a5k_nohotprobe_mod.S (see Makefile). */
typedef unsigned int u32;
typedef unsigned long ulong;

extern ulong kallsyms_lookup_name(const char *name);
extern int printk(const char *fmt, ...);

#include "a5k_nohot.h"

#if defined(A5K_NOHOT_PEEK)
#define MODE_NAME "PEEK"
#elif defined(A5K_NOHOT_CLEAR)
#define MODE_NAME "CLEAR"
#define MODE_VAL  0u
#else
#define MODE_NAME "SET"
#define MODE_VAL  1u
#endif

int init_module(void)
{
    struct nohot_id id;
    u32 old;
    int bad = nohot_identify(&id);
    if (bad) {
        printk("a5k_nohotprobe: RESULT REFUSED (%s): identity checks failed (mask %#x: prepare %p setup %p "
               "cpu_resume %08lx syscore %p, pm.sus_error PA %08x pm.resume PA %08x res_vec %08x) -- nothing written, "
               "camera unchanged\n", MODE_NAME, bad, id.prep, id.setup, id.resume, id.syscore, id.pa, id.pa_res, id.res_word);
        return -22;                                /* EINVAL */
    }
    old = *id.word;
#if defined(A5K_NOHOT_PEEK)
    printk("a5k_nohotprobe: RESULT PEEK: pm.sus_error @PA %08x = %u, pm.resume = %08x (read only, nothing written)\n",
           id.pa, old, id.res_word);
#else
    if (old > 1u) {
        printk("a5k_nohotprobe: RESULT REFUSED (%s): pm.sus_error @PA %08x holds %#x, not 0/1 -- nothing written, "
               "camera unchanged\n", MODE_NAME, id.pa, old);
        return -22;
    }
    {
    u32 now;
    *id.word = MODE_VAL;
    __asm__ __volatile__("dsb" ::: "memory");
    now = *id.word;
#if defined(A5K_NOHOT_CLEAR)
    printk("a5k_nohotprobe: RESULT CLEAR: pm.sus_error @PA %08x %u -> %u (read back %u): the next switch-off is a "
           "plain stock one again. Module not kept loaded (insmod reports an error by design); nothing else changed\n",
           id.pa, old, MODE_VAL, now);
#else
    printk("a5k_nohotprobe: RESULT SET: pm.sus_error @PA %08x %u -> %u (read back %u): the next switch-off leaves "
           "the stock 'do not resume' flag; if the bootloader honours it the next switch-on is a FRESH boot "
           "(uptime restarts), if it ignores it a HOT resume (uptime continues). Module not kept loaded "
           "(insmod reports an error by design); nothing else changed\n", id.pa, old, MODE_VAL, now);
#endif
    }
#endif
    return -11;                                    /* EAGAIN: one-shot, never stays loaded */
}
