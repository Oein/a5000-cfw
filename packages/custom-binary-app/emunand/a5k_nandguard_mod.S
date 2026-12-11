    /* Module metadata sections for a5k_nandguard (no __versions: the a5000
     * kernel has CONFIG_MODVERSIONS off, confirmed from stock .ko files).
     * this_module layout for 3.0.27_nl-rt106: init @0xbc (verified: init ran
     * in the emulator), cleanup/exit @0x124 (= struct module[0x49], from
     * sys_delete_module: `(*(code*)mod[0x49])()`), size 316. A wrong exit
     * offset makes the kernel mark the module [permanent] (unloadable). */
    .section .modinfo, "a", %progbits
    .ascii "license=GPL\0"
    .ascii "description=emuNAND NAND write-guard (probe build)\0"
    .ascii "depends=\0"
    .ascii "vermagic=3.0.27_nl-rt106 SMP preempt mod_unload ARMv7 \0"

    .section .gnu.linkonce.this_module, "aw", %progbits
    .align 2
    .global __this_module
    .type __this_module, %object
    .size __this_module, 316
__this_module:
    .space 12, 0
    .ascii "a5k_nandguard"
    .space (60 - 13), 0
    .space (0xbc - 72), 0
    .word init_module
    .space (0x124 - 0xc0), 0
#ifdef A5K_NO_UNLOAD
    /* DEVICE build: exit == NULL with init set => sys_delete_module returns EBUSY and
     * lsmod shows [permanent]. rmmod on a live camera is brick-class (boot/0016 s3.1):
     * the only exit after `SHADOW active` is a power-cycle. */
    .word 0
#else
    .word cleanup_module
#endif
    .space (316 - 0x128), 0

    .section .note.GNU-stack, "", %progbits
