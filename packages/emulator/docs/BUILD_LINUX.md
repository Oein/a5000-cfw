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

## Integrated model verification

The overlay and QEMU v10.1.0 patch now include the integrated playback
and HDMI paths from local QEMU revision `0ac42a8` and the geometry-based
ZIMA estimate command `0x1B`. The estimate uses the synthetic scan
model with no output buffer, including when scene input is enabled.
Applying the bundled patch to the upstream tag reproduced every patched
file in the tested source. On the Linux build, the serial stock suite
`a5k_regress.sh -n 3 -c -k` passed in 366 seconds with zero failures.
Set `PMCA_PY` to a Linux Python environment with the Sony-PMCA-RE USB
and Crypto imports available before testing MTP.

A later clean build applied the package overlay and patch
to the local `v10.1.0` tree. It configured with
`--target-list=arm-softmmu --enable-plugins --disable-docs --disable-tools --disable-download --enable-fdt=internal`.
The stock three-wake suite passed in 381 seconds with
zero failed checks. MTP, SD reinsertion, playback and the
final shell probe all passed. Two new 5456 × 3064 JPEGs
and two 5504 × 3656 ARWs decoded. The four original stills
and both FAT32 copies matched the seed. Separate QTests
passed for shutter switch overlap, 16:9 and 3:2 Auto Review
and enabled/default-off AudioIp channel 1 playback.
See `canonical-Dec18-review/` in recovery.

The checked-in overlay adds the panel hinge and the optional Zebra
preview to that build. A clean build of the exact overlay passed the
same suite with zero failed checks, after an earlier run of the same
binary failed the capture and playback checks. In a simultaneous A/B
run with the VM files on tmpfs, the overlay build passed and the
previously passing December 18 build failed those same two checks.
The post-wake capture failure is therefore intermittent on both
builds and remains open (RE_SA_JPEG section 6). Do not read a single
pass as proof that it is gone. See `canonical-Dec18-final/{run,ab/new,ab/old}.log`
in recovery.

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

### Capture-trigger attempt (2026-12-08) — hit the known APO/sendkey blocker
Driving a still capture to make the SA device (and the `[procmodel]` probe) fire was
attempted end-to-end:
- Booted headless with the guest root shell (`A5K_SHELL=10023`) + HMP monitor
  (`-monitor tcp:127.0.0.1:10024`) + `-d unimp`. **The guest shell works**
  (`tools/a5kshell.py --port 10023 run '…'`): confirmed **`im.elf` running (pid 146)** —
  the camera UI process is up.
- Shutter mapping (from `hw/arm/sony_a5000.c`): host key **S** = half-press (S1), **Shift+S
  / S+Space** = full-press (S2), driven onto GPIO p0.1/p0.11 (S1) and p1.5/p0.13 (S2).
- Injected `sendkey s` / `sendkey shift-s` sequences over HMP. **Result: no capture** —
  `cxd90014-sa` stayed at 0 and `cxd90014-campig` stayed frozen at 21 frames (the engine
  had already gone idle).
- **Cause = the documented interaction blocker** (prior session, memory
  `replacement-transition-rung1`): **APO (auto-power-off) idles the engine**, and HMP
  `sendkey` is a momentary tap that does not reproduce a sustained shutter *hold* on the
  GPIO. campig freezing at 21 is the APO idle signature.

So the runtime path to the **capture-driven** `[procmodel]` probe is understood and
reachable **only after** defeating APO (keep-alive) and issuing a held S2 (or an SDCom
capture command directly, binaries/0007 + 0008), which is a separate interactive task.

### Runtime self-check of the compiled model (observed, PASS)
To close the "compiled but never observed executing at runtime" gap without a capture,
`sa_realize` runs a **one-shot self-check** of the embedded formulas on a fixed vector and
logs it. Every headless boot now emits (with `-d unimp`):
```
cxd90014-sa: [procmodel-selftest] lensshd_gain=128 (want 128) minifloat=512 (want 512) -> PASS
```
This is a **runtime observation inside the running qemu-system-arm** — it proves the
recovered formulas (lens-shading gain, mini-float decode; docs/RE/imaging/0011), as
compiled into this emulator binary, execute and produce the unit-tested values at runtime.
It is deterministic and capture-independent; it is **distinct from** observing the model on
a real SA *capture request* (the `[procmodel]` probe in `sa_decode_request`), which stays
APO/shutter-hold gated. Together: the model is **unit-tested standalone (34/34)**,
**compiled into the running emulator**, and **verified executing at emulator runtime
(PASS)**; only its invocation on live capture-request data remains behind the APO blocker.

## Rebuild the verified 4K candidate

Use the engineering QEMU repository containing commit `0ac42a8`.
The local `eng-s76-vfx-recovery` branch points to this commit.
It includes the VFX interrupt wiring, packed pixel transfer and
resize loader queue. Create a separate checkout for the build.

```bash
git -C /path/to/a5k-qemu-eng worktree add --detach /path/to/a5k-qemu-4k 0ac42a8
mkdir /path/to/a5k-qemu-4k/build-linux
cd /path/to/a5k-qemu-4k/build-linux
../configure --target-list=arm-softmmu --disable-werror --enable-debug
ninja qemu-system-arm
./qemu-system-arm -machine help | rg sony-a5000
```

Pass the resulting executable to the project runner with `A5K_QEMU`.
The stock and guarded CFW test evidence is in
[menu/0013](../../../docs/RE/menu/0013.%20playback-items-root-cause-and-wiring.md).

The general `-n 3 -c` regression on this binary recorded
three HOT resumes, successful USB MTP identification, playback
of the existing card media, and a responsive final shell.
It also recorded failures in the early panel capture, clock
ratio, power-save timer readback, SD checkpoint, and fresh
capture. The test did not save a new JPEG within 301 seconds and
finished with five failed checks.
The run overlapped other emulator and storage activity, and
the cause of these failures has not been isolated. See
`s76-default-regression.clAfWC/run.log` under emulator recovery.

The matching `0bce3f4` control in
`s76-regression-control.KBwWde/run.log` also failed the early
panel and guest-clock checks. Its panel dump was black and its
clock ratio was below the accepted range. All three MENU dumps
matched and it could not verify the initial ten-second timer
setting. The candidate had a
capture timeout and a ratio above the accepted range. The control passed USB MTP and the first card insertion/removal,
then failed to read the slot after reinsertion before capture. It
also produced no new JPEG within 302 seconds. Neither run
isolates the cause of the capture failure.

The control displayed an existing photo before its shell
script exited with status 2. The harness was edited during
that run and Bash encountered a parse error near the end,
so the final shell check was unverified. The follow-up at
`s76-sd-retry-regression.k3XxBT/` executes a saved copy of
the harness to keep the running input stable.

The saved-harness follow-up confirmed SD insertion, removal
and reinsertion, including the mounted image path. The SD
check still failed at its guest shell liveness condition.
With the image reinserted and the slot reported present,
the capture check found no additional JPEG after 301 seconds.
The follow-up also failed to select a playback buffer after
three PLAY attempts. Its final guest shell check passed, and
`run.rc` reports six failed checks.

A separate cold-start diagnostic at
`s76-cold-capture-diagnostic.q35b1p/run.log` ran the same
candidate and SD fixture with `-n 0 -c`. Its SD checkpoint
passed and stock shooting saved two new JPEG/ARW pairs.
The first JPEG appeared 40 seconds after the shutter.
The early panel, guest-clock and MENU checks still failed.
The third PLAY attempt selected a visible playback buffer.
An independent read of the SD image listed both new pairs,
and both JPEG headers reported 5456×3064.

After NAND archival finished, the full `-n 3 -c` run at
`s76-post-archive-regression.V24UB5/run.log` reported zero
failed checks in 394 seconds. It passed boot display, clock
rate, MENU, three HOT wakes, the restored five-minute timer,
MTP, SD, two new JPEG/ARW pairs, playback, and the final
shell check. The temporary VM directory was removed.
The outer command session ended with status 143 after the
summary and did not write its separate `run.rc`.

### Sweep Panorama in QEMU

The overlay includes opt-in Apollo motion, sweep synchronization and
VFX primary-write interrupt handling. The Standard/Right run used
a 26-pixel translation of the live-view luma fixture for each frame:

```sh
A5K_QEMU=packages/emulator/qemu/build-linux-acc/qemu-system-arm.integrated-panorama \
    packages/emulator/run.sh \
    -global cxd90014-aif.lv-source=sweep:26 \
    -global cxd90014-sa.apollo-motion=on \
    -global cxd90014-sa.apollo-jpeg-scene=on \
    -global cxd90014-campig.sweep-sync=on \
    -global cxd90014-aif.vfx-primary-irq=on
```

The pinned binary SHA-256 is
`90edc056c3dee84be18c93dfe6a2dcb0fdf85765f97f49c0e01c803d1145e8af`.
Stock and guarded CFW saved identical decoded 8192 × 1856
panoramas, and the guarded NAND hash matched through shutdown.
A serial regression with the options off finished with zero
failed checks in 488 seconds, including three HOT resumes,
MTP, SD reinsertion, and strict JPEG/ARW decode. It required
one extra physical shutter input after the first input produced
no new files. This intermittent first-shot behavior remains open.
See [the sweep panorama evidence](../../../docs/RE/imaging/0014.%20sweep-panorama-notification-and-save-path.md).

To inject a separate grayscale scene, use
`qemu-system-arm.panorama-pgm` and add
`-global cxd90014-aif.sweep-source=/path/to/scene.pgm`.
The Wide/Left test used `lv-source=sweep:-42` and produced a strictly
decodable 12416 × 1856 frame from the PGM. The pinned binary SHA-256 is
`e9d9953bb4f739951cdc20a05c436207477870ef8619cd2ede60644cf4ad0dd6`.

For Up/Standard, use `qemu-system-arm.panorama-vertical` with
the Standard/Right command above, replace the live-view option with
`-global cxd90014-aif.lv-source=sweep:-22`, and add both
`-global cxd90014-aif.sweep-vertical=on` and
`-global cxd90014-sa.apollo-vertical=on`. Select Up and Standard
on the stock shooting menu before pressing the shutter. The pinned
binary SHA-256 is
`176970d9994f9e3224472f6b3a53b3b0440f98b84237af582eb7c43831531a76`.
The stock replay saved a decodable 3872 × 2160 JPEG with EXIF
Orientation 6 and retained all four existing card media hashes.

To use RGB input, run `qemu-system-arm.panorama-color` and
pass a binary PPM through `-global cxd90014-aif.sweep-source=/path/to/scene.ppm`.
For Wide/Left use `lv-source=sweep:-42` with the same motion,
scene, synchronization and IRQ options as the horizontal example.
The stock trial produced a 12416 × 1856 JPEG from 55 input
frames. Sampled decoded RGB differed from the PPM by a mean
absolute error of 0.803 per channel. The pinned binary SHA-256 is
`1be428ecaad552b6755c05fa03b88179eeb0b34395f24fb76ebc4978efa85445`.
With the panorama options off, the same binary passed the
371-second stock regression with zero failures, three HOT
resumes, MTP, SD reinsertion and native playback. The first
shutter input saved two JPEG/ARW pairs. Both JPEGs decoded
and both ARWs unpacked independently.

### Grayscale timer stills

With the current a5000 overlay, pass
`-global cxd90014-aif.raw-source=/path/to/scene.pgm` to
`run.sh`. The still path itself (`-M ccnr-gray`) is on by default
and is applied at machine creation; without a scene the frame is blank. Select Landscape and the two-second drive
timer in the camera menus, then half-press and fully press
the shutter. The grayscale model follows the observed
CamCore/RC and APL/VFX descriptor pairs. The stock camera
saved one JPEG/ARW pair on each of two physical-input runs,
choosing a different APL route on each run.

With CCNR and scene options off, the same binary passed
`a5k_regress.sh -n 3 -c` in 377 seconds, with three HOT
resumes, USB MTP, SD reinsertion and native playback.
Two new JPEGs decoded, both ARWs unpacked independently,
and the four original card files retained their hashes.
The verified binary SHA-256 is
`47f2d95ccd451cb2bf14d55269e178921ee4ade61c79ca7128553d56434725ae`.

The model produces luma from the supplied RAW scene and
uses neutral chroma. See
[the still development evidence](../../../docs/RE/emulator/RE_RAW_DEVELOP.md#grayscale-ccnr-during-native-still-development).

### Stock MP4 recording with modeled inputs

The Linux overlay includes an opt-in movie profile. It uses the native
recording application and MP4 writer with a modeled 48 kHz stereo
microphone and an H.264 test picture behind the headers that the firmware
prepares. On the first verified cold run, with the IDR fixture used then, the physical
Movie key started and stopped a recording. The native writer saved an
eight-second MP4 with 240 video samples and 375 audio samples. Every
decoded video frame matched the fixture, and strict FFmpeg decoding
passed for both tracks. The original stills and the two FAT32 copies
matched. The stock gallery accepted the unmodified recording and began
AVC decoding, but the panel stayed at 0:00:00. With the firmware's headers
(playback/0007) a recorded clip plays to its end and fast forward works.
Recording from live scene pixels remains open.

Use a copy of the stock NAND and a disposable FAT32 card with Movie
Audio Recording enabled. Build the packaged overlay first, set
`A5K_QEMU` to that build, and use FFmpeg on the host PATH for the
opt-in AAC encoder. From `packages/emulator`:

```sh
A5K_DET=1 A5K_LENS=ekit ./run.sh -display none -M shoot-mode=m \
    -monitor tcp:127.0.0.1:57131,server,nowait \
    -global cxd90014-vph.syshs-frame-pulse=on \
    -global cxd90014-vph.sysv-subcount=on \
    -global cxd90014-sa.avc-boot-version=on \
    -global cxd90014-sa.avc-idr-report=on \
    -global cxd90014-sa.avc-idr-sync-metadata=on \
    -global cxd90014-sa.avc-release-watermark=on \
    -global cxd90014-sa.avc-release-delay=2 \
    -global cxd90014-sa.avc-mp4-spans=on \
    -global cxd90014-sa.avc-parameter-metadata=on \
    -global cxd90014-sa.sa3-install-source-c=on \
    -global cxd90014-sa.sa3-aac-setup=on \
    -global cxd90014-sa.sa3-aac-heartbeat=on \
    -global cxd90014-sa.sa3-aac-encode=on \
    -global cxd90014-regfile.audioip-capture=on \
    -global cxd90014-spica.paired-completion=on
```

Leave `cxd90014-aif.spica-output-marker` off. It is a diagnostic option and paints a magenta band over the live view. The SD card is busy
for 10 ms after each write (`-M sd-write-us=N`). Below about 7 ms, every second MP4 recording from a still mode fails.

Send the Movie key with `sendkey r 400` once to start and again to stop.
Check native finalization and sync the guest's card before extracting the
MP4. The REC overlay can remain visible after finalization. A run that
misses native PCM admission may produce an MP4 with zero samples. Detect
this by counting decoded frames for each track. The packet trace,
successful native file, and counterexamples are documented in
[Movie recording RE](../../../docs/RE/movie/0003.%20record-dataflow-and-playback-paths.md).

For the AVCHD audio diagnostic, use the same AudioIp
capture and SA3 setup flags and enable
`-global cxd90014-sa.sa3-ac3-encode=on`. Select AVCHD
in the stock camera menu. The guest consumed native
AC-3 start and stop responses, and the guest ES ring
contained strictly decodable 48 kHz stereo frames.
Continuous, multiplexed MTS recording remains open.

### AudioIp channel 2 WAV output

Pass these additional QEMU arguments to enable the experimental
playback DMA.

```bash
-audiodev wav,id=a5k-audio,path=audioip-playback.wav,out.frequency=48000,out.channels=2,out.format=s16 \
-global cxd90014-regfile.audiodev=a5k-audio \
-global cxd90014-regfile.audioip-playback=on
```

The model feeds the WAV backend from the guest's channel-2
ring after the firmware issues mode `0x7D` and kicks the
channel. QTest checked the read cursor, ring wrap, Stop and
byte-exact 48 kHz stereo PCM output. Native gallery playback
has yet to reach the channel start in the current replay.
