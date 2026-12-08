# Building & booting the sony-a5000 emulator on Linux (headless)

The checked-in `qemu/build/` was configured on the original author's macOS machine, so its
`build.ninja` hard-codes `/Users/oein/...` meson paths and cannot rebuild elsewhere. On a
Linux host, configure a **fresh out-of-tree build dir** — the custom machine and devices
are registered in the source tree (`hw/arm/sony_a5000.c`, `hw/misc/cxd90014_*`,
meson/Kconfig), so a clean configure picks them all up, including the SA processing-model
wiring (`cxd90014_sa.c`, docs/RE/imaging/0011 + `tools/sa_procmodel/`).

## Prereqs (verified present on this host)
meson ≥1.7, ninja, gcc, python3, glib-2.0 ≥2.84.

## Configure + build (arm-softmmu only)
```bash
cd packages/emulator/qemu
mkdir -p build-linux && cd build-linux
../configure --target-list=arm-softmmu --disable-werror --enable-debug
ninja qemu-system-arm          # ~2050 objects; links qemu-system-arm (~71 MB)
```
Confirm the machine + model are in: `./qemu-system-arm -M help | grep a5000` →
`sony-a5000  Sony ILCE-5000 (CXD90014, Cortex-A5 MPCore)`; and
`strings qemu-system-arm | grep procmodel` shows the SA compute-model probe compiled in.

`build-linux/` lives under the gitignored `qemu/` tree, so it is not committed; this file
is the reproducible recipe.

## Boot headless (no display, no real hardware)
Firmware artifacts live under `packages/data/` (gitignored); point `A5K_FW` at them and
`A5K_QEMU` at the fresh binary:
```bash
cd packages/emulator
A5K_FW="$PWD/../data/firmware" \
A5K_QEMU="$PWD/qemu/build-linux/qemu-system-arm" \
A5K_DEBUG_CONSOLE=1 \
timeout 35 ./run.sh -display none
```
`-display none` avoids the GTK init that fails on a headless box (the earlier "gtk
initialization failed" blocker). `A5K_DEBUG_CONSOLE=1` puts the Sony klog console on
stdout.

## Boot depth reached (2026-12-08, this binary)
A clean cold boot runs through, headless, without crashing:
```
stage 1 (loader) → stage 2: kernel 3478912 B + initrd 4076544 B from NAND
Linux kernel boots → init → ko_insmod (sata/msen/usbg optional, non-fatal)
"Starting Android..."  → init drops adbd / flash_recovery (absent)
DMP_2D_Initialize : 0
stella [WindowServer] Initialize Window System  (640×480, 2 buffers)
UX_WINDOW_SYSTEM thread started;  OSAL MsgQueUipc queues running
```
i.e. the emulator boots the **real firmware** up to the Sony camera **UI window system
(`stella` / `UX_WINDOW_SYSTEM`)** — the view framework mapped in
`docs/RE/binaries/0003 §5`. Captured log: `packages/data/re/ghidra/emu_boot_linux.log`.

Always stop background instances afterwards: `pkill -f qemu-system-arm`.

## What this unblocks
- The "full QEMU build was never run" / cross-machine meson blocker — resolved here.
- The "headless display" blocker — resolved with `-display none`.
- The SA processing-model wiring (`sa_procmodel`) is now compiled into a **running** binary
  (not just unit-tested standalone).

## Runtime engine observation (2026-12-08, `-d unimp`)
A 60 s headless cold boot with engine logging on (`-d unimp -D log`) shows which engine
devices actually run (`packages/data/re/ghidra/emu_boot_unimp.log`, 191 821 lines):

| device | hits in boot | meaning |
|---|---|---|
| `cxd90014-opd` | 1014 | output/OSD plane — active |
| **`cxd90014-campig`** | **21** | **camera front-end frame block fires 21× → the camera frame engine is live** |
| `cxd90014-sysctl` | 2 | system control |
| `cxd90014-sa` | **0** | SA-DSP scaler/NR — **does not fire during liveview boot** |

So the camera pipeline is genuinely running headless (campig produces frames), but the
**SA-DSP path is capture-gated**, not liveview-driven — consistent with the op catalog
(SPICA/NR/etc. run on capture, docs/RE/imaging/0008). Therefore the `[procmodel]` probe in
`cxd90014_sa.c` will only log once a **still capture** is triggered; booting to liveview is
not enough. The precise next runtime step is to drive a capture (SDCom capture command /
shutter) via `tools/a5kshell.py` + the camera control path (binaries/0008 `sendCommand`),
then grep the `-d unimp` log for `cxd90014-sa` / `[procmodel]`. Liveview-frame processing
goes through the RC resize path (ch23→ch26, imaging/0002), a different device from SA.
