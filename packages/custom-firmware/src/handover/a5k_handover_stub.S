/* MMU-off part of a5k_handover (docs/RE/boot/0033). Runs from one lowmem page that the module fills;
 * position independent, no stack. Entered from the patched cxd90014_cpu_resume after a power cycle:
 * SVC, IRQ/FIQ off, MMU off. Copies the page list {src PA, dst PA}, then enters the fresh kernel
 * as the bootloader does (r0 = 0, r1 = machine id, r2 = tags). */
    .section .rodata, "a", %progbits
    .arm
    .align 2
    .global ho_stub, ho_stub_end, ho_stub_list, ho_stub_n, ho_stub_flush, ho_stub_sus
    .global ho_early, ho_early_end, ho_script, ho_script_end
ho_stub:
    msr     cpsr_c, #0xd3
    ldr     r12, ho_stub_flush          /* v7_flush_kern_cache_all by PA, as the stock resume does */
    blx     r12
    dsb
    isb
    mrc     p15, 0, r0, c1, c0, 0
    bic     r0, r0, #0x1000             /* I */
    bic     r0, r0, #0x0007             /* C A M */
    mcr     p15, 0, r0, c1, c0, 0
    mov     r0, #0
    mcr     p15, 0, r0, c8, c7, 0       /* TLBIALL */
    dsb
    isb
    ldr     r1, ho_stub_sus             /* pm.sus_error = 1: a reset from here on boots stock */
    mov     r0, #1
    str     r0, [r1]
    dsb
    ldr     r10, ho_stub_list
    ldr     r11, ho_stub_n
1:  ldmia   r10!, {r8, r9}
    add     r12, r8, #0x1000
2:  ldmia   r8!, {r0-r7}
    stmia   r9!, {r0-r7}
    cmp     r8, r12
    blo     2b
    subs    r11, r11, #1
    bne     1b
    mov     r0, #0
    mcr     p15, 0, r0, c7, c5, 0       /* ICIALLU */
    mcr     p15, 0, r0, c7, c5, 6       /* BPIALL */
    dsb
    isb
    ldr     r1, =0x00000da8
    ldr     r2, =0x80024000
    ldr     pc, =0x80038000
ho_stub_list:  .word 0
ho_stub_n:     .word 0
ho_stub_flush: .word 0
ho_stub_sus:   .word 0
    .ltorg
ho_stub_end:
    .data
ho_early:      .incbin "a5k_early.ko"
ho_early_end:
ho_script:     .incbin SCRIPT
ho_script_end:

    .section .modinfo, "a", %progbits
    .ascii "license=GPL\0"
    .ascii "description=RAM-only handover to a fresh kernel (docs/RE/boot/0033)\0"
    .ascii "depends=\0"
    .ascii "vermagic=3.0.27_nl-rt106 SMP preempt mod_unload ARMv7 \0"
    .section .gnu.linkonce.this_module, "aw", %progbits
    .align 2
    .global __this_module
    .type __this_module, %object
    .size __this_module, 316
__this_module:
    .space 12, 0
    .ascii "a5k_handover"
    .space (0xbc - 24), 0
    .word init_module
    .space (316 - 0xc0), 0
    .section .note.GNU-stack, "", %progbits
