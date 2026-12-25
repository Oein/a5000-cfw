/* Host unit test for the NOHOT identity checks (a5k_nohot.h, docs/RE/boot/0032). Runs on x86-64,
 * no QEMU, no camera. The checks use 32-bit kernel addresses, so the test maps low pages, lays down
 * the firmware 1.10 code words there and calls the real functions.
 *
 * Build/run: make nohottest   (see Makefile) */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>

typedef uint32_t u32;
typedef unsigned long ulong;

#define T_TEXT 0x50000000UL                     /* stands for the kernel text and data */
#define T_HAND 0x40021000UL                     /* lowmem VA of the hand-off page (PA 0x80021000) */
#define T_PREP (T_TEXT + 0x0e0)
#define T_SETUP (T_TEXT + 0x120)
#define T_CHAIN (T_TEXT + 0x3a4)
#define T_RESUME (T_CHAIN + 0x28)
#define T_USUS (T_TEXT + 0x800)
#define T_BLK (T_TEXT + 0xe30)
static int hide_resume;
unsigned long kallsyms_lookup_name(const char *n)
{
    if (!strcmp(n, "cxd90014_pm_prepare")) return T_PREP;
    if (!strcmp(n, "cxd90014_pm_setup")) return T_SETUP;
    if (!strcmp(n, "cxd90014_cpu_resume")) return hide_resume ? 0 : T_RESUME;
    if (!strcmp(n, "udif_driver_suspend")) return T_USUS;
    if (!strcmp(n, "register_syscore_ops")) return T_TEXT + 0x900;
    return 0;
}
int printk(const char *f, ...) { (void)f; return 0; }

#include "a5k_nohot.h"

static int fails;
static void expect(const char *what, int got, int wanted)
{
    if (got != wanted) { printf("  FAIL %-44s got %#x want %#x\n", what, got, wanted); fails++; }
    else               { printf("  ok   %-44s = %#x\n", what, got); }
}
#define W(a) (*(u32 *)(a))
#define RVEC W(T_HAND + 0x54)

/* firmware 1.10 vmlinux: chain 0x400523a4..0x400523cc, pm_prepare 0x400520e0, pm_setup 0x40052120 */
static void stock(void)
{
    static const u32 chain[] = { 0xe3a01001u, 0xea000005u, 0xe3a01002u, 0xea000003u, 0xe3a01003u, 0xea000001u,
                                 0xe3a01004u, 0xeaffffffu, 0xe24f002cu, 0xe5801000u, 0xe321f0d3u, 0xebffdd9du };
    static const u32 prep[] = { 0xe1a0c00du, 0xe92dd800u, 0xe24cb004u, 0, 0xe3500000u, 0x0a000006u, 0xebffe665u,
                                0xe59f3018u, 0xe3a00001u, 0xe5932054u, 0xe3a03103u, 0xe7820003u };
    memset((void *)T_TEXT, 0, 4096); memset((void *)T_HAND, 0, 4096);
    memcpy((void *)T_CHAIN, chain, sizeof chain);
    memcpy((void *)T_PREP, prep, sizeof prep);
    W(T_PREP + 12) = 0xeb000000u | (u32)((T_USUS - (T_PREP + 12) - 8) >> 2 & 0xffffff);
    W(T_PREP + 60) = T_BLK;
    W(T_SETUP + 0x70) = 0xe5942054u; W(T_SETUP + 0x78) = 0xe3a01000u; W(T_SETUP + 0x7c) = 0xe7821003u; W(T_SETUP + 0xc4) = T_BLK;
    W(T_BLK + 0x54) = 0x80021060u; W(T_BLK + 0x58) = 0x80021054u;
    RVEC = T_RESUME + 0x40000000u;
    hide_resume = 0;
}
static int run(void)
{
    struct nohot_id id; int bad = nohot_identify(&id);
    if ((bad == 0) != (id.word == (volatile u32 *)(T_HAND + 0x60))) { printf("  FAIL word pointer vs mask %#x\n", bad); fails++; }
    return bad;
}

int main(void)
{
    const u32 cr = T_RESUME + 0x40000000u;
    char what[64]; u32 i;
    if (mmap((void *)T_TEXT, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED ||
        mmap((void *)T_HAND, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) {
        perror("mmap"); return 2;
    }

    printf("accept: the entries that name a resume kind\n");
    stock(); expect("cpu_resume (COLD: written by pm_setup)", run(), 0);
    RVEC = cr - 0x10; expect("ssboot (factory snapshot header)", run(), 0);
    RVEC = cr - 0x28; expect("profile", run(), 0);
    RVEC = cr - 0x20; expect("optimize", run(), 0);
    RVEC = cr - 0x18; expect("ssboot_pre", run(), 0);

    printf("refuse: values that are not a vector of the chain\n");
    static const struct { const char *n; u32 v; } bad[] = {
        { "common (inside the chain)", (u32)(cr - 8) }, { "one entry before the chain", (u32)(cr - 0x30) },
        { "just past cpu_resume", (u32)(cr + 8) }, { "second word of a stub", (u32)(cr - 4) },
        { "misaligned", (u32)(cr - 2) }, { "VA instead of PA", (u32)T_RESUME }, { "zero", 0 },
        { "all ones (unset parameter)", 0xffffffffu }, { "foreign lowmem address", 0x80100000u },
        { "wraps below the chain", (u32)(cr - 0x28 + 0x80000000u) } };
    for (i = 0; i < sizeof bad / sizeof *bad; i++) { RVEC = bad[i].v; expect(bad[i].n, run(), 32); }

    printf("refuse: a foreign or truncated chain, whichever entry is stored\n");
    for (i = 0; i < 11; i++) {                 /* any single word off, seen from the first and the last entry */
        stock(); W(T_CHAIN + 4 * i) ^= 1u; RVEC = cr;
        snprintf(what, sizeof what, "word %u changed, vector cpu_resume", i); expect(what, run(), 32);
        RVEC = cr - 0x28;
        snprintf(what, sizeof what, "word %u changed, vector profile", i); expect(what, run(), 32);
    }
    stock(); W(T_CHAIN + 28) = 0xea000040u; RVEC = cr - 0x10;
    expect("ssboot stub branches elsewhere", run(), 32);
    stock(); memset((void *)T_CHAIN, 0, 0x20); RVEC = cr;
    expect("chain truncated to common + cpu_resume", run(), 32);

    printf("the other identity checks still refuse\n");
    stock(); hide_resume = 1; expect("cpu_resume does not resolve", run(), 1);
    stock(); W(T_PREP + 44) ^= 1u; expect("pm_prepare code", run(), 2);
    stock(); W(T_SETUP + 0x7c) ^= 1u; expect("pm_setup code", run(), 4);
    stock(); W(T_BLK + 0x58) = 0x80022054u; expect("hand-off words in two pages", run(), 16);
    stock(); W(T_BLK + 0x54) = 0xffffffffu; expect("pm.sus_error not set", run(), 16);

    if (fails) printf("\nRESULT: %d FAILED\n", fails); else printf("\nRESULT: all passed\n");
    return fails ? 1 : 0;
}
