/* Host unit test for nohot_resume_vec_ok() (a5k_nohot.h), the relaxed NOHOT bit-0x20
 * resume-vector check (docs/RE/boot/0032). Runs on x86-64, no QEMU, no camera.
 *
 * The function dereferences VA(rv) = rv - 0x40000000 as a kernel pointer, so the test
 * maps a page at a fixed low address and lays down the real cxd90014 resume stub chain
 * there, then calls the real function with addresses that resolve into that page.
 *
 * Build/run: make nohottest   (see Makefile) */
#include <stdio.h>
#include <stdint.h>
#include <sys/mman.h>

typedef uint32_t u32;
typedef unsigned long ulong;
unsigned long kallsyms_lookup_name(const char *n) { (void)n; return 0; }
int printk(const char *f, ...) { (void)f; return 0; }

#include "a5k_nohot.h"

static int fails;
static void expect(const char *what, int got, int wanted)
{
    if (got != wanted) { printf("  FAIL %-34s got %d want %d\n", what, got, wanted); fails++; }
    else               { printf("  ok   %-34s = %d\n", what, got); }
}

int main(void)
{
    (void)nohot_bl_to; (void)nohot_identify;   /* unused in this test */
    const ulong MAPBASE = 0x30000000UL;
    u32 *s = mmap((void *)MAPBASE, 4096, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (s == MAP_FAILED) { perror("mmap"); return 2; }

    /* The exact stub chain from firmware 1.10 vmlinux (0x400523a4..0x400523cc), 8 bytes each */
    s[0]  = 0xe3a01001u; s[1]  = 0xea000005u;   /* +0x00 cpu_resume_profile:    mov r1,#1; b common */
    s[2]  = 0xe3a01002u; s[3]  = 0xea000003u;   /* +0x08 cpu_resume_optimize:   mov r1,#2; b common */
    s[4]  = 0xe3a01003u; s[5]  = 0xea000001u;   /* +0x10 cpu_resume_ssboot_pre: mov r1,#3; b common */
    s[6]  = 0xe3a01004u; s[7]  = 0xeaffffffu;   /* +0x18 cpu_resume_ssboot:     mov r1,#4; b common */
    s[8]  = 0xe24f002cu; s[9]  = 0xe5801000u;   /* +0x20 cpu_resume_common:      sub r0,pc,#0x2c; str */
    s[10] = 0xe321f0d3u; s[11] = 0xebffdd9du;   /* +0x28 cpu_resume:             msr cpsr_c,#0xd3; ... */

    ulong cpu_resume_va = MAPBASE + 0x28;        /* VA of cxd90014_cpu_resume */
    u32   cr = (u32)(cpu_resume_va + 0x40000000u);

    printf("nohot_resume_vec_ok: accept the whole stub chain (device profile case = cr-0x28)\n");
    expect("profile    (cr-0x28)", nohot_resume_vec_ok(cr - 0x28, cpu_resume_va), 1);
    expect("optimize   (cr-0x20)", nohot_resume_vec_ok(cr - 0x20, cpu_resume_va), 1);
    expect("ssboot_pre (cr-0x18)", nohot_resume_vec_ok(cr - 0x18, cpu_resume_va), 1);
    expect("ssboot     (cr-0x10)", nohot_resume_vec_ok(cr - 0x10, cpu_resume_va), 1);
    expect("common     (cr-0x08)", nohot_resume_vec_ok(cr - 0x08, cpu_resume_va), 1);
    expect("cpu_resume (cr)      ", nohot_resume_vec_ok(cr,        cpu_resume_va), 1);

    printf("reject everything else\n");
    expect("one past chain (cr-0x30)", nohot_resume_vec_ok(cr - 0x30, cpu_resume_va), 0);
    expect("above cpu_resume (cr+8) ", nohot_resume_vec_ok(cr + 0x08, cpu_resume_va), 0);
    expect("wrong stride (cr-4)     ", nohot_resume_vec_ok(cr - 0x04, cpu_resume_va), 0);
    expect("misaligned (cr-2)       ", nohot_resume_vec_ok(cr - 0x02, cpu_resume_va), 0);
    expect("below lowmem (0x1000)   ", nohot_resume_vec_ok(0x1000,   cpu_resume_va), 0);

    /* right slot, wrong opcode: a word pointing at cr-0x28 whose insn is NOT the profile stub */
    s[0] = 0xdeadbeefu;
    expect("profile slot, bad insn  ", nohot_resume_vec_ok(cr - 0x28, cpu_resume_va), 0);
    s[0] = 0xe3a01001u;

    printf(fails ? "\nRESULT: %d FAILED\n" : "\nRESULT: all passed\n", fails);
    return fails ? 1 : 0;
}
