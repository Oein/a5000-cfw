/* a5k_nohot.h -- identity checks of the stock "do not resume this RAM image" hand-off word
 * pm.sus_error (docs/RE/boot/0025, 0026).
 *
 * Shared verbatim by
 *   a5k_nandguard.c  (emuNAND guard: NOHOT arming, a syscore hook writes 1 at every power-off)
 *   a5k_nohotprobe.c (one-shot device check: writes 1 once, never stays loaded)
 * so that both touch the word only after exactly the same checks. The includer provides
 * u32, ulong and kallsyms_lookup_name().
 *
 * What is checked (all must pass; any failure = nothing may be written):
 *   - cxd90014_pm_prepare, cxd90014_pm_setup, cxd90014_cpu_resume, udif_driver_suspend and
 *     register_syscore_ops resolve (kallsyms), word aligned;
 *   - 12 instruction words of cxd90014_pm_prepare (0x400520e0 on firmware 1.10), its
 *     "bl udif_driver_suspend" and the "sus_error := 1" sequence; its literal names the pm
 *     parameter block;
 *   - cxd90014_pm_setup clears pm.sus_error at init (ldr/mov #0/str sequence) and its literal
 *     names the same block;
 *   - the block's pm.sus_error and pm.resume PAs are set, word aligned, in one 4 KiB page of
 *     lowmem (0x80000000..0x8c800000);
 *   - the pm.resume word holds a cpu_resume stub-chain vector (cpu_resume-0x28 .. cpu_resume; the
 *     live resume vector set by cxd_create_warmbootimage, all of which reach cxd90014_cpu_resume),
 *     so the page really is the live hand-off page (see nohot_resume_vec_ok; docs/RE/boot/0032).
 * Result mask bits: 1 resolve, 2 pm_prepare code, 4 pm_setup code, 8 block address,
 * 16 PA values, 32 pm.resume content (id->res_word carries the value read). */

struct nohot_id {
    u32  *prep, *setup;            /* cxd90014_pm_prepare / cxd90014_pm_setup */
    ulong resume, usus;            /* cxd90014_cpu_resume / udif_driver_suspend */
    void *syscore;                 /* register_syscore_ops */
    u32   pa, pa_res;              /* PAs of pm.sus_error / pm.resume (0 if not reached) */
    u32   res_word;                /* content read from the pm.resume word (the live resume vector PA); 0 if not reached */
    volatile u32 *word;            /* lowmem VA of pm.sus_error (PA - 0x40000000, as the kernel); 0 if bad */
};

static int nohot_bl_to(const u32 *at, ulong to)  /* ARM "bl" at *at branches to `to` */
{
    u32 w = *at; long off;
    if ((w & 0xff000000u) != 0xeb000000u) return 0;
    off = (long)((w & 0x00ffffffu) << 8) >> 6;  /* sign-extended imm24 * 4 */
    return (ulong)at + 8 + off == to;
}

/* The pm.resume word holds the LIVE resume vector, which cxd90014 sets (cxd_create_warmbootimage,
 * driven by cxd90014_ssboot_stat) to one of the cpu_resume stub-chain entries, not always plain
 * cxd90014_cpu_resume: profile(ssboot_stat 0)/optimize(1)/ssboot_pre(2)/ssboot(4) each
 * "mov r1,#k; b cpu_resume_common", and common "sub r0,pc,#0x2c; str r1" then falls through to
 * cxd90014_cpu_resume. All six converge on cxd90014_cpu_resume. pm_setup writes plain cpu_resume
 * at init, but the first warm-boot image (power save) rewrites it to the mode's variant -- so on a
 * running camera this word is typically the profile entry (cpu_resume - 0x28), NOT cpu_resume.
 * Accept any entry of the chain [cpu_resume-0x28 .. cpu_resume], 8-byte stride, and byte-verify the
 * stub instruction so the word still anchors the hand-off page identity (docs/RE/boot/0032). */
static int nohot_resume_vec_ok(u32 rv, ulong cpu_resume_va)
{
    ulong cr = (ulong)cpu_resume_va + 0x40000000u;   /* PA of cxd90014_cpu_resume */
    ulong d, va; u32 insn, want;
    if ((ulong)rv < 0x40000000u || (rv & 3) || (ulong)rv > cr) return 0;
    d = cr - (ulong)rv;
    if ((d & 7) || d > 40) return 0;                 /* chain: cpu_resume-0x28 .. cpu_resume */
    va = (ulong)rv - 0x40000000u;                    /* kernel VA of the stub */
    insn = *(volatile u32 *)va;
    switch (d) {
    case 0:  want = 0xe321f0d3u; break;              /* cxd90014_cpu_resume:    msr cpsr_c,#0xd3 */
    case 8:  want = 0xe24f002cu; break;              /* cpu_resume_common:      sub r0,pc,#0x2c */
    case 16: want = 0xe3a01004u; break;              /* cpu_resume_ssboot:      mov r1,#4 */
    case 24: want = 0xe3a01003u; break;              /* cpu_resume_ssboot_pre:  mov r1,#3 */
    case 32: want = 0xe3a01002u; break;              /* cpu_resume_optimize:    mov r1,#2 */
    case 40: want = 0xe3a01001u; break;              /* cpu_resume_profile:     mov r1,#1 */
    default: return 0;
    }
    return insn == want;
}

/* 0 = every check passed (id->word valid); else the mask above (id->word = 0) */
static int nohot_identify(struct nohot_id *id)
{
    /* cxd90014_pm_prepare (0x400520e0): words 0..14, bl at 3 (udif_driver_suspend), 6 (wbi_drop),
     * 12 (sleep entry), 13 (warm_boot_pm_prepare); literal 15 = parameter block (0x4037be30) */
    static const u32 PREP[12] = { 0xe1a0c00du, 0xe92dd800u, 0xe24cb004u, 0, 0xe3500000u, 0x0a000006u,
                                  0, 0xe59f3018u, 0xe3a00001u, 0xe5932054u, 0xe3a03103u,
#ifdef A5K_NOHOT_SELFTEST_BAD           /* negative test builds only: one expected word wrong -> must refuse */
                                  0xe7820004u };
#else
                                  0xe7820003u };
#endif
    u32 *blk = 0, i; int bad = 0;
    id->prep    = (u32 *)kallsyms_lookup_name("cxd90014_pm_prepare");
    id->setup   = (u32 *)kallsyms_lookup_name("cxd90014_pm_setup");
    id->resume  = kallsyms_lookup_name("cxd90014_cpu_resume");
    id->usus    = kallsyms_lookup_name("udif_driver_suspend");
    id->syscore = (void *)kallsyms_lookup_name("register_syscore_ops");
    id->pa = 0; id->pa_res = 0; id->res_word = 0; id->word = 0;
    if (!id->prep || !id->setup || !id->resume || !id->usus || !id->syscore ||
        (((ulong)id->prep | (ulong)id->setup | id->resume) & 3)) {
        bad = 1;
    } else {
        for (i = 0; i < 12; i++) if (PREP[i] && id->prep[i] != PREP[i]) bad |= 2;
        if (!nohot_bl_to(&id->prep[3], id->usus)) bad |= 2;
        blk = (u32 *)(ulong)id->prep[15];
        /* cxd90014_pm_setup (0x40052120): +0x70 ldr r2,[r4,#0x54]; +0x7c str r1(=0),[r2,r3]: clears
         * pm.sus_error at init; literal +0xc4 = the same parameter block */
        if (id->setup[0x70 / 4] != 0xe5942054u || id->setup[0x78 / 4] != 0xe3a01000u ||
            id->setup[0x7c / 4] != 0xe7821003u || id->setup[0xc4 / 4] != (u32)(ulong)blk) bad |= 4;
        if ((ulong)blk < 0x40000000UL || ((ulong)blk & 3)) bad |= 8;
    }
    if (!bad) {
        id->pa = blk[0x54 / 4]; id->pa_res = blk[0x58 / 4];
        if (id->pa == 0xffffffffu || id->pa_res == 0xffffffffu || (id->pa & 3) || (id->pa_res & 3) ||
            (id->pa >> 12) != (id->pa_res >> 12) || id->pa < 0x80000000u || id->pa >= 0x8c800000u) bad |= 16;
        else {
            id->res_word = *(volatile u32 *)(ulong)(id->pa_res - 0x40000000u);
            if (!nohot_resume_vec_ok(id->res_word, id->resume)) bad |= 32;
        }
    }
    if (!bad) id->word = (volatile u32 *)(ulong)(id->pa - 0x40000000u);
    return bad;
}
