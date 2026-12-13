    /* module metadata for the one-shot a5k_nohotprobe builds (layout as in a5k_nandguard_mod.S).
     * init_module always returns an error, so there is no exit function and nothing stays loaded. */
    .section .modinfo, "a", %progbits
    .ascii "license=GPL\0"
    .ascii "description=one-shot pm.sus_error check (docs/RE/boot/0026)\0"
    .ascii "depends=\0"
    .ascii "vermagic=3.0.27_nl-rt106 SMP preempt mod_unload ARMv7 \0"
    .section .gnu.linkonce.this_module, "aw", %progbits
    .align 2
    .global __this_module
    .type __this_module, %object
    .size __this_module, 316
__this_module:
    .space 12, 0
    .ascii "a5k_nohotprobe"
    .space (60 - 14), 0
    .space (0xbc - 72), 0
    .word init_module
    .space (316 - 0xc0), 0
    .section .note.GNU-stack, "", %progbits
