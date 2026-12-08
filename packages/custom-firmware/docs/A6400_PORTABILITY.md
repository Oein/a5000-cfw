# a6400 (ILCE-6400, fw 2.00) portability study — 2026-11-15

Basis: local static study (unpacked `firmware/Update_ILCE6400V200.exe` in the scratchpad), `tools/fwtool.py/devices.yml`, `tools/Sony-PMCA-RE/README.md`, and the first page of the public repository ivica00/sony-a6400-research. No device work was done. Unconfirmed items are marked [?].

## Unpack result summary
- `cfw/scripts/extract_dat.py`: works as is (DATV/PROV/UDID/FDAT/DEND). `fwtool unpack`: works (crypterName **CXD90045**, pycryptodomex required). The updater USB PID is 0x3E2, the same family as the a5000.
- Kernel: `3.0.27_nl-rt106+ SMP PREEMPT RT`, gcc 4.5.1 (Sony CE Linux 8.2.5.7), build date 2019-05-27, i.e. **the same kernel family as the a5000**. version.txt is `38111_03.2019052701`.
- The partition layout (mount.conf) is almost the same as the a5000: /setting, /system (nflasha3=vmlinux+initrd), /wbi (nflasha5, `WBI1` magic), /rootfs, /usr (nflasha15). mount.conf still has an `/android/system` (nflasha16) entry, but **the update package has no nflasha16 image** (the a5000 has one).
- In `/usr/lib` (126 files), **libsdcom.so, libScalarDaemon.so, and sdmon.elf are gone**, and the strings `UX_DEBUG_CLIENT`, `ScalarDaemon`, and dalvik appear nowhere in nflasha3/5/7/15. What remains unchanged: `im.elf` (21KB loader, same structure), `libObj.so`, `viewUnified2~8.so`, `bk.elf`, `libbackup.so` (Backup_read/write), `grm_gles.ko` and `/dev/dmpgles2`, kernel uinput.
- In `devices.yml`, the ILCE-6400 entry has no `apps:` field (the a5000/a6000 have it). That is, **there is no PMCA app platform**. PMCA-RE README: "CXD90045/CXD90057 devices are not compatible because their **firmware is cryptographically signed**."

## Portability by component
| a5000 component | Applicability to a6400 | Basis |
|---|---|---|
| fwtool unpack / extract_dat | **Works as is** | Actually unpacked in this study |
| fwtool **pack** (repackaging, CFW) | **Does not work** | CXD90045 uses signed firmware (PMCA-RE README). Track D is effectively blocked |
| Sony-PMCA-RE app install / updatershell | **Does not work** [?] | Explicitly stated as unsupported on CXD90045. The alternative entry route is the Mass Storage "USB Debugger v2" found by ivica00 (push+exec to RAM `/tmp_bt`) |
| OpenMemories telnet root | **Does not work** | OM-Tweak is a PMCA app, so it cannot be installed on the a6400 |
| Track A Android app (CameraEx/ScalarInput) | **Does not work** | The Android partition image, dalvik, and PMCA are all absent. The premise from memory of "Track C = a6400 app" does not hold [?: final confirmation with a real-device rootfs] |
| Track A UI design, layout, EXP settings logic | **Needs changes** | Design and mapping assets are reusable. The execution base must be rewritten natively |
| Track B SDCom control channel | **Does not work / replacement needed** | No libsdcom or ScalarDaemon. Camera control must be done via osal_uipc messages inside im.elf or via viewUnified/libObj hooking (ivica00's approach) |
| Track B Rigel UX_DEBUG_CLIENT window | **Does not work** [?] | String absent. Only the graphics grm_gles/dmpgles2 path is common |
| event0 / uinput input | **Needs changes** [?] | The kernel has uinput. Whether im.elf creates the "D keyboard" as on the a5000 is unconfirmed |
| Backup.bin / bk.elf / whitelist | **Needs changes** | bk.elf and libbackup exist. propId values must be re-confirmed per model (same brick rules) |
| Menu data (viewUnified2 node tree) RE technique | **Needs changes** | Same .so names and structure. Offsets and nodes must be analyzed anew. ivica00's touch-menu mod succeeded via RAM hooking of viewUnified2/libObj/libMWF |
| QEMU emulator (CXD90014 model) | **Needs changes** | ivica00 reports: a6400 = CXD90045, Cortex-A5×4, SMP. Since the kernel is the same, the machine skeleton and NAND HLE approach are likely reusable. Peripheral addresses and blocks need rechecking [?]. ivica00 also has an out-of-tree QEMU `sony-a6400` (boots to a shell) |
| sub-micro / CamCore·SA DSP / F_USB20HDC models | **Needs changes** [?] | New blocks (usb_darwin, xhci-hcd.ko present → may have changed to a USB3 controller) |
| Brick-safety principle (RAM only, no flash) | **Applies as is** | ivica00 follows the same rules (no flash, no /dev/mem sweeps) |

## Quick investigations to do next
1. Read the docs in the ivica00 repository (USB Debugger v2 entry procedure, QEMU machine source, mod loader) and map them to our Track B design.
2. Diff the a6400 `libObj.so` and `viewUnified2.so` against the a5000 ones in IDA to find the control API that replaces SDCom (osal_uipc message IDs).
3. Check the init scripts of the nflasha7 rootfs for traces of Android startup and the input devices that im.elf brings up.
4. Cross-check the a6400 real-device SoC address map against the ivica00 QEMU source and our `emulator/docs/HARDWARE.md`.

## Conclusion
**This is not at the level of "do a bit of investigation and port it as is."** What can be reused: tools (unpacking), the same kernel and partition knowledge, the Sony UI library (libObj/viewUnified) RE technique, the emulator skeleton, safety principles, and the UI design. Track A (Android/PMCA), the SDCom/Rigel-based Track B, OM telnet, and fwtool repackaging (Track D) are **absent or blocked by signing** on the a6400. The realistic a6400 path is ivica00's approach, i.e. re-implementing our UI natively on top of the mod loader loaded into RAM via the USB Debugger and im.elf library hooking.

> 2026-11-15 user confirmation: the USB Debugger + RAM mod loader approach of ivica00/sony-a6400-research actually works (confirmed directly by the user).
