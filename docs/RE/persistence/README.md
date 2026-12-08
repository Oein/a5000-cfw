# persistence — Cold-Boot Persistence Feasibility (Assuming Flash Writes)

A category investigating how to auto-run the route-b patch on every cold boot after power-off, and the integrity/authenticity checks that block it. This is a **feasibility study of the highest-brick-risk path in CLAUDE.md §1** and not an exploit/flashing procedure.

| No. | Report | Status |
|---|---|---|
| 0001 | [Cold-boot persistence feasibility map](0001.%20cold-boot-patch-feasibility.md) | Scheme derived (local + cross-checked against public fwtool), auto-execution observed (emulator), flash writes unverified on real hardware |
| 0002 | [a6400 sibling project CFW lessons](0002.%20a6400-sibling-cfw-lessons.md) | Sibling-repository literature survey (derived), a5000 applicability inferred |
| 0003 | [Replacement transition — live-verified in the emulator](0003.%20live-replacement-transition-emulator.md) | **DONE (emulator):** custom UI auto-loads on cold boot via `/setting` LD_PRELOAD (no ptrace); a5kinproc.so mapped into im.elf, custom OSD rendered. First transition rung executed end-to-end |

## One-Line Conclusion
The a5000 (CXD90014) **has no digital signature** — protection is only public-key symmetric AES + CRC/checksums (forgeable). So there is no "signature barrier", but the **recommended persistence is the flash-unmodified `/setting` LD_PRELOAD (brick risk 0)**, and the real blocker when actually modifying flash is not signatures but **WBI consistency + the recovery invariant**.

## Open Items
- Determine the bootloader mode decision source (FAT flag vs sub-LSI) on real hardware
- Actual values of cold-boot `wbi_memclr`/boot-unit preload (real-hardware RAM dump)
- When `/setting` auto-execution triggers under warm resume (real hardware)
- Whether a non-flag bootloader recovery entry (key hold) exists
- Confirm the absence of anti-rollback/fuses (bootloader dump needed)
