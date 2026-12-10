# boot — Firmware Packaging, Partitions, WBI, Autostart, Recovery

| No. | Report | Status |
|---|---|---|
| 0001 | [Firmware packaging, partitions, boot chain](0001.%20firmware-partitions-and-boot-chain.md) | derived + observed |
| 0002 | [WBI snapshot and the pitfalls of modifying /usr](0002.%20wbi-warm-snapshot.md) | factory snapshot resume observed, creation/invalidation derived |
| 0003 | [dmode + env.txt autostart](0003.%20autostart-via-dmode-and-env.md) | observed (emulator-confirmed) |
| 0004 | [Recovery paths and the recovery invariant](0004.%20recovery-paths-and-invariant.md) | derived, real-device rehearsal unverified |
| 0005 | [Warm boot (WBI snapshot resume) restore sequence and emulator implementation](0005.%20warm-boot-restore.md) | sequence derived+observed, SS kernel/device resume observed, im.elf UI not reached |
| 0006 | [emuNAND — how far is it possible on the real device](0006.%20emunand-on-real-camera-feasibility.md) | storage stack and loop/bind/SD raw reads observed (emulator), guard hook points derived, userland switch unverified |
| 0007 | [NAND write guard spec](0007.%20nand-write-guard-spec.md) | hook targets derived (Ghidra), **probe module insmod/rmmod verified in emulator, 8 chokepoints resolved**, CoW patch not implemented |
| 0008 | [FTL physical leaf call contract (lld.ko)](0008.%20ftl-physical-leaf-contract.md) | **confirmed** (triple-verified by Ghidra+ELF+live): leaf=lld.ko (base 0x3f00f000), write/read/erase args, returns, (pblk,page) key, and shadow hook plan settled. Some field meanings need one runtime confirmation |
| 0009 | [emunand-design-roadmap](<0009. emunand-design-roadmap.md>) | **emuNAND consolidated design + roadmap** (Workflow: 6-angle sweep+synthesis). Confirms A5K_GUARD_SHADOW live-verified (13 FTL leaves, oracle-delta-0 ×2); maps DONE/PARTIAL/OPEN (RAM-only shadow, teardown=cold-reboot, 2/3 consecutive-pass gate); SD-persistent vdisk design, full write-path coverage audit, FTL-leaf completeness, teardown hardening, a6400 emunand_vdisk ref; 10-step roadmap |
| 0010 | [firmware-update-stack-harness](<0010. firmware-update-stack-harness.md>) | **Updater install harness (5 libs: updatercorecommon/common/cryptfileinput/ufunc/talk)**: parse/verify/decrypt/stage→dlopen libupdaterbody.so. Auth = NON-crypto (8B magic+CRC32+16bit sum, no pubkey); AES-128 descramble key (KeyArray) in libupdatertalk; 16B chassis-id compat gate. **None of the 5 write NAND** (only tmpfs/loop/RO /dev/mem); the real flash program is in libupdaterbody.so (out of scope, next report). emuNAND FTL-leaf guard (0009) covers it by construction. Brick-class |
| 0011 | [libupdaterbody-nand-write-path](<0011. libupdaterbody-nand-write-path.md>) | **★ The actual FW-update NAND programmer, decisively analyzed.** `libupdaterbody.so` has NO raw-flash path: no ioctl/MEMERASE/`/dev/mtd`/lld/mumin — every write is libc `write()`/`Fsys_Write` into mounted `/dev/nflashaN` + `Fsys_Format` (whole-partition) → kernel FS → block layer → **the lld.ko FTL leaves `A5K_GUARD_SHADOW` already hooks.** emuNAND covers the updater **by construction**; no new hooks. Writer = `UpdaterBody::Execute` (vtable+8), KeyTag-per-record extract; flag area=nflasha1, /setting=nflasha2, payload partitions data-driven from body `config.xml`. Soft model/region gates, no crypto sig / no rollback block. Residual: body `program/` scripts + dlopen modules (Sony IP) unanalyzed (but no `/dev/mtd` exists → still FTL) |

## Open items
- emuNAND ([0006]/[0007]): ✅ oracle (physical-write counter) · ✅ guard spec (Ghidra) · ✅ loop offset tool (X5) done. Remaining: implement `a5k_nandguard.ko` + emulator insmod verification, FAT/exFAT parser, cold-boot SD userland switch, whether a bootloader dump exists
- (Resolved: [0005] §6) ~~whether dmode/env.txt autostart applies under warm resume~~ → **does not apply under warm (HOT·SS)** (init not run); triggers only on cold, and route-b injection is used for warm
- SS-path im.elf wall: `Backup_nread(0x01700000,4)` in `initialize_setting` returns ≠4 on resume → assert/abort; the minimal stub = consistent Backup serving on the SS path (backup.ko resume/NAND read level, or HLE) — [0005] §5 blocker 2
- SS NAND/MUMIN hard-off: currently solved by auto-loading a device-private runtime file (`nand_lowmem.bin`); in future the board may reproduce the FTL hard-off directly — [0005] §2 and blocker 1
- `touch /setting/updater/mode` rehearsal (user approval required)
- Whether the bootloader has a non-flag entry (key hold)
- Live effect of ud_wbi_drop (dangerous, not attempted)
