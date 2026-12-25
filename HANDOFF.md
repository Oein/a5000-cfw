# HANDOFF — 2026-12-25 14:20 (UTC), custom UI on the camera, gallery rebuild, im.elf-free tests stopped

The owner asked to record the state and to stop all agents. Everything below was stopped by hand; no
agent, VM or log watcher of this session is running. `main` is pushed and holds only finished work.
Unfinished work is in local branches (not pushed, not verified). Older sections of this file are history.

## 1. What the owner wants
1. **Custom UI on the real camera**, tested together with the owner. The owner's verdict today:
   "the gallery has to be made again, it is much too slow".
2. **im.elf-free CFW**: test that every function works, by agents in the emulator (active session goal, **not
   reached**), and measure its RAM use. Saving RAM is a goal; the free part is for mods.
3. **emuNAND app**: the state must be readable at a glance, and it must show whether our UI is loaded.

## 2. Camera and card
- Session running at 14:15: emuNAND `state=UP`, resync ok, usbx up, UI up, started from the app. Telnet on.
  Access goes through `ssh mbp`, work dir `~/oein/a5k` (`cam.py`, `miniftp.py`), camera 192.168.10.181.
- App **b2e-9** is installed (stock boot, `pm install -r`, md5 `ff7eea46...`). Install script note: the chroot
  shell has no `[`; read the exports of `/init.rc` with `while read a b c; do case "$a" in export) ...`.
- The card (128 GB exFAT) holds release **858973f**: A5KUI.SO `29b989a9...`, A5KRSYNC.SO `9d9e5898...`, EMUNAND.KO
  `3d076cc1...`; all 7 MD5SUMS entries OK. Previous files: mac, `~/oein/a5k/card-backup/before-858973f`.
- **Confirmed on hardware:** `NOHOT armed ... res_vec 800523bc ssboot_stat 4`, the value that was only inferred.
- Log copy (private): `packages/data/device-evidence/card-cfw-858973f-20261225/ui-latest.txt`.
- MemFree on the camera with our UI: 2.3-2.5 MB around the gallery use, **496 kB** in the last sample.
- Last log minutes: about 18 `RETURN_TO_SHOOTING` actions between 00:22:33 and 00:22:42. Not explained yet.
- Owner checks, no result reported yet: MENU while saving; double MENU in Drive Mode; 2 s timer then MENU; video from
  the gallery and back; zoom; settings kept after power-off (last, telnet must be turned on again).

## 3. Done and on main in this session
| Commit | What |
|---|---|
| `e937e25` | a slow UI worker keeps its keys, a hung one hands the screen to stock |
| `36853c6` `677dd1a` | NOHOT compares the whole cpu_resume chain; 128 GiB acceptance matrix |
| `858973f` | gallery returns to the same item after the stock player |
| `8a3df92` | app b2e-9: Korean status screen, icon. QEMU: install, open, cancel, start to UI up. Error texts: host test only |
| `3963673` | im.elf-free handover: NAND write inhibit, ARM7 start, card start (QEMU only) |

Check of 858973f in QEMU (`packages/data/emulator-evidence/merged-release-858973f-20261225/`): MENU during save 8/8,
gallery with stock player 38/38, guard passes. Defects found: section 4.2.

## 4. Open work, in suggested order
### 4.1 Gallery rebuild (agent stopped before any code; branch `worktree-agent-a9757448c6da67c62` = main)
Measured on the camera: open a still 2.0 s (JPEG decode 1542 ms), first zoom 3.9 s after the key (same preview decoded
again), selection move 237-265 ms, zoom step with the source loaded 187-212 ms, PLAY to grid 431 ms.
Causes: reading and decoding on the UI worker; nanojpeg built `-Os -mthumb` with one global context; the whole grid is
redrawn per key. CPU: 4x Cortex-A5, vfpv4-d16, no NEON.
Design: loader thread (newest request wins, cancel between MCU rows), thumbnail first and then the sharp preview, one
decode for fit and zoom, redraw only changed cells, faster decoder, prefetch only if memory allows. Targets: key to
paint 100 ms, sharp preview 500 ms (not known to be possible). Peak memory not above the present 3.4 MB. No hardware
JPEG or SA DSP. The loader must stop before the stock player, card removal, power-off and hand-to-stock.

### 4.2 Input defects (branch `fix5-hold-keys`, WIP `0dd1d60`, not verified)
1. With Auto Review on, the first MENU after a shot is lost (5 of 8 in the release check; 2 of 8 in the agent's own run).
   The WIP moves the key queue to `key_ring.h` and changes the end of the capture hold.
2. Zoom during a save, in the gallery, goes to stock (1 of 1). Reproduction had just begun: two tries gave no zoom
   action at all, cause open.
3. An 11.5 s heartbeat gap once, at a 15 s preview decode on a busy host. The gallery rebuild should remove the cause.

### 4.3 Start progress strip (branch `worktree-agent-ac5d165cba3ff58c1`, `f84d90e` + WIP `59b0b62`)
Works in QEMU: four steps on the stock shooting screen, failure reasons, "emuNAND 준비 완료" in our UI.
**Do not put A5KBANR of the first version on the card:** it reads VPH registers every 15 ms, and a read with the
display clock stopped could hang the camera (battery pull). The WIP removes all register access and writes only the two
stock OSD buffers in DRAM. Still to prove: with the camera's own DmmConfig.bin both addresses are OSD slots for the
whole boot. Then: full flow from the app, lever off in each step, idle power save, failure strips. The stage file and
the ready notice do not need the helper and can ship without it.

### 4.4 im.elf-free CFW
**Not safe for the hardware.** Report: `docs/RE/boot/0033`, `packages/custom-firmware/docs/CARD_START.md`.
- Works in QEMU: no NAND command under injected faults, HOT entry with the ARM7 stopped, card start on 128 GiB exFAT.
  The first prototype wrote to NAND on a corrected-ECC read: never use a build older than `1a0232d`.
- **Blocker:** lever OFF hangs after the card start (15-20 s: 0/8 clean; 120 s first enrolment 0/2; 120 s re-entry
  2/3). The engine waits forever for the stop answer `0x102`. Branch `cfw-lever-off` has no code yet. Also open: no
  recovery if a core other than CPU0 hangs after the guard is up.
- Hardware probe steps A-F are only designed (0033 s11). Each needs the owner's approval.

### 4.5 im.elf-free function test (122 items) and RAM
**No item has a final PASS or FAIL; no result-A/B/C.tsv exists.** Partial raw data:
- A (63 settings): the sweep wrote 47 records. Nearly all options read back the value that was set. Look at: ISO
  option 0 and DRO/HDR 7-13 greyed; USB Connection 2 of 4 (Auto and Mass Storage refused, may be the guard's intended
  block); Airplane Mode 0 of 2. Read-back is not yet proof of the effect.
- B (39 playback and action items): screenshots and logs for about 12 items, not judged. 6 of the 9 VMs with a power-off
  result had no clean power-off within 90 s; NAND unchanged. Probably the blocker of 4.4, not proven.
- C (20 shooting, movie, power items): stills saved in most shooting modes (`c/run*.log`), Fn cells change values and HUD
  (agent's note). Movie and power items not done.
- RAM: `memprobe` (branch `cfwtest-bench`, `442a392`) and `mem/run.py` exist; **no measurement yet**. Planned
  report: docs/RE/memory/0005.
- Items that QEMU cannot judge go in their own list and never count as a pass.

## 5. Where things are
- Plan, partial results, scripts, logs, screenshots (private, 2.4 MB):
  `packages/data/emulator-evidence/stopped-20261225/` (`cfwtest/plan.tsv`, `cfwtest/{A,B,c,mem,bench}`, `fix5`, `banner`).
- Runnable bench with card and NAND images (temporary, about 950 MB):
  `/tmp/claude-1000/s/013282752193/scratchpad/cfwtest/bench/` (README.md, `mkcards.py` rebuilds the cards). Its NAND has no
  Android; for app tests use `packages/emulator/state/a5000_clean.nand`, run `pm` in the background and press half
  every 8 s, or auto power-off ends the run.
- Worktrees: `.claude/worktrees/agent-*` and `scratchpad/wt-gallery`. Merged ones can be removed after a look.
- Host limits: 12 GB RAM; six VMs at once gave a load near 10 and timing failures that were not real.

## 6. Next step
Ask the owner for the results of the checks in section 2, then do 4.1 and 4.2, rebuild A5KUI.SO, retest in QEMU and
update the card once with all UI changes together. Continue 4.4 and 4.5 in the background.

## 7. Rules that still apply
Zero brick risk; no internal flash writes; no hardware state change without an explicit instruction (a status report is
not approval); app installs only in a stock boot; never `boot_mode=1` for the new kernel's nand.ko; never force the NOHOT
check. Commit and push finished work to `origin main`; no Sony data, dumps or photos in git. Documents in English, chat
in Korean.

---

# HANDOFF — 2026-12-25 (UTC), CFW UI fixes + build-env restore

The owner asked for this handoff mid-session. This session is a batch of
custom-UI (Track B) behaviour fixes requested one by one, plus restoring the
cross-build environment. All code work was host-validated and committed; the
emulator panel validation is running as a subagent at handoff; no real-device
state was changed beyond what the owner explicitly did himself (see below).
HEAD at writing is `88b2e20` on `main`, pushed.

## Device state (owner-driven, not changed by this session)
- The camera is booted to **STOCK** (not a guarded CFW session). The owner
  switched it off and on to stock and enabled telnet/adb himself.
- The emuNAND boot launcher APK **`dev.oein.b2e`** (label "emuNAND", the
  boot2emuNAND card-launcher starter) is installed on the **stock NAND**
  (`/data/app/dev.oein.b2e-1.apk`). An earlier install attempted during a
  guarded emuNAND session reported `Success` but did **not** persist, because
  the guard emulates the whole NAND to the card image — app installs must be
  done on a stock boot. Installed via the root-chroot `pm install` recipe
  (no adb/PMCA): ftp the APK to `/data/local/tmp/`, then
  `busybox chroot /android /system/bin/sh <script>` exporting the full init.rc
  env (PATH, LD_LIBRARY_PATH, ANDROID_ROOT/DATA, BOOTCLASSPATH from
  `/android/init.rc`) then `pm install -r <apk>` → `Success`. Runbook:
  `docs/AI_DOCS/0005.REAL_DEVICE_CARD_CFW_TEST.md`.

## Four UI fixes (requested this session)
All four are in the uicore custom UI (Track B, `a5kinproc.so`).
1. **Shooting UP key → stock Sony Fn grid directly** (not our quick bar).
   DONE, committed `679701a`. Added `ShootFunc SF_STOCK_FN`
   (`systemAction(SYS_OPEN_VIEW,"view/FNMENU")`) and rebound the default
   `SK_UP` from `SF_QUICK_BAR` to `SF_STOCK_FN`. Quick bar still exists (its
   last cell is the same stock-Fn fallback; rebindable via SD `keymap.cfg`).
   Host-validated: `test/host/stock_fn_test.cpp` 12/12 PASS.
2. **Gallery still zoom stays in our UI** (no fall-through to the stock
   viewer). DONE, committed `812ea5c`. `playback.cpp` now owns digital
   zoom+pan for stills (loads the still once at up to 1280 px, `kZoomFac
   {1,2,3.5,6}`, levels 1..3, 4-way pan, T/W step, OK/BACK reset). Movies and
   panoramas still open the stock player on OK. Host-compiled clean.
3. **OSD updates immediately** (was flushed in a delayed batch). DONE,
   committed `88b2e20`. `app.cpp render(bool contentChanged)` marks the whole
   canvas dirty on a real-change render so `present()` pushes it at once;
   `present()` still shadow-compares and writes only changed pixels (the cost
   is the compare the shooting OSD already paid). Root cause was the per-row
   dirty gate in `display_rigel.cpp present()` plus `menu_cascade.cpp`
   early-returning on value-only changes (ref docs/RE/display/0005 §8.10).
   Host-validated (12 PASS).
4. **In our menu, pressing MENU again opens Sony's 3×2 tabbed menu instead of
   fully exiting.** → wanted: MENU in our menu fully closes to shooting, never
   hands over to the stock tabbed menu. **IN PROGRESS — not fixed yet.**
   Investigation so far: `menu_cascade.cpp:419` already does
   `case ACT_MENU: app.popScreen();` (our menu DOES pop on MENU), so the
   stock 3×2 appearing points to the **MENU key also leaking to the stock
   createEvent path** (which opens Sony's tabbed menu) rather than being
   consumed while our menu is up. Next: check the createEvent/InfraDial MENU
   consumption in `input_createevent.cpp` / the funcMode gate for the
   CTX_MENU context and consume MENU there (mirror the shooting-OSD DISP/MENU
   consumption). Then host-test + rebuild + emulator-validate.

## Cross-build environment restored (reusable)
- Docker had vanished from this server (orca-server, Debian 13 trixie). This
  session reinstalled it: `apt-get install -y docker.io` (26.1.5),
  `systemctl start docker`, then rebuilt the toolchain image:
  `docker build --platform=linux/amd64 -t a5k-cross
  packages/custom-binary-app/toolchain/` (Ubuntu 12.04 / GCC 4.6, 192 MB).
- **Gotcha:** on this host docker **container-root cannot write the bind mount**
  (userns mapping → "Permission denied" on the .d files). Build must run as the
  host UID:
  `docker run --rm --user "$(id -u):$(id -g)" -v "$PWD/packages/custom-binary-app":/work a5k-cross make -C /work/platform/a5000-inproc`
  (pre-clean `platform/a5000-inproc/build` as the host user first; `make clean`
  inside the container can hit the same perm error). `build.sh`'s plain
  `docker run` (as root) fails here.
- Built `a5kinproc.so` (451,783 B, contains fixes 1–3) + `a5kresync.so`.
  `readelf -V` shows **GLIBC_2.4 only** → camera-compatible (glibc 2.11.2).
  `build/` is gitignored; the binary is **not** committed.

## Emulator validation — fixes 1–3 PASS (panel-confirmed)
Validated on the emulated 640×480 panel via the **guarded card-launcher path**
(the only path where our UI renders on the emulated panel; a plain route-b
direct `a5kinject` into stock im.elf hits the known "rung-② render wall" and
does not render). Harness: pinned acc QEMU `a1c673d`, A5K_DET=1,
A5K_LENS=ekit, cloned NAND, card from `mkcard.py` bundling today's
`a5kinproc.so` (A5KUI.SO MD5 `1b2774c1…`); `LAUNCH.SH` → emuNAND up, resync ok,
usbx up, UI UP (exit 0), backend vdf-inproc. a5kinproc `logf` lands in
**`/android/a5k/ui.log`** (tmpfs), NOT the Sony klog ring, in this release
build. PNGs in `/tmp/claude-1000/s/930364036359/scratchpad/emu-validate/`.
- **Fix 1 PASS** — `shoot_after_up.png`: UP opens the stock Sony Fn grid
  (2-row tiles, "촬영 모드"), not our quick bar. Log: `osd: UP -> stock Fn
  grid -> 0`. (Visually confirmed by the main worker too.)
- **Fix 2 PASS** — `pb_still.png`→`pb_zoom_in.png`: T enlarges the still
  inside our gallery, hint "방향 이동  T 확대  W 축소  OK 원래대로  재생
  나가기"; `pb_zoom_reset.png` OK returns pixel-identical; never entered the
  stock viewer (`dispatch: PLAYBACK … stock=0`). Movie/panorama OK→stock not
  exercised (no movie on the card). Stills were pre-baked into DCIM because
  live capture stalls on this pinned binary (a known capture-pipeline limit,
  unrelated to the fix).
- **Fix 3 PASS (prompt + atomic)** — `osd_change_before.png`→
  `osd_change_after.png`: a menu value change renders on the very next frame;
  across ~25 captures every frame was complete / non-torn. Caveat: the exact
  present latency vs a pre-fix build could not be frame-stepped from black-box
  screendumps; a direct shooting-OSD value change was inconclusive only
  because SCN/Landscape locks the adjustable OSD values (not a UI bug).
Two harness env fixes were needed to run the pinned acc binary: stage
`libslirp.so.0` (LD_LIBRARY_PATH) and set `A5K_FW=packages/data/firmware`.
Cleanup done; `a5000_clean.nand` untouched; nothing committed.

## Pending / resume points
1. **Finish fix 4** (MENU-in-menu should exit, not open the stock tabbed
   menu): consume MENU in the CTX_MENU context so it never reaches stock
   createEvent; host-test; rebuild the .so; emulator-validate.
2. **Emulator validation** — fixes 1–3 PASS on the panel (above). Still to do:
   fix 4, and fix 2's movie/panorama OK→stock-player path (needs a movie on
   the card).
3. **Rebuild `a5kinproc.so` after fix 4** (same `--user` docker recipe) — note
   the current build/a5kinproc.so predates fix 4.
4. **Real-device deploy of the fixes** — awaits the owner's explicit go
   (status reports are not approval). Camera is on stock now; fastest UI test
   path on device is a fresh guarded card-CFW session (route-b direct inject
   does not render on the device panel either). Screen is watched via the mac
   HDMI capture `live.jpg`. Re-deploy a FRESH soname / reboot — a same-soname
   re-inject does not re-run the constructor (stale deploy is the usual cause
   of "fix didn't take").

## Standing constraints (unchanged)
Zero brick risk is top priority; no internal-flash writes; emuNAND guard
redirects /setting (and the whole NAND in-session) to the SD card; switch-off
= stock next boot; a camera crash needs a physical power cycle. No real-device
state change without an explicit per-step instruction. Emulator and code work
proceed freely. Commit every activity and `git push` to `origin main`
immediately (public-safe content only; Sony IP, APKs, NAND/card images, device
dumps, personal data stay in gitignored `packages/data/` or off-repo).
Repository docs in English; chat replies in Korean.

---

# HANDOFF — 2026-12-22 (UTC), wired tests and automatic entry

The owner requested a handoff after preparing the hardware test kit and
asked for automatic entry into **the full guarded emuNAND + Card CFW
session**. The wired test is a menu-navigation test. Once the session is
up, the host should operate it over USB even with Wi-Fi off. Camera state
changes and writes to a physical card require separate owner approval.
All runs in this checkpoint used QEMU or local artifact files.

## Ready and verified

- **Card CFW baseline.** The native Application List opened b2e-8 and
  launched the default guard, UI and USBX parts on 128 GiB exFAT. The
  current release saved two JPEG/ARW pairs, restored ISO on cold reentry
  and preserved guarded NAND through suspend and quit. First enrollment
  interrupted before header publication recovered on cold boot. A torn
  SD return flush was refused and recovered on a separate explicitly
  re-enrolled clone. Startup and capture evidence is in the
  [acceptance report](<docs/RE/boot/0029. card-cfw-final-acceptance-emulator.md#model-specific-iso-build-with-the-android-starter>)
  and the [verification matrix](docs/verification.md).
- **Wired menu navigation.** `7df5b00` added authenticated USBX panel
  actions. One QEMU attachment with networking disabled navigated to
  Custom Settings → Focus Assist and back. Unauthenticated input and
  confirmation on a setting or action row were refused. The remote
  frames contain the CFW drawing surface. Sony's USB view can still
  occupy the physical LCD. [Wired report](<docs/RE/usb/0002. usb-modes-in-emunand-sessions-and-channel-hardening.md#wired-cfw-menu-navigation-over-usbx>)
- **One-command hardware test.** `befa017` added guarded STATUS before
  and after the same USB session, nine frames and a matching Back frame
  check. A clone of the prepared 64 GiB exFAT image passed the walk, the
  modeled NOHOT lever shutdown and NAND digest checks. The local Linux
  host's bundled USB libraries passed the passive check. The host
  detected no Sony MTP camera at that check. [Operator guide](packages/tools/scripts/REMOTE_TEST.md)

## Local hardware kit

`~/.cache/a5k-replacement/hardware-test-kit` contains the path of the
prepared kit directory. Start with its `README.md`. It contains the b2e-8
APK, the complete exFAT card image, stock NOHOT modules, the Linux x86-64
USB host runner, QEMU evidence and `evidence/HARDWARE-RESULT.md`.
`private/wired-hardware-test-kit.tar.gz` bundles those inputs and the
USBX credential. Keep the archive and key with the test host.

On the approved host, `python3 -I host/run-wired.py --host-check`
lists Sony MTP devices. After the approved card and app have entered
a guarded session, `python3 -I host/run-wired.py` runs and records
the wired test. The normal wired navigation run requires no subsequent
camera keys. Actual device behavior remains to be measured. Before a
guarded hardware lever cycle, the separately approved stock NOHOT
probe must distinguish SS, COLD and HOT. [Stock probe](<docs/RE/boot/0026. emunand-nohot-probe-detach-timing-power-cut.md#24-operator-procedure-for-the-camera-not-run>)

## Full emuNAND automatic entry

`f27c5c3` records the boot review. The persistent settings-NAND hook
automatically loaded the custom UI on a full QEMU cold boot. The
camera's HOT and factory-snapshot (SS) resume paths skip that hook.
QEMU models a non-HOT wake as COLD. The physical bootloader can choose
SS, so NOHOT alone proves neither a full cold boot nor automatic
CFW entry. Installing the launcher APK persists the app and retains
its Application List entry point.
[Autostart assessment](<docs/RE/boot/0003. autostart-via-dmode-and-env.md#power-lever-autostart-assessment>)

The QEMU-only constructor experiment has no tracked implementation.
Its receipts and staged NAND checkpoint are under
`packages/emulator/state/recovery/card-cold-autostart.7O0O61ve/`.
The stock VM staged the constructor and the cold-start settings hook on
a disposable NAND. The next cold boot ran the constructor and kept camera
process mappings backed by `/setting`. Its automated card wait ended
early because this BusyBox has no `seq` applet. The card was present and
readable during the manual control.

With the preload still mapped, the standard launcher resolved the 64 GiB
exFAT files and checked the blank enrollment header. It then failed on
`umount /setting` with device busy, exited 1, and left the guard absent.
`stage1-owners.log` and `stage1-mount-control.log` record the outcome.
QEMU stopped, and the disposable running NAND and card clone were removed.
The separately named `preload-staged.nand` is the intentionally retained
QEMU checkpoint. The hardware kit image still provides a fresh test card.

A separately mounted writable volume for the bootstrap remains a QEMU
candidate. Check when it is mounted, whether its files survive the stock
startup, and whether `/setting` stays unpinned. Fix the polling loop to
use BusyBox shell arithmetic. Keep the launcher's unmount check and the
guard-before-UI ordering. Require a complete cold launch with a valid SD
card and stock startup with missing and invalid cards. Physical flash
deployment and ordinary power-lever autostart have no acceptance result.

---

# Previous handoff — 2026-12-22 (UTC)

The owner requested this handoff and cleared the active goal. Emulator work is
paused here. This session used disposable QEMU images only. The real camera was
untouched. At handoff there were no QEMU or Gradle processes running. The last
verified code commit is `b0eb37a`, pushed to `origin/main`. One unfinished,
uncommitted C change is described below.

The acceptance references are [README.md](README.md),
[the verification matrix](docs/verification.md), and
[the progress SVG](docs/assets/re-progress.svg). The overall estimates remain
Track B 85%, Card CFW 98%, and im.elf-free replacement 99%. These estimates and
the individual feature counts have different scopes. Full emulator acceptance
remains open. Keep real-camera experiments deferred. Use the HDD for sparse card
and NAND images and the home directory for small-file builds and SDK caches.

## Verified since the previous handoff

- **Card CFW startup and capture.** Verified 8 GiB and 32 GiB FAT32 and 128 GiB
  exFAT, in addition to the existing 64 GiB exFAT result. The fragmented 8 GiB
  FAT32 settings image was refused. At 128 GiB, native catalogue repair and
  guarded cold reentry worked. Physical New Folder and File Number Reset
  produced two new folders and restarted numbering at `_DSC0001`. See
  [Card CFW acceptance](<docs/RE/boot/0029. card-cfw-final-acceptance-emulator.md>).
- **emuNAND interruption recovery.** The 128 GiB exFAT return-flush cut left
  `A5KFLUSH` and changed only two FAT sectors. Cold launch refused without
  modifying the marked extent. Explicit re-enrollment, two decoded JPEG/ARW
  pairs, exFAT checks and NOHOT shutdown passed with matching guarded NAND.
  The synchronized first-enrollment cut left a written FAT boot sector and
  an empty header. The same card completed enrollment on cold boot and produced
  two decoded pairs. The first rehearsal had a pre-admission NAND digest
  change and is excluded from the integrity pass.
  [Interruption reports, sections 4.7–4.8](<docs/RE/boot/0026. emunand-nohot-probe-detach-timing-power-cut.md>).
- **Damaged overlay header safety.** The former launcher treated a damaged
  magic byte as a blank header and overwrote the settings image. `b0eb37a`
  limits automatic enrollment to an entirely zero eight-sector header area.
  The fixed ARM package rejected the damaged header before guard admission and
  preserved the full overlay extent, NAND and media. A blank-header control
  enrolled normally. A separate clone recovered with explicit
  `A5K_REENROLL=1` and preserved the guard-up NAND digest through suspension
  and quit. The host regression covers six cases.
  [Header fix and native refusal](<docs/RE/boot/0026. emunand-nohot-probe-detach-timing-power-cut.md#49-damaged-nonempty-header-requires-explicit-recovery>).
- **Mounted overlay write cut.** A 3 MiB scratch write on guarded 128 GiB
  exFAT was stopped at 1,024 bytes. The marker stayed clear, the cut NAND
  matched the guard-up digest, and the media manifest was identical. The
  inner FAT had one copy and its read-only checker showed the same existing
  volume-label warning as the control. Cold stock had no scratch file in
  physical `/setting`; the guarded `enroll=0` relaunch recovered the
  1,024-byte file. Two subsequent JPEG/ARW pairs were present at complete
  native sizes after suspension and the relaunch NAND digest matched through
  quit. Strict offline decoding of these two pairs and the formal report
  remain pending. Evidence is in
  `state/recovery/card-cfw-exfat-mounted-write-cut.2g2cx8/`.
- **Shooting HUD.** The replacement displays native typed temperature and
  database caution inputs in all four DISP modes. A virtual thermistor cycle
  exercised real stock and replacement warning and recovery. Typed database
  fixtures verified the model medium input, numeric statuses and six boolean
  flags. An actual catalogue fault has yet to raise the caution naturally.
  [Shooting marks](<docs/RE/display/0016. stock-shooting-marks-inventory.md>).
- **Wireless and Android.** Stock and Card CFW joined an isolated open AP
  and delivered matching decoded 1920 × 1080 JPEG pixels and JPEG scan bytes
  to a virtual TV. Both sent Stop. Delivery of a second distinct photo in
  the same session remains open. The card's AP registry flag and profile
  metadata survived cold boot, while the test SSID was missing from the
  separate Android supplicant state. Temporary RAM mounting did not restore
  the complete cold path. Built-in Application Management completed the
  round trip to shooting and the CFW menu. The preinstalled ILCE Remote
  app returned to the application list, then both paths hit the native
  ScalarDaemon disconnection timeout on exit to shooting. The stock default
  scheduler reproduced it. The current Android APK built with API 10
  compatibility checks after fixing minor API parsing in `b5551ff`. An
  ordinary package-manager trial did not confirm installation of the new APK.
  [Wireless report](<docs/RE/connectivity/0006. native-open-ap-registration-and-discovery.md>),
  [Android report](<docs/RE/menu/0016. android-application-list-and-camera-return.md>).
- **Replacement USB.** Disconnected native provider, worker and callback
  lifecycle passed. The loopback scratch case read identity and storage
  information and listed built-in objects. The stock control downloaded
  a native JPEG byte-for-byte. Guarded replacement SD return passed the
  native `0x23` transport predicate, with PTP initialization and SICD
  data/event descriptors still pending. NAND and seeded media matched.
  Protected Auto and Mass Storage export and complete attached teardown
  remain open. [USB report](<docs/RE/usb/0002. usb-modes-in-emunand-sessions-and-channel-hardening.md>).
- **Movie and imaging.** Native 60i AVCHD saved and decoded in the paired
  control. Stock 24p FH still wrote an empty clip. The default-scheduler
  comparison reproduced late delivery through the native source dispatcher
  before the codec deadline in 24p. HDR reached a populated reference
  buffer while native statistics stayed zero. Full native HDR blending,
  scene-derived still effects, flash illumination, and recovery of published
  partial movies remain open. [Movie report](<docs/RE/movie/0003. record-dataflow-and-playback-paths.md>).

## Pending and resume points

1. **Uncommitted replacement 128 GiB draft.** Only
   `packages/custom-binary-app/emunand/tools/a5kstore.c` is changed. The
   draft recognizes the existing 64 GiB and packaged 128 GiB pre-enrolled
   exFAT geometries and adds a `--layout` output to
   `exfat-fixture-nonce`. It has yet to be compiled or exercised.
   `packages/custom-firmware/scripts/continue-replacement.sh` still uses
   the 64 GiB fixture LBAs. Resume by checking the draft, wiring and validating
   the exact layout receipt, and running both known layouts and a malformed
   control. Keep the host's local-QEMU admission check, the two strict extent
   reads, safe saved USB mode, and unchanged guard-up NAND. Replacement
   128 GiB [stage and continuation](packages/custom-firmware/scripts/stage-replacement.py)
   are unverified. The old geometry is `43008 / 1222912`; the packaged
   128 GiB geometry is `44032 / 1223936`.
2. Audit and report the mounted-write replay above before deleting its
   disposable card image. Also finish recording the explicit re-enrollment
   control in `state/recovery/card-cfw-explicit-enrollment-after-header-fault.JtJvSB/`.
   Keep receipts and remove stopped disposable image copies after verification.
3. Use the matrix as the work list for the 101-item integrated comparison,
   remaining settings and interruption coverage, Guarded HOT, USB transport
   and ownership, and movie/imaging parity. Do not count fixture preflight,
   a menu opening, or a scratch-only success as a release pass.

Evidence paths above are relative to `packages/emulator/` and refer to
local workspace files. Preserve only reviewed summaries in git. A rehearsal
staged an app diagnostic under the stock guest's NAND-backed `/tmp` and
changed the disposable NAND image on quit. The clean app replay staged no
diagnostic and preserved NAND. Verify the mount table before staging into
guest RAM. Keep temporary APK and native build output on the home volume.
No Sony binaries, images, captures, packet traces or credentials belong in
this handoff or its commit.

---

# HANDOFF — 2026-12-20, second

The owner asked for this update and for a stop. No VM, build or agent of this
session is running. The real camera was not used. The goal "emuNAND + CFW
complete" is **not met yet**. Everything is committed and pushed; the last work
commit is `c209c28`. The working tree is clean. Older handoffs follow below as
history; where they differ, this section is current.

Definition of done (owner): the CFW boots, and every stock menu item works
through our UI in the emulator with the same result as stock, with the guarded
NAND unchanged.

## State in short

| Area | State |
|---|---|
| emuNAND guard | NAND equal at guard-up, suspend and quit in the two sessions that ran the check since the last handoff (ST5, ST8) |
| Shooting modes and menu pages | All 20 modes compared with stock, now with Movie A and Movie S |
| Wheel | Steps are no longer lost on our side (`156c26b`). The shown shutter can still be old for up to 30 s, on stock too: an emulator fault, see step 3 |
| Shoot Mode menu row | Opens our own mode grid (`65003f0`) |
| Hand-off rows, Smile Shutter, AVCHD thumbnails | Done (`42692a2`) |
| Marks on our shooting screen | Most of the 25 missing stock marks added (`5301a5f`). Some were seen only in the host simulator. See display/0016 §7 |
| Stills in single drive | Emulator fixed, on by default (`3a98ecb`). **Not yet tried from our UI on the CFW** |
| Gallery: open the stock player at the chosen file | Method known and tested with a probe (playback/0003). **Not in the CFW** |
| Final integrated acceptance | Not run |

## Resume here

Local paths are relative to `packages/emulator/state/recovery/` (not in git).

1. **Open the stock screens at the file chosen in our gallery.** The report is
   `docs/RE/playback/0003`. It has the call order, the structs, the index rules and
   the conditions. In short:
   - Set the position with `libmpr.so` `0x21C014` after `browserPrepare` and before the
     open. Look the manager up again for every call; a stale one crashed the guest.
   - Open movies with `openView("view/SINGLEPB")`, not `110:10` or `110:11`.
   - Compare the position once the screen is up. Within about 9 s after a capture
     the stock can override it.
   - Then update the "Limits" in menu/0013 §10.
   - Probe source and a card with two folders: `stock-focus-probe/`.
2. **Stills on the CFW.** Use `qemu.st2`, our UI and the release payload. Take one
   still in every mode and check the files and the gallery. On this build the stock side
   saved a still in 14 modes. Not tried on it: Sunset, Sweep Panorama and Movie stills,
   A, S, M and the two autos in single drive, RAW only, other sizes, a real scene,
   the flash, and the regression under host load.
3. **Stale shutter notice (`0x2014`), emulator.** The sender works only on frame
   numbers that divide by 12, and the model's 50 ms strobe drifts against the frames,
   so it misses them for about 16 s of guest time. See
   `docs/RE/emulator/RE_SUBMICRO_LINK.md` §7. A fix is written; it compiled once and
   never ran: `emu-track/vcom/slot-b-per-slot-a.patch`. That it cures the fault, and its
   1 ms delay, are guesses. To test it, from the repository root:

   ```
   git apply packages/emulator/state/recovery/emu-track/vcom/slot-b-per-slot-a.patch
   cd packages/emulator/state/recovery/emu-track/still2
   ./rebuild.sh && cp ../build/qemu-system-arm ../qemu.vc1
   ./wheel.sh $(realpath ../qemu.vc1) vc1 30 -d plugin,guest_errors -plugin $PWD/../../../../tools/liba5ktrace.so,ts=1,fn=$PWD/fn.txt,fncap=2000000,rdvaddr=0x43d87254:20
   grep -a A5KF /dev/shm/a5k-emu/still/q.log > ev/vc1.trace
   python3 -I ana.py ev/vc1.trace 120
   ./battery.sh ../qemu.vc1 vc1
   ```

   Pass: about 0 "dup" and "missing" per 120 frames (now 40 and 40), and a clean
   battery. Before committing, change the file name `RE_VCOM_CADENCE.md` in the patch's
   comment to RE_SUBMICRO_LINK §7; that file does not exist.
4. **Marks still missing:** card and error states, white balance temperature and shift,
   the rare rows 19 to 25 of display/0016. The temperature tag, SteadyShot "on", the
   scene names and the blinking counters have not been seen on the camera panel.
5. **Final acceptance** (TODO): new pinned emulator build, full regression, guarded
   CFW run with the release payload, then `STATUS.md` and the progress picture.
6. **Other open items** are in `docs/AI_DOCS/0002.TODO.md`: slow or wrong pictures of
   S28, flash, panorama cases, HDMI, the power-off stall after wake, and checks on the
   real camera. Those need an explicit go from the owner.

## Watch for

An im.elf abort was seen **once**, on entering Movie P from Superior Auto. The UI
had been replaced six times in that session. Our teardown leaked one screen plane
per replacement; that is fixed and checked. That the leak caused the abort is **not
proved**: it was not reproduced. 13 entries in a session without replacements were
fine. If it happens again, read display/0015 §6 first. Evidence: `cfw-movie-entry-abort/`.
The guest looks frozen, but the kernel log in memory has the reason:
`memsave 0x40380000 0x200000 "FILE"` in the QEMU monitor.

## Run a session

From the repository root. `W=packages/emulator/state/recovery/part2c-menu-walk`.

- CFW: `A5K_EMU=qemu.st2 bash $W/up.sh NAME [debug]`. Stock: `up-stock.sh NAME`. Wait for
  `UP_DONE` before any key. My sessions used `qemu.mg12`; the walk pair has not
  been run on `st2` yet.
- Ports: stock 57811 monitor, 57812 shell; CFW 57821 and 57822.
- Keys: `$W/walk.py stock|cfw TOKENS`. `m` menu, `ret` center, `delete` the ? key,
  `t` and `w` zoom. `.NAME` saves the frame. End with `bash $W/off-check.sh NAME`.
- Replace the UI in a running session: `bash $W/swap-ui.sh NAME build-debug`. The panel
  keeps the stock picture until you press MENU a few times. `walk.py` right after a
  swap can miss keys.
- AVCHD clips: set `A5K_AVCHD=IMAGE` for `up.sh`. Nine clips:
  `avin-thumbnail/nine-clips.img.zst` (decompress first).
- Autofocus, iris and metering work with `-global a5k-lens.autofocus=on
  -global cxd90014-opd.live-metering=80 -global a5k-lens.aperture=350
  -global a5k-lens.focal-length=16` in `cfw/extra-args` and `stock/extra-args`. They are
  not set now.
- Zoom needs Quality Fine or Standard; with RAW the camera refuses it.
- Debug channel (debug build): write a command to `/android/a5k/dbgcmd`, read
  `/android/a5k/dbgout`. `mi MODEL SEL PID...` reads model values, `apply KEY OPT` sets a
  menu value, `menu KEY` shows one. `$W/tools/mi.sh` and `mk.py` (picture sheets)
  wrap this.
- `/dev/shm/a5k-walk` is lost at a reboot. See "Rebuild the walk pair" below.

## Binaries

| File | What it is |
|---|---|
| `emu-track/qemu.st2` (sha256 `e9ad987a...`) | the committed emulator overlay (`3a98ecb`). One regression run: 0 failed checks. 40 of 40 stills in P single |
| `emu-track/qemu.mg12` (sha256 `a48e4479...`) | the overlay before the still fix |
| `a5kinproc.so` md5 `a1dbe96f...`, `a5kresync.so` md5 `4049e3b9...` | CFW release payload of `5301a5f`. The release build itself was not run; its debug twin was |

## Clean up when the work is finished

`emu-track/`: `play/`, `mp4play/`, `movmode/`, `scnstill/`, `still2/`, `qemu.st1`, `qemu.mg11`.
Also `/dev/shm/a5k-emu`, `/dev/shm/a5k-walk` and the decompile output on windev under
`C:\a5000`. `/` has about 159 GB free.

---

# Previous handoff — 2026-12-20, first

The owner asked for this update and for a stop. No VM, build or agent of this
session is running. The real camera was not used. The goal "emuNAND + CFW
complete" is **not met yet**. Everything is committed and pushed up to
`9dc3737`, except the emulator patch named in step 2. Older handoffs follow
below as history; where they differ, this section is current.

Definition of done (owner): the CFW boots, and every stock menu item works
through our UI in the emulator with the same result as stock, with the guarded
NAND unchanged.

## State in short

| Area | State |
|---|---|
| emuNAND guard | NAND equal at guard-up, suspend and quit in the four guarded sessions of 2026-12-20 that ran the check (SR1, MM2, MM3, MM4) |
| Shooting mode from our own grid | Done. All 20 modes. Stored bytes compared with stock: equal for all scenes, M and Movie M; earlier runs cover the rest (menu/0015) |
| Menu pages per mode | Greys and values equal stock in every mode except Movie A and Movie S, which were not compared (menu/0012) |
| Movies | MP4 and AVCHD record and play. Six MP4 recordings in one CFW session were complete, two of them with Audio Recording Off. The clips hold a test picture, not the live view |
| Metered Manual (M.M.) | New in `9dc3737`. Blinks at the limits as on stock; values between were compared by shutter sweep (display/0008 §1.4) |
| **Shutter value on our screen** | **Open fault, CFW only.** See step 1 |
| Stills in single drive | The committed emulator never finishes them, so Portrait and most scenes save nothing, on stock too. Patch written, not merged. See step 2 |
| Final integrated acceptance on a new pinned emulator build | Not run |

## Resume here

Local paths are relative to `packages/emulator/state/recovery/` (not in git).

1. **Shutter value stays old (CFW).** In M, turn the wheel: the shown shutter
   often freezes, sometimes for more than 20 steps, then jumps to the right
   value. Stock followed 120 of 120 steps driven in parallel.
   - The engine takes the steps. The M.M. value moves, and the next update is right.
   - Our screen reads `0x1B8`/`0x1B9` of camera model group 53. Only
     `sub_3BAB70` in libObj writes that copy at run time, on message `0x3100853D`.
     The chain before it is NID `0x2008` → `sub_84E758` → model action `sub_3CA098`.
   - Not known: where the message is lost with our UI running, and whether
     older builds do it too. First test the build before `9dc3737`, then one
     with fewer model reads. The UI log `/android/a5k/ui.log` shows
     `shift axis=0 timeout` for each missed step.
   - Repeat it with `part2c-menu-walk/tools/sw.py TAG ROUNDS`, which turns the
     wheel on both VMs and writes a sheet. Put both sides in M first.
2. **Merge the single-drive still patch.** `emu-track/scene-stills.patch` applies
   to `9dc3737`'s tree; the report is `docs/RE/emulator/RE_SCENE_MODE_STILLS.md`.
   Before merging, explain:
   - one of 40 stills that was not on the card after 60 s (build `s3`);
   - two failed checks in the one regression run of build `s4`: power-save time
     unreadable at 238 s, shell dead at 568 s;
   - a white block in the live view of `s4`. Check whether `qemu.mg12` has it.

   Binary: `emu-track/scnstill/qemu.s4`. Logs: `emu-track/scnstill/ev/`.
   After merging: rebuild, take a still in every mode from our UI on the CFW.
3. **Compare Movie A and Movie S menu pages**, half-step M.M. values, and M with
   ISO Auto. None of these were tried.
4. **Final acceptance** (TODO): new pinned emulator build, full regression,
   guarded CFW run with the release payload, then `STATUS.md` and the progress
   picture.
5. **Other open items** are in `docs/AI_DOCS/0002.TODO.md`. Main ones: the menu row
   "Shoot Mode" still opens the stock dial; AVCHD thumbnails in our gallery;
   the slow or wrong pictures of S28; spot sizes and Wide in 3:2 against stock;
   HDMI; a check of our screen plane during recording on the real camera.

## Run a session

From the repository root. `W=packages/emulator/state/recovery/part2c-menu-walk`.

- CFW: `A5K_EMU=qemu.mg12 bash $W/up.sh NAME`. Stock: `up-stock.sh NAME`. Wait for
  `UP_DONE` before any key. After quitting a VM wait a few seconds, or the port
  is still in use.
- Ports: stock 57811 monitor, 57812 shell; CFW 57821 and 57822.
- Keys: `$W/walk.py stock|cfw TOKENS`. `r` (movie) and the shutter `shift-s` go
  through `packages/emulator/tools/mon.py`. `o` is the power lever and ends the
  guarded session. One wheel step is `sendkey shift-bracket_left 120` (or `_right`).
- End with `bash $W/off-check.sh NAME`. It switches off, quits and prints the three
  NAND hashes. They must be equal.
- A changeable metering: `qom-set /machine/unattached/device[47] x-live-metering 100`.
  Without it the metering stays at its limit. For a scene, add
  `-global cxd90014-aif.lv-source=file:PATH.pgm` to `cfw/extra-args` and
  `stock/extra-args`, and take it out afterwards.
- `/dev/shm/a5k-walk` is lost at a reboot. The steps to rebuild it are under "Rebuild the
  walk pair" below.
- Scripts of this session are in `$W/tools/` (`mm.py` picture sheets, `bk2.py`
  Backup steps, `mt.py`, `rv.py`, `sw.py` wheel sweeps). They write into that
  folder. They need Python with Pillow, which `recovery/venv` does not have, and
  `lk.sh` expects it in `tools/venv`.

## Binaries

| File | What it is |
|---|---|
| `emu-track/qemu.mg12` (sha256 `a48e4479...`) | the committed emulator overlay (`c072f42`) |
| `emu-track/scnstill/qemu.s4` (sha256 `464ae5b7...`) | private build with the still patch; it has the `sd-write-us` option |
| `emu-track/qemu.mg11`, `qemu.sgv1` | older; `sgv1` is still the default in `up.sh` |
| `a5kinproc.so` md5 `fdc3e849...`, `a5kresync.so` md5 `4049e3b9...` | CFW payload of `9dc3737` |

Rebuild the emulator with `emu-track/rebuild.sh`. It copies only the overlay. A change in
`patches/qemu-v10.1.0-sony-a5000.patch` must be applied to `emu-track/source` by hand.

## Clean up when the work is finished

`emu-track/play/`, `emu-track/mp4play/`, `emu-track/movmode/`,
`emu-track/scnstill/` (source, s28, ev), `qemu.mg11`, `/dev/shm/a5k-emu`, and the
decompile output on windev under `C:\a5000`. `/` has 168 GB free (60 % used).

---

# Previous handoff — 2026-12-19

The owner asked for this update and for a stop. No VM, build or agent of this
session is running. The real camera was not used. The goal "emuNAND + CFW
complete" is **not met yet**. Older handoffs follow below as history; where they
differ, this section is current.

Definition of done (owner): the CFW boots, and every stock menu item works
through our UI in the emulator with the same result as stock, with the guarded
NAND unchanged.

## State in short

| Area | State |
|---|---|
| Integrated 101-row menu walk, guarded CFW against stock | Every row has a result (boot/0029). S85 is greyed on both sides on battery. S88 and S93 are refused by design in a card session, with a reason on screen |
| emuNAND guard | NAND unchanged in the audited sessions, including Setting Reset (S101) |
| Half press sometimes ignored | Fixed. It was an emulator fault |
| Stall at power-off after wake | Timing margin improved. The stall is not proved gone |
| Flash capture | Open. Stops before the main exposure |
| S41/S42 peaking level and colour | Register sweep not run |
| Final guarded CFW run on the new emulator binary | Not run |

## Committed and pushed since the previous handoff

- `41be9cc`: a half press closes every CFW screen.
- `682a307`: the CFW volume is correct after a cold boot (it showed 0, stock 1),
  and Setting Reset is allowed in a card session.
- `ef1a906`: stock Initialize compared with the guarded CFW. After the restart
  33 of 16033 properties differ. Among menu settings these are S88 and the
  shooting mode, which the emulator option `shoot-mode=p` forces. Stock then
  asks for area, date and time; the CFW does not ask and keeps them.
- `dca1930`: shutter interrupts are edge-latched in the GPIO and GIC models.
  Before: 3 of 58 half presses lost. After: 100 of 100 worked. See
  `docs/RE/emulator/RE_ENGINE_TICK.md` §12.6.
- `028c1a5`: the lens model answers 350 us after P5.4 falls, and an overdue
  one-shot timer match is taken before the guest reads it. The least time from
  the tail callback to the next step rose from 88 us to 290 us. The old build
  did not stall in 55 power-offs, so the runs do not prove a fix. The 350 us
  value is a hypothesis. See `docs/RE/emulator/RE_LENS_EMOUNT.md`.

The three-wake regression with capture passed with 0 failed checks on
`emu-track/qemu.s1edge`. That binary also contains the uncommitted options
below. The committed tree alone has not been built and tested.

## Uncommitted work in the tree

Left by the stopped agents. Both options are off by default. A backup is in
`part2c-menu-walk/agents-uncommitted.patch` and `cxd90014_ycc.h`.

1. `-M yc-codec=on`: colour live view and movie layer. Files:
   `cxd90014_vph.c`, `cxd90014_aif.c`, `cxd90014_ycc.h` (new), part of
   `sony_a5000.c`, `RE_LIVEVIEW_IMAGE.md` and `docs/RE/emulator/README.md`.
   Logs and images in recovery agree with the doc for the bars, PPM and
   option-off runs. The compressed bit layout is ours, not Sony's. This looks
   ready for a last review and a commit.
2. `-M flash-prefire=on`: the flash exchange, in the rest of the
   `sony_a5000.c` diff. A capture with the head up does not complete with it.
3. `docs/RE/playback/0001` and its README: one run of a private build in which
   a stop acknowledgement ended the clip normally. Ready for review and commit.

## Resume here

Paths are relative to `packages/emulator/state/recovery/`.

1. **Flash.** The exchange 0, 1, 6, 7, 9, 8, 2, 10 runs in full and all ten
   prefire steps pass. The completion step `0x4385C1A4` waits for `0x82` of
   event flag `0x16`; `0x80` arrives and `0x2` does not. Find the function that
   returns to `0x43A3DC6F`, and the hardware event that calls it. Decompiling at
   that address only gave an empty stub, so start from the real function entry
   before it. Repeat with
   `bash flash.sh TAG on "$PWD/qemu.s1edge"` from `emu-track/`; give the binary
   as an absolute path. Details: last section of `docs/RE/flash/0002`.
2. **Commit** items 1 and 3 above, separately. Commit item 2 only with its
   limit stated.
3. **S41/S42.** `s41-s42-peaking-sweep/` has `boot.sh`, `open.sh`, `step.sh`
   and `regdiff.py`, card and NAND. Compare with the table in
   `docs/RE/backup/0004`: `F3445150` bit 0 enables; `F3445118` High `0001003A`,
   Mid `00010038`, Low `00010036`; `F3445148` Red `515AF000`, Yellow
   `D2109200`, White `EB808000`.
4. **Docs.** `docs/RE/menu/0012` rows S80 (available whenever the browser has
   images), S95 and S101; `docs/AI_DOCS/0002.TODO.md` (shutter item, power-off
   stall, flash, walk status); `packages/custom-binary-app/STATUS.md`; READMEs.
5. **Deeper open items.** S28 crop, S54 AF behaviour, S70/S85 AVCHD, S80 volume
   during movie playback, S10 flash exposure, more panorama cases.
6. **Final guarded CFW run** with the release payload on the new emulator
   binary, then clean up.

## Rebuild the walk pair

The host rebooted, so `/dev/shm/a5k-walk` and `/dev/shm/a5k-emu` are gone. The
evidence on disk is intact. From the repository root:

```sh
R=packages/emulator/state/recovery; V=/dev/shm/a5k-walk; mkdir -p $V/{stock,cfw}
zstd -d $R/sweep-motion-model/run.nand.zst -o $V/stock/run.nand   # sha256 7e4c1ff2...
cp $V/stock/run.nand $V/cfw/run.nand
cp --sparse=always $R/sweep-motion-model/card.img $V/stock/card.img
python3 $R/part2c-menu-walk/provision-cfw.py
python3 $R/part2c-menu-walk/card2.py   # needs MP_ROOT/101ANV01 on the card
```

`card2.py` fails on a fresh card until the camera has created `101ANV01`. The
fresh card already holds the current UI build, so it is only needed after that.
This gives a fresh pair, not the settings of the lost one. Boot with `boot.sh
stock` or `boot.sh cfw`; `A5K_QEMU` selects the binary. Then use `ready.sh`,
`guard.sh NAME`, `walk.py` and `close.sh SIDE NAME`. Use the same NAME for
guard and close. Run one walk VM at a time.

## Binaries and tools

- Emulator: `emu-track/qemu.s1edge`, sha256 `bbb110a7...`. Rebuild with
  `emu-track/rebuild.sh`. The default pinned binary is still
  `packages/emulator/qemu/build-linux-acc/qemu-system-arm.b5663e8`, without
  these fixes.
- CFW payload: `a5kinproc.so` md5 `516a2228...`, `a5kresync.so` md5 `587c5d19...`.
- Helpers copied out of the scratchpad: `emu-track/tools/` (`dec.py` decompile,
  `bl.py` callers, `raw.py` flag setters, `lit.py` screen check). `flash.sh` and
  `porun.sh` still call the scratchpad copy of `lit.py`. `part2c-menu-walk/RESUME.md`
  is older than this file.

## Clean up when the work is finished

`s41-s42-peaking-sweep/{card.img,run.nand}`, `canonical-Dec18-final/a5k_regress.*`
and the session scratchpad. `/` has 50 GB free (88 % used).

---

# Previous handoff — 2026-12-18

## Owner-requested stop

All work on the hardware-free goal is paused. The root and both RE agents stopped
their experiments and closed their QEMU sessions. No real camera was used. Changes
remain in the local working tree. Update this handoff only when the owner asks.

## Verified since December 17

- **emuNAND and CFW.** The five guarded sessions, negative/recovery cases,
  64-row settings sweep and 10 JPEG/ARW capture pairs passed. The guarded
  tests compare NAND from guard-up to native suspend and QEMU exit, and
  separately check the clean SD overlay, FAT32 mirrors and original media.
  The complete 101-item stock/guarded behavior walk remains open. The
  historical 99/101 tally includes availability checks.
- **Core emulator.** The clean v10.1.0 overlay build passed the 381-second
  stock suite with no failures, three HOT wakes, MTP, SD reinsertion and
  two decoded JPEG/ARW pairs. Shutter, Auto Review in both aspect ratios
  and AudioIp QTests passed. Evidence is in `canonical-Dec18-review/`.
- **S35 Zebra.** Stock programs LCD MMIO `F3445120` to `0010F7DF` at
  100 and `0010FFE9` at 100+. Off clears bit 20. The packaged optional
  `cxd90014-vph.x-zebra-preview=on` rendered the configured luma window in
  native and guarded shooting, and cleared on Off after guarded cold
  recall. Stripe geometry and darkness are synthetic. NAND, overlay,
  original media and FAT checks passed. See `s35-zebra-panel-stock/`,
  `s35-zebra-render/` and `s35-zebra-guard-preview/`.
- **S23/S37 Focus Magnifier.** Stock ×1.0 selection view timed out at
  both 2 and 5 seconds. The guarded baseline expired and returned to
  its CFW menu, whereas stock returned to shooting. The tested group
  184 return fix now returns to the CFW shooting HUD. Exact ARM payload
  `b9f0986b837f26384a4ee5b6dcda6beb860bf4ad3b828bd2935ed0b453efb200`
  cold-restored 5 seconds from the SD overlay with `enroll=0`. The
  native view timed out without further input, the CFW screen stack
  returned from 2 to 1, and MENU opened normally afterward. Native
  shutdown, NAND, overlay and media checks passed. Focus-ring trigger
  and actual magnified crop/pan pixels remain open. See
  `s37-magnifier-stock/` and `s37-magnifier-guard/`.
- **S47–S53 shooting and controls.** Release w/o Lens blocked capture
  while disabled and saved two decodable pairs per side while enabled.
  Both stock and guard held 25 s with half-press AEL On during the
  controlled 99-cell OPD change, then moved to 6 s on release. With
  Off, they changed during the hold. The controlled OPD input is
  isolated from the packaged model. The emulated hinge drove the
  native three-second portrait timer and saved a pair on both paths.
  S50 auto extraction Off and S51 native face list were matched.
  S52 corrected five native shooting-key assignments while preserving
  explicit SD CFW overrides. S53 verified the native still-mode
  movie-button refusal. S55 confirmed all three lens-compensation
  settings and cold recall. See boot/0029 for individual evidence.
- **Wireless.** S56 selection, check and clear were pixel-identical
  after the guarded test card ran native image DB repair. No transfer
  was initiated. S60 On matched physical stock/guarded settings,
  native-suspend persistence at `014D0000`, and guarded cold recall.
  CFW now shows its own airplane glyph on live On and clears it on Off.
  The separate glyph candidate's final Off shutdown stalled at C07.
  Its NAND and media passed after host quit, and its previous On
  overlay remained, so that run proves live Off only. See
  `part2c-s56-imaged-handoff/` and `part2c-s60-airplane-physical/`.
- **Imaging.** Scene-driven Standard/Right, Wide/Left and Up/Standard
  panorama cases saved decodable files. Guarded Standard/Right and Up
  matched the verified stock pixels, and Up survived guarded cold
  recall. A separate stock Wide/Left color fixture passed. Additional
  direction/size pairs, guarded color, actual subject crop, flash
  exposure and full scene-driven AF/AE remain open. The user-supplied
  ARWs were used read-only for format and geometry checks.
- **Movie playback.** The repaired natural-stop experiment retired 180
  AVC frames and 285 genuine AAC units. The ARM Stop target was 307,507
  frames, the AudioIp output was 307,504, and the final 20,464 were a
  repeat after 287,040 contiguous decoded frames. No diagnostic 0x66
  response was supplied. Initial video and AAC PTS matched and the
  nominal end measured 360 ticks, while the native Stop calculation
  used 384 ticks including the known +2 format adjustment. The
  correctly decoded 1440×1080 Y/C reaches the native path, but its
  panel descriptor selects luma only. A color still verified packed
  CbYCrY scanout. Playback color, natural exit and early MENU exit
  remain open. See `s80-native-gallery-native-stop-target-reservations/`
  and docs/RE/playback/0001.

## Resume points

All experiment paths below are relative to `packages/emulator/state/recovery/`.

- **S63 Edit Device Name.** Stock changed `ILCE-5000` to
  `ILCE-5000a` with physical keys and retained it on a fresh boot.
  Keyboard Confirm left the 21-byte `013E0000` unchanged until parent
  Confirm wrote the suffix. The guarded VM was stopped before editing
  the name. The resumable pair in `part2c-s63-device-name/cfw/` is
  intentionally retained. Its guard-up NAND, both FAT32 copies and
  four originals passed the post-quit audit. Resume with the same card,
  expect `enroll=0`, verify the default field, and use the guarded
  warm and cold scripts to finish the physical twin. The experiment
  has no external network or peer.
- **S41/S42 Peaking.** The root collected the read-only Low/Red stock
  settings and LCD register baseline in `s41-s42-peaking-panel-stock/`.
  Both values read `01`. No peaking change or overlay renderer was
  tested. The VM was quit on request, FAT and originals passed and the
  raw clones were removed. Use the saved seed hashes and boot script
  to reproduce the fixture if resumed.
- **Movie Stop timing.** In
  `s80-native-gallery-native-stop-target-reservations/`, use the staged
  `next-video-eos-clock.{fn,txt}` to compare native queue put/retire with
  the video-count epoch. Keep reservation callbacks `438AD7D8` and
  `43A9E9DE` enabled. Omitting them causes an instrumentation-induced
  one-frame failure and cannot be used as the firmware EOS control.
- **Remaining acceptance.** Start with
  `docs/AI_DOCS/0002.TODO.md` and
  `docs/RE/boot/0029. card-cfw-final-acceptance-emulator.md`.
  The English and Korean README and `docs/assets/re-progress.svg`
  reflect the current evidence.

## Storage and shutdown

Finished disposable inputs were removed after verification. Thirteen
older root NAND clones and one playback NAND clone were compressed in
place as adjacent `.zst` archives after checking the SHA-256 of the
decompressed stream. The root manifests are `fdt-archived-clones.sha256`
and `archived-nand.sha256` in recovery. Restore a writable copy with
`zstd -d -o ORIGINAL ORIGINAL.zst`. These archives reclaimed roughly
4.9 GiB. The S63 guarded card and NAND pair is retained for resume.

## Historical handoff for December 17

## Shutdown checkpoint

The owner requested this update and asked to end the session. The emulator
and firmware RE agents supplied their checkpoints and ended their turns.
The S77, panorama twin and Single-drive experiment VMs were shut down.
Their monitor and guest ports were closed. No real camera was used.
This session's working-tree changes remain local. The active project
goal remains incomplete. Update this handoff only when the owner asks.

### Verified on December 17

- **CFW and emuNAND.** S84 now offers 10 seconds. Physical-key stock
  and guarded CFW trials stored `0x01070030 = 0A000000`, reached automatic
  suspend and preserved the guard-up NAND hash. A second boot through
  the default launcher restored the timer after UI and USBX startup.
  S97 Date → Standard matched the settings change and clean overlay.
  S10, S16, S19 and S97 have stricter saved-evidence checks through
  `packages/emulator/tools/compare-menu-backup.py`.
- **Playback.** S69 Folder View bulk Delete removed both JPEG/ARW pairs
  in `10161217` and preserved both pairs in `100MSDCF` on stock and CFW.
  S77 Folder View Protect showed byte-identical native confirmations.
  Only the four target files changed FAT attribute `0x20 → 0x21`.
  All eight media hashes and guarded NAND were unchanged. Both cold
  boots regained normal `DCIM` access after SD mount and retained the
  protection. No Cancel All operation was applied before shutdown.
- **Display.** The integrated QEMU `0ac42a8` candidate verified S76 4K
  HDMI and internal LCD recovery on stock and guarded CFW, plus a
  three-HOT-wake stock capture and playback regression with zero failed
  checks. The outer export still predates this integrated QEMU build.
- **Panorama.** The isolated candidate combines `d380293`, unit-0
  frame timing, the JPEG estimate fix and the known VFX IRQ wiring.
  Stock reached `7492/7492` and `0xF000`, ran the native SA2 stitch
  program and completed JPEG sort. The first stock file decoded fully at
  8192×1856. The separate stock twin key-selected Wide/Left and
  reselected Standard/Right before saving another panorama. The JPEG
  model generates synthetic pixels. Actual stitched pixel fidelity and
  guarded CFW settings and capture parity remain open.
- **Single-drive stills and S28.** Portrait and mirror inputs produce
  different native face coordinates. The gray control stays empty.
  The attribute callback still times out. The isolated Single diagnostic
  populates the CamCore DDR atlas and native center crop into IRAM.
  Its opt-in F385 identity model forwarded three 24×3064 jobs of
  147,072 bytes through VFX into the diagnostic SPICA input. Each native
  IRQ74 cleared status at `0xF3850610` and advanced to a 72-pixel
  request. The paired control stopped at the first request. Neither
  produced a JPEG. Native F385 transform, SPICA output and crop save
  remain open.

### Resume from these checkpoints

All paths below are under `packages/emulator/state/recovery/`.

- **S77 cold cancellation** — `s77-protect-twin.pf2Jpk/`. The protected
  stock and CFW card and NAND clones are retained. `twin-media.txt`
  verifies protection and `{stock,cfw}/handoff-media.txt` matches the
  protected inventory after stopping the cold boots. Restart using
  `{stock,cfw}/boot.sh` and `begin-cancel.sh`. Wait for the normal SD
  mount. Verify CFW guard UP before taking the new NAND baseline.
  Select folder `10161217`, compare native Cancel All in This Folder,
  verify FAT attributes return to `0x20`, all eight hashes match and
  guarded NAND stays byte-identical. Ports 56967/56968 and 56989/56990
  are free. Date-wide Delete and Protect still need a multi-date twin.
- **Guarded panorama twin** — `sweep-guarded-twin.uXrVFZ/`. Stock
  Backup traces are `stock/{before,wide,wide-left,restored}.bk`.
  Size `0x0107010C` was `00 → 01 → 00` and Direction
  `0x0107010A` was `01 → 00 → 01`. The stock saved file is under
  `stock/media/`. The CFW VM stopped before the launcher, so there is
  no guard-up baseline or CFW verdict. Its writable clones are retained.
  Use `enter.py`, `capture.py`, `cfw/launch.sh` and `snapshot.sh`.
  The card is configured for MTP, and the CFW settings overlay is still
  awaiting enrollment. Reproduce settings with physical keys, restore
  Standard/Right for the same motion fixture, then compare the saved
  file, both Backup IDs and guard-up NAND. Ports 57051/57052 are free.
  `sweep-vfx-wired.65Y1Hq/decoded-media/_DSC6488.JPG` is the original
  verified stock output. `qemu-integrated-estimate.mEgXAY/` has the
  estimator port to `0ac42a8` with a compile check only.
- **Single-drive RE** — `s28-single-stream/f385-identity-model/` has
  the isolated model. The paired evidence is under
  `s28-single-stream/f385-identity-on/` and `f385-identity-off/`.
  Next native F385 input is `0x401D8000`, width 72, with F380
  0x90 bytes per row and SPICA input 0x6BB80 bytes. Extend transport
  only after matching the new descriptors. The identity model's digest
  is from the diagnostic sink. Independent guest-memory comparison
  was unfinished. Disposable firmware-run card and NAND clones were
  removed. Ports 57509–57514 are free.
- The definition of done still requires the 101-item guarded menu
  twin-walk, functional emulator behavior and the unresolved imaging
  paths. See `docs/AI_DOCS/0002.TODO.md` and `docs/RE/boot/0029`.
  The two READMEs and the progress SVG reflect the current stock panorama
  and CFW status.

## Historical handoff through December 16

**Recovery storage.** Finished experiment NAND clones may be stored next to their logs as `run.nand.zst`. Restore a writable copy with `zstd -d -o run.nand run.nand.zst` from that experiment directory. The cleanup verifies the decompressed stream byte-for-byte before removing the raw clone.

Session handoff for the a5000 card-CFW / emuNAND / emulator work. Read `CLAUDE.md` first. This handoff covers the 2026-12-13 to 2026-12-15 session and the 2026-12-16 follow-up verification.

## Follow-up verification

- The isolated HOT wake guard build `2e2672f` completed 30 resumes, restored the five-minute timeout and passed MTP, SD, capture, playback and the final shell check. The earlier harness reported two boot and timing failures. The updated harness completed the full three-wake capture regression with zero failed checks. A separate inner branch `eng-display-wake-ac` at `ab6a319` combines the guard and AC power model with the verified Image Index and HDMI changes. It passed the full 30-wake capture regression with zero failed checks, including MTP, SD reinsertion, JPEG and ARW capture, playback and the final shell check. The tested binary is available as `build-linux-acc/qemu-system-arm.ab6a319`. The direct stock thumbnail repeat passed all eight reference comparisons and ten resize jobs. The full settled 4K HDMI frame and DMA buffer matched the earlier display build byte for byte. See `docs/RE/emulator/RE_EMULATOR_FIDELITY.md` §19.3.
- S85 Demo Mode becomes available on both paths when slot A reports AC power. On the local `48cdf5d` machine model, stock and CFW physical keys changed group 135 from 1 (Off) to 0 (On) and live Backup `0x0107003D` from `00` to `03`. Both cold reads verified byte `03` after lever-off. The CFW persistence repeat used the same apply handler through the debug channel after the key trial committed Off. The separate key comparison verified Off to On on both sides.
- S28 Auto Object Framing is inhibited by the native `@M096` response for feature `0x3F6`. A read-only selector-2 query on stock returned three active factors, `0x9A4`, `0x9CA`, and `0xA35`. All three were set by the same exclusion-engine state writer. Fine JPEG and Single drive each cleared one factor. AF-S cleared the last factor and enabled the stock row. A paired Auto-to-Off key trial matched group 33 and Backup `0x0107095F`. Automatic cropping during capture remains open. See `docs/RE/menu/0012`.

- G3 stock OSD measurement is complete on the pinned emulator. Shooting, tabbed menu, playback, capture samples, S57 search, S58 access-point error, and the Delete selector all used the same two OSD slots. See `docs/RE/display/0013` §7.
- `45961f6` contains the working-tree batch from §5. Both ARM builds passed. The 15 host menu screenshots were byte-identical to the pre-change build. Six fresh injections on the pinned QEMU passed the M1 and M2 input checks, with no leaks and a worst measured heartbeat gap of 3.312 s. The later 24-injection stress run passed in one pinned VM and one `im.elf` process with zero input leaks (`16c0c2c`).
- `cae6d1f` makes the regression harness use the kit lens by default for `-c`. The exact pinned QEMU passed the full three-wake capture regression, including MTP, SD removal and reinsertion, new JPEG and ARW files, playback, and a final shell check. See `docs/RE/emulator/RE_EMULATOR_FIDELITY.md` §19.3.
- `ebf60ef` returns to shooting after a completed S57/S58 stock hand-off. Both items passed five focused patched twin runs on the pinned emulator, including return to shooting and reopening the custom menu. See §4 for the remaining full menu repeat. See `docs/RE/menu/0013` §9.
- The standalone AE/AF WIP commit `6a37955` builds from a separate checkout. A later isolated run populated only the OPD count and sum records and moved the stock P-mode OSD from 30 s to 1/4000 s. The aperture stayed at F1.0. AF-S reached start and release messages without a focus-drive block or an AF peak. See `docs/RE/emulator/RE_EMULATOR_FIDELITY.md` §20.
- The latest standalone acceptance rerun recorded the half-press, the stock `ExitCompleted` broadcast, and `/proc/a5k_emunand` reporting UP before the NAND snapshot. Launcher exit 0 and the CFW aspect and quality changes passed. The later five-session acceptance and final stock cold reload both passed (`docs/RE/boot/0029`).
- The pinned QEMU completed 10 auto-power-off and wake cycles in one boot, followed by still capture and playback. The subsequent MOVIE attempt showed the REC indicator without an advancing timer or a video file. See `docs/RE/emulator/RE_EMULATOR_FIDELITY.md` and `docs/RE/movie/0003`.
- A later integrated trial captured six JPEGs and displayed their thumbnails in the CFW gallery. All six decoded from the SD image. The runner stopped because it expected the stock playback path. The next run accepts either playback path with separate positive checks and still requires five cold sessions. See `docs/RE/boot/0029`.
- The extended single-VM input trial passed eight cycles before an inconclusive PID comparison on the ninth. A retry captures process and kernel diagnostics if the identity check fails. `f55b71d` and `01dcda9` add teardown cleanup for the debug worker, canvas, and gallery index. Runtime validation of the cleanup is pending. See `docs/RE/input/0004`.
- The pinned integrated run on `01dcda9` passed two guarded sessions with lever shutdown. A third cold boot restored the previous card settings and saw all 12 remaining JPEGs. The scripted quality input then wrapped from Standard to RAW and the three shutter presses produced no new JPEGs. The five-session gate remains open. The revised runner alternates Fine and Standard, validates the JPEG grade before capture, and saves the SD and NAND checkpoints after each passing session. See `docs/RE/boot/0029`.
- The older debug reinjection retry passed 12 cycles in the same `im.elf`. The guest shell stopped responding during cycle 13 while HMP remained reachable. The `01dcda9` cleanup build then passed 24/24 in one pinned VM and one `im.elf` process, with no input leaks. Every teardown returned to 159 threads. Library mappings remained and reached 96 at cycle 24. See `docs/RE/input/0004`.

- Pinned acceptance Part 2A passed five guarded sessions and the
  final cold-boot continuity check. The fifth session passed on retry
  from the verified session-4 checkpoint. Final reload restored 3:2
  Fine and all 27 JPEGs. Auto power-off, NAND identity, both FAT checks
  and decoding all 27 primary frames passed. See `docs/RE/boot/0029`.
- The pinned USBX constructor timeout case passed with the same camera
  process and working menu and capture. The first two power cuts passed
  NAND comparison, SD FAT checks, fresh stock boot and relaunch. The
  second cut was timed from the shutter input. The card-absent cut then
  passed after a nonzero backlog was verified. Format refusal passed with
  the guard up and clean NAND and SD FAT. The latest detached run passed
  lever shutdown and cold recovery with unchanged NAND and clean FAT. See `docs/RE/boot/0029`.

## 1. Goal and definition of done

- Active goal: **"CFW and emuNAND complete in the emulator, and the emulator itself working fully."**
- Owner's definition of "CFW complete": it boots, **and every stock menu item works through our UI in the emulator and gives the same result as the stock firmware** (twin-run comparison: same keys on stock and on ours, compare stored Backup bytes / CVPDM group reads / screens).
- Not done yet. See §4 for what is open.

## 2. Standing rules learned this session (in addition to CLAUDE.md)

- **Real camera: do not touch it.** It was handed to another agent. Device state changes only on an explicit instruction for that exact step; a status report ("telnet is on") is not approval.
- Emulator work: do everything without asking.
- None of our files on `/setting` on the real device; everything on the SD card. No card ⇒ stock boot.
- Parallel work with opus subagents, each on its own emulator ports and scratch dir.
- Emulator harness rules: stop VMs with the HMP `quit`; never `pkill -f`/`pgrep -f` with a pattern that matches your own command line; no `sleep N` followed by another command in one Bash call (use until-loops / background jobs); always work on a copy of `packages/emulator/state/a5000_clean.nand`.
- Recommended emulator mode: `export A5K_DET=1` with `packages/emulator/run.sh` (deterministic SMP; run.sh adds `rr-irq-hold=1`). gdb breakpoints miss code on vCPUs 2/3 — use the `a5ktrace` plugin. HMP `xp` of GIC registers returns 0 — use the gdb stub.
- **Binaries handed to others must correspond to a commit**: pinned builds live in `packages/emulator/qemu/build-linux-acc/qemu-system-arm.<shortcommit>`. `build-linux-eng` is a working build and may contain uncommitted WIP.

## 3. What is done (all committed and pushed; HEAD 22883c3 at the time of writing)

### Card CFW / emuNAND
- Guard module (FTL-leaf shadow on an SD extent, `/setting` overlay, SD gate, card-away states, NOHOT, monotonic away clock), card checker (`a5kstore watch`), Mass-Storage defence, `/proc/a5k_emunand`, launcher exit codes 0/1/2/3/4/5. Emulator acceptance 2 PASS (boot/0028).
- Launcher app `packages/android-app-launcher/` (b2e-8).
- Second-session hang fixed: a loader-lock deadlock (a constructor touched the FUSE card from inside dlopen). `a5kinject` now has bounded waits (exit 0 ok / 3 fault / 4 timeout / 5 cannot stop thread / 6 attach timeout), and the usbx step is non-fatal (usb/0004).
- **Settings persistence across guarded sessions**: a sweep of all 64 value rows (menu/0014). Six models read their value only at boot (Folder Name, File Number, HDMI Res., CTRL FOR HDMI, Language, Airplane Mode). After resync they are repaired through stock Element writes (`resync.cpp` `kCached`). NAND is byte-identical per session.

### Custom USB channel
- Ext-cmd 0xA5 over MTP vendor ops, protocol 3. The hang was a lock-order deadlock with Sony's PTP thread (usb/0003). 65 min soak: 0 hangs.

### Our UI (Track B) — menu
- Menu = the stock inventory (101 items, 107 rows), generated from `uicore/tools/a5000_menu.py`. Both generators reject missing primary or expanded rows. The corrected standalone catalog check reports 107 rows. Writes go only through stock handlers (Element setValue / execProc / stock model call / stock views).
- **Twin-walk score SAME 99 / 101** (menu/0012 → 0013). Baseline in menu/0011 was 15.
- Playback greying fixed: model/BROWSER is prepared when our menu opens, as the stock menu does. Stock option lists for delete / view mode / index / protect / print.
- Our overlay now owns its **own 600 KiB OSD plane** (MA calls as the stock screen table uses) instead of the stock `grm_sens_work` buffer. Holding that buffer blocked captures and the Wi-Fi apps' image-DB check (display/0013).
- Overlay visible again after the Wi-Fi app exits (deferred present-disable). Gallery rescans on PLAY.
- Mode-dependent greying matches stock 101/101 in M and SCN.

### Emulator
- Timing: lost ticks fixed; det mode; monotonic virtual clock; `rr-irq-hold` (hot-unplug race); GIC config kept through warm off; boot-time SoC watchdog armed as on the device; SS power-on reaches the UI. Mixed session 12/12; `a5k_regress.sh` green.
- Run-time card in/out (`a5kkey.py card in <img>`), USB sessions repeat (replug hold 1.5 s).
- Lens HLE stays attached (capability blocks 02/03/04, per-frame 05/06), lens power-off fast.
- **Still capture**: full press writes `_DSCxxxx.JPG` + `.ARW` through the firmware's own file path. The chain is the CA sub-micro handshake, the IDT frame end, SPICA units and the SA0 JPEG codec HLE. The picture is synthetic.
- **Playback shows the picture** (rotate/resize unit, mdma linked lists, YUV layer). Orientation sensor = level (Exif 1).
- Face-detection pyramid unit modelled. Before, capture/PLAY died after ~4 live-view sessions.
- `a5k_regress.sh -c` checks capture → file → playback.

## 4. Open items, in priority order

The `emulator_re` track owns the guarded Date Form VM and emulator device-model investigation. The `firmware_re` track owns the stock firmware analysis, starting with the S05/S06 sweep decision after shutter input. Keep their VM sessions isolated. Real-camera work requires the owner's approval for each operation.

### CFW (owner of the last work: the "CFW finish" agent)
1. **First-MENU fixes verified.** The original batch is in `45961f6`, and the later teardown build passed 24 consecutive cycles in one pinned VM without input leaks (`docs/RE/input/0004`).
2. **S57 Send to Computer / S58 View on TV**: five pinned twin pairs per item passed, including CFW return to shooting and menu reopen (menu/0013 §9). The full 101-item repeat remains open.
3. **Area Setting / DST**: verified on the pinned emulator with `7d80667`. Session 2 restored +570 minutes and DST +60 on both stock screens, the UTC base was unchanged, and NAND matched its guard-up snapshot at both shutdowns (`RE_RTC` §10). **Display Rotation** offers Manual and Off on stock a5000. CFW now follows the stock Auto visibility rule (`425b28f`). Pinned CFW key input reproduced Manual → Off → Manual and the matching Backup values. The guarded cold-boot repeat restored Off and kept it after the stock menu walk.
4. Movie P menu availability matched on all 101 stock item IDs. The pinned stock menu opened after both MENU edges reached ViewManager about 49 s after enqueue. M and SCN also passed (menu/0012).
5. The UI-only capture and Delete pair matched the surviving stock JPEG and rendered ARW pixels (menu/0013). The eight availability-only items in the original audit have focused follow-up evidence. S28 matched the Auto-to-Off group and Backup changes after switching to Fine JPEG, Single drive and AF-S. The firmware trace notes map the review rectangle and identify the empty face-detection result as a gap in the current fixture. Opt-in PYR candidate `7b6318c` populated all five programmed luma planes from the portrait DMA input, with every byte matching independent resampling. Opt-in OPD candidates then completed FDT init and config, advancing stock to state 2. Stock issued detector monitor commands with five input plane addresses and a 324-byte result buffer. The opt-in portrait follow-up completed the initial empty monitor handshake and reached native cyclic operation `0x50005`. In a 96-sample follow-up the cyclic wait always returned `-50` and both 352-byte result buffers remained zero. Stock publishes the next DMA buffer and consumes the previous one at the next monitor. No crop was observed. Verify subject cropping by decoding both the original and cropped JPEGs from one capture (menu/0012). S85 matched live and cold Backup reads, and the new stored-value check passed for On and Off. Static analysis traced the protected AVCHD clip lookup and the native replay command. A cloned card with stock-generated index and movie-object files passed AVCHD load and database creation, but the synthetic clip still did not appear in AVCHD View. A stock-index entry then reached the MPLS and CLPI maker checks. Both test files had zero extension records and the CLPI check returned `0xA051002D`. A public Sony SLT-A55 sample with outer extension ID `0x1000` and subtype 1 passed both checks and set the content-valid byte. Fresh stock database creation completed without the clip. With the admitted clip, repair still stalled after successful registration and thumbnail-mode entry, in thumbnail state `0x0A` awaiting the decoded completion (menu/0012). Demo playback remains open.
   S05/S06 matched the stock Backup and group changes through the CFW menu keys in native Panorama mode. Pinned stock runtime reads of sweep current and maximum both succeeded. Across nine samples the current position stayed 0, and the maximum rose from 60 to 7492. After 79 seconds the guide and card media were unchanged. A separate run sampled both full AIF frame spans at their capture stride and found all zeros before and during the sweep. An opt-in model subsequently supplied shifted frames at all three observed ring buffers. Apollo's pixel comparison recovered the four-pixel shift, and the stock engine read geometry −4. The first candidate left progress at zero. The corrected frame ordering and displacement sign produced repeated nonzero stock progress values. The later bounded replay reached 949/7492. Nine descriptors passed the template RAW context gate, while only the first eight reached the observed reservation return and exposure. A later replay saw a pending RAW buffer request for DMM unit type `0x125`. Both eligible 20 MiB extents were occupied, and the guest queue retained the request. Both live handles occupied slot zero in different capture contexts. The native slot-zero release function and two static callers are mapped. A follow-up traced seven context transfers and five complete SplitResize releases through kernel FreeUnit. One of the two remaining descriptors was still at the SplitResize stage when the sweep stalled at 814/7492. A new trace showed repeated SplitResize dispatches rejected at the RAW memory queue because the pending frame requested index 1 while the queue head was index 2 for the same sequence. In a separate trace, stock appended two records per frame. The first index-1 record was consumed while the second delayed index 2. Task 96 then removed the remaining index-1 record and both index-2 records while index 2 was retrying. Only index 3 remained. The latest trace identified task 96 Stage_WaitControl as the cleanup caller. For frames 0–5 it removed the leftover token after SplitResize returned RAW. Frame 6 had already received RAW and was retrying behind the last frame-5 token. Stage_WaitControl removed the frame-5 token and then both frame-6 tokens before the frame-6 worker could retry successfully. In a separate replay, all three mailbox sends succeeded and frame 5 had already received its RAW buffer when it first retried behind frame 4. Task 96 ran their cleanup callbacks 0.426 ms apart, consuming both frame-5 queue entries before its next retry. The replay stopped at 814/7492 with unchanged card media. A follow-up replay stalled on frame 1. Its primary, secondary and spool messages reached their targeted task-96 handlers within 409 µs of send. The primary handler registers a callback on the matching stage record. The secondary handler marks matching sequence records for later processing. The teardown callbacks for frames 0 and 1 eventually ran 0.685 ms apart. A stage-drain replay showed that stage commit set record byte `+8` to 1 while byte `+0xB` still blocked the drain. Task 96 later cleared byte `+0xB` on both the frame-3 and frame-4 records at `0x43A6CF90`. Section 6 then entered the drain at `0x43A6CC16 → 0x43A6CFF2` and dispatched both deferred callbacks 0.283 ms apart. Static cross-references resolve the trigger handler to `0x437C72EC`. It accepts the section and sequence, clears the matching marks through `0x43A6CF6C`, then tail-calls the section finalizer. Static analysis also found the possible section-6 sender at `0x43A701DC`. It checks context halfword `+0x51D8` and dispatches through `0x43A6FF72` to `0x437C78A0`. The wrapper sends callback `0x437C72ED` with the section and sequence. A second entry at `0x43A6FFB2` uses the same wrapper. The next replay measured seven successful calls to the section-6 sender through `0x43A6C1FA → 0x43A701DC`, all for sequence `0x800000C9`. The receiver ran 15–222 µs after enqueue. The second entry was not observed. One release examined the frame-5 stage record while its `+0xB` mark was clear. The parent WaitControl registration and mark arrived 26.8 ms after that release. When frame 6 reached SplitResize, the frame-5 head was still pending. The following release drained both. A separate replay located that inversion inside parent phase 4. The next worker reached its section-6 release gate 41.948 ms after parent phase 4 entered, while motion processing was still outstanding. The parent copied the motion result 61.387 ms after that release gate, then reached the WaitControl phase in 0.855 ms. The early release preceded both SA0 starts for the pending parent motion result in that replay. Shortening the SA0 IRQ delay after start would leave that ordering intact. A nested trace reproduced an earlier inversion before parent frame 0 entered phase 4 at all. Its section-6 release receiver ran 1.047 ms before the parent entered that phase. A later mode-5 acquisition took 24.286 ms, including 21.884 ms in SA Open, but the earliest inversion preceded that call. An ordinal join of two frame-1 inversion traces puts the next-worker release and both adjacent Apollo results at the same sensor counts A=5/B=5 and matching AIF DMA ordinal 3. The frame-5 inversion likewise shares A=13/B=13 and AIF ordinal 7. These traces show no new matching DMA between the paired results. A later replay followed the next worker from section 4 into section 5. Task 96 commits section 4 at the transition and calls the section-5 admission check at `0x437C7DE0`. The worker entered phase 0 about 4.7 ms later and advanced to phase 1 through its normal scheduler requeue while the previous section-6 parent was still in phase 4. The admission replay passed all 19 section-5 checks with its own queue empty and unblocked, occupancy 0 of 1. The inversion recurred at release count 17 while the preceding parent reached phase 6 later in the same sensor and DMA interval. Progress reached 2442/7492 with no terminal event. The local queue admission check does not serialize against the previous parent (RE_SA_DSP). The RAW transfer immediately after that purge belonged to frame 7. The event ordering trigger, terminal sweep event, and saved image remain open (RE_SA_DSP). S76 reached 4K output setup with both line channels. The packed diagnostic produced the correct colors at eight sampled 4K positions. The descriptor-driven candidate accounts for the RC unit’s 28-word strip transfer and reproduced the diagnostic colors on the stock path. CFW and stock produced byte-identical confirmation and 4K output frames on `377e6c5`. One guarded `3327497` session matched S76 stock output with current CFW; after HDMI unplug, S74 opened with a black picture before any orientation change. The CFW gallery still displayed both thumbnails, and native panel YUV stayed disabled. The four files and NAND matched after shutdown. A cold guarded control with the same build and no HDMI passed S74 portrait rendering. Only the two known orientation bytes per selected file changed from 1 to 8, and NAND matched after suspension. A later same-VM stock comparison found that both disconnects request the panel-on route and both leave the same valid packed playback descriptor. Only the 4K path leaves the YUV layer disabled. The 4K trace repeatedly reaches the native panel-YUV clear call after unplug. The first inhibit test is true because the firmware word at `0x43E0557C` remains 1. The native writer is mapped. In the ordinary playback recovery, renderer pin-data message `0x1003` successfully acquired YC data and requested auto-mute off (`0x3200/0x2703`). The comparable 4K MENU and unplug window had the panel-on request but none of the traced pin-delivery or pin-open handlers. Normal playback delivers that pin data from ObjPlayer after the still-decode result and YC callback. UHD confirmation also delivers it in mode 9. UHD MENU stops the player, and no further player-state dispatch was observed through nine seconds after unplug despite panel output selection. Normal and post-UHD SinglePb both requested model tree `@T0E5`. The ordinary view received tree completion `0x1100400B`, checked Browser readiness, and started playback. After UHD the pending tree count stayed at 1 through a model-ready event and unplug. The ModelManager trace showed the post-4K tree request was dequeued and advanced through stopping both playback models. The tree then waited for the close completion of `@M0FE` ModelBrowseLineout. ModelBrowseLineout sent renderer close command `0x3200/0x2044` and the renderer took its asynchronous UHD branch. The last UHD still delivery kept the renderer queue busy at state 1. MENU close was remapped to `0x2745` and queued, but no dequeue, stop sequence, or close response occurred through unplug. Earlier and final UHD still deliveries reached the same renderer YUV read-start state. The earlier delivery received VDF Update YUV `0x8016` and Get YUV Read Start `0x801F`; the final one received neither. A focused follow-up confirmed the final renderer sent both VDF commands and returned zero from command 24. The read-start response `0x801F` arrived late during MENU in that trial; Update YUV `0x8016` remained absent. The VDF worker completion path remains open. The 640 × 480 capture confirmed that every RGB channel stayed at or below 8 after 4K unplug and PLAY. The corresponding 1080p captures had 906,537 of 921,600 channels above 8. See `s76-ordinary-v-4k.V1qG6T/` in emulator recovery. An ordinary 1080p HDMI unplug control also passed S74 with an identical initial preview, valid portrait, matching NAND and the same orientation-only media delta. The working control still reported VPH state 4, so that field alone does not explain the UHD recovery gap. In a second `3327497` trial the 4K view went black on its documented MENU exit, but UHD timing persisted through MENU, half-shutter and PLAY. Unplug changed the output size without clearing firmware VPH state 4 or programming a panel playback descriptor. A read-only probe replay then confirmed that MENU dispatched action 2, instantiated ordinary SinglePb and ran the 4K view exit callback. Neither the display-mode nor panel-descriptor apply probe fired before unplug or in the following 12 seconds. A stock-only replay matched the same 4K frames, then reproduced black panel output and a disabled panel YUV layer after MENU, unplug and PLAY. Backup `0x01070B63` was `01` at the failed state. That clone stayed running after lever OFF, then acknowledged sync and closed through HMP with the same NAND and media hashes (menu/0013).
   S10 physical keys changed Fill-flash to Slow Sync on stock and guarded CFW (`0x01070156: 01 → 03`). One additional stock-only property changed at four offsets (`0x000300AB`). S19 picker frames matched through selection and confirmed Custom White Balance on both (`0x01070019: 0E → 0B`). The stock twin suspended at lever-off. The CFW twin remained on the color menu, the UART stopped answering, and the board log never reached the stock off-data handler. Its NAND still matched the guard-up hash after quit and its valid SD overlay held the two original values. An S19-only replay returned to shooting with MENU before lever-off, suspended, preserved NAND and stored `0B` in the valid SD overlay. A fresh boot read `0E` before the launcher and restored `0B` after guard and resync. Its shutdown also preserved NAND. A separate S10-only run used the same exit sequence, saved Slow Sync `03`, and restored it after guarded cold boot from the SD overlay. Both S10 NAND hashes matched their guard-up baselines. A stock idle control reproduced the entire stock-only property transition with Flash Mode steady at `01`. A subsequent guarded run started with Slow Sync already on the card, saved Custom White Balance alongside it, and cold-reloaded both together. A single-session replay then wrote both settings, returned to shooting before lever-off, and saved both in the clean overlay with no guarded NAND change. A no-change control shut down normally from the byte-identical CFW menu frame, and a separate S19-only run saved `0B` and shut down directly from that menu with no NAND change. Neither run reproduced the original shutdown failure (menu/0012).
   The in-process adapter now uses the primary S1 press to return from the CFW menu to shooting while preserving shutter pass-through. The guarded pinned trial closed a White Balance item list and a reopened menu once each on separate short and long presses. Both shooting frames matched the MENU exit, and shutdown preserved NAND and SD settings. A new clone repeated the half-press and then used the stock shutter to save two JPEG/ARW pairs. Both JPEGs decoded, and the pinned emulator kept its existing blank RAW behavior. The four files survived guarded shutdown with matching NAND. Real-camera behavior is unverified (menu/0012).
   The pinned S45 repeat matched the Pre-AF change in AF-S mode on both sides (menu/0013).
   The pinned S80 repeat verified the CFW Volume picker 0 → 1 against the stock forward slider step (group 123 raw 14). The CFW Backup snapshots also verified `0x0107004A: 01 → 02`. A synthetic MP4 registered and opened the native player. The player's actual volume control changed Backup `01 → 03`. The timer stayed at `0:00:00`. The engine accepted decoder open `0x2003/0x0201`, set decode mode 3 and sent `0x000C`. The host converted it to `0x851A` and dispatched it to the original open callback. The host graph then waited for completion `0x851B`. The engine's Finalize map would convert completion event `0x100B` to subtype `0x000D`, but that handler did not run. The opt-in SYSHS model later delivered IRQ 99, woke task 32, and let the stock codec path emit completion `0x000D` and host `0x851B`. The native player then opened the underlying file successfully, but its track check classified the video as 7 where class 1 is required. The check returned 0xB0100001 and the player displayed “Cannot display.” Adding per-track Sony USMT/MTDT metadata and setting the AAC edit media start to zero passed the stock checks and reached sample reads, AVC activation, and elementary-stream ring kicks. The stock AVC parser rejected the first fixture PPS with return 4 because weighted prediction was enabled. A re-encode with weighted prediction disabled passed the PPS check and accepted five slices. The stock decoder then returned `0x00800000` with zero available picture buffers and both shared-ring indices stuck at 5. The slot-return producer, decoded frame presentation, and PCM gain remain open (playback/0001, RE_AUDIO).
   S74 Rotate passed the stock and CFW orientation-1-to-8 key comparison on the isolated SA0 candidate `652e82f`. Both cards changed the same JPEG and ARW bytes, and the portrait crops matched in Rotate and playback. The two-image Image Index smoke check displayed both thumbnails. The pinned `652e82f` binary passed `a5k_regress.sh -n 3 -c` with zero failed checks. The follow-up `3327497` candidate removed the sampled right-edge stripe in stock and CFW playback by excluding the programmed panel padding (menu/0013).
6. **Final integrated acceptance (Part 2)** → `docs/RE/boot/0029. card-cfw-final-acceptance-emulator.md`:
   - A: passed five consecutive guarded sessions and the final stock cold boot, with byte-identical NAND and clean FAT.
   - B: the negative and safety cases passed, including orderly detached shutdown and fresh recovery.
   - C: the 64-row persistence sweep passed with both guarded shutdowns. The full twin-walk regression remains open.
     The current generic run names 84 of 101 rows on the stock side and 93 on the CFW side. Some named rows only open a view or check availability. Use the Part 2C menu evidence audit in boot/0029 to track the final row evidence. S54 now passes a focused same-boot stock/CFW key comparison on `c908b1b` for Enable, `+1`, reopen and Clear. Seven native screenshots matched byte for byte, and the CFW Clear readback covered all 30 slots. A fresh stock boot restored Enable and +1 after the unguarded write. The guarded repeat kept NAND byte-identical and a fresh launcher recovered the same registration from the SD overlay. Actual AF performance remains open. The fresh Image Index key repeat passed the 12-to-30 selection, Backup byte and stock index entry on both sides. Those pinned index grids matched and the thumbnails remained black. The separate `426f8e9` emulator build rendered eight distinct thumbnails and both portrait rotations by wiring both resize instances. The stock grid and all 19 P3D checks passed. Cold capture and playback matched on pinned and dual-resize builds. The three-wake run still failed its timing, capture, and playback checks (`RE_SA_JPEG`).
     S23 entered the same native magnifier views through both menus. The first comparison exposed a different half-press return target. Commit `209afd5` changes that return path and passes both ARM builds. Its pinned repeat returned to CFW shooting on half-press and reopened the CFW menu. The stock scaler trace recorded different ratios at ×1.0 and ×6.8 (RE_LIVEVIEW_IMAGE §1.3).
     Fresh pinned S01 key runs committed P → A on both sides (`group 193: 2 → 3`, `0x01070009: 01 → 02`). Stock showed A on the shooting display. CFW opened the stock dial and returned to its own Shooting Mode menu row after confirmation.
     Focused S95 runs created `101MSDCF` and `102MSDCF`, confirmed `101MSDCF`, and verified new JPEG/ARW pairs in that folder on both sides. The CFW run entered the native picker through action dispatch. S96 created `101MSDCF` in Standard Form on both sides. The Date Form trial created `10161216` on both sides and matched Backup `0x01070021` through stock and CFW menu keys. A separate UI-only repeat seeded Date Form in RAM and saved two JPEG/ARW pairs per side in `DCIM/10161217`. The decoded JPEG pixels and ARW RAW strips matched across stock and CFW (menu/0012). A guarded CFW repeat set Date Form by menu keys, saved three matched JPEG/ARW pairs in `DCIM/10061217`, and preserved the guard-up NAND hash through lever-off and QEMU exit. A fresh stock boot read the standard value `00` with all six files present. The fresh guarded launcher restored Date Form `01` from the SD overlay, and the UI resync markers confirmed readiness.
     S50 Superior Auto image extract matched with normal stock and CFW keys in Single drive, including group 72 and Backup `0x01070785`. S40 saved the same DISP checklist byte. The custom shooting OSD now cycles enabled layouts and samples channel 51 for its histogram. The pinned physical-input repeat used the FuFsys-compatible keymap filename. It cycled all four modes, returned to an identical initial frame, and matched the seven luma histogram bins. S99 and S100 native dialog contents matched once the media counts settled (menu/0012).
   - D: passed on the pinned emulator. 10 JPEG + 10 ARW; lowest MemFree 8,080 kB from 51 in-burst samples.

   Use the **pinned emulator binary** `packages/emulator/qemu/build-linux-acc/qemu-system-arm.a1c673d` (md5 2d614e6b5b59f5fa326985d1f21e8d06, eng a1c673d = outer 22883c3). The strengthened capture check passed three HOT wakes and verified two new JPEG/ARW pairs on this binary in 368 s (RE_SA_JPEG §6).

### Emulator (owner of the last work: the "Emulator: playback, AF, movie, flash" agent; inner worktree `/root/projects/a5k-qemu-eng`, branch `eng`)

**4K playback exit.** A stock replay compared the last still at 1080p and 4K. The ordinary resize scheduled operation `0x0D`, ran phase `0x24`, and delivered renderer reply `0x8016`. The last UHD still selected operation `0x1E` and phase `0x22`, then entered the VFX transfer submission helper. Neither the later phase nor `0x8016` appeared before MENU or unplug. AVCam IRQs 101 and 102 were still active after the switch. The board maps both VFX register groups (`0xF3800000` and `0xF3900000`) as generic five-channel AIF devices. The model exposes per-channel status and enabled interrupt outputs, while both VFX groups lack guest interrupt hookups. The firmware handlers for IRQ 77/78 are mapped in RE_AVCAM_IRQ_BOOT. The next stock replay returned 0 from VFX submission and armed phase `0x22`. Repeated snapshots showed group `0xF3800000` status `0x1001` and mask `0x1000`, an enabled channel-3 completion, while the second group remained idle. Validate native acknowledgement and renderer completion with a board-level IRQ candidate (menu/0013). The baseline panel capture after ordinary unplug contains 302,335 nonblack pixels of 307,200. The UHD panel captures after MENU, after unplug and after a subsequent PLAY press each contain zero. The isolated QEMU commit `514eb53` combines the five enabled channel outputs per VFX group onto its IRQ. The matched unpatched control reproduced both black panel captures byte for byte. On the scratch candidate the firmware acknowledged IRQ 77 channel 3, ran phases `0x22` and `0x24`, and delivered renderer reply `0x8016`. MENU cleared the panel inhibit. After unplug the stock panel capture contained 302,335 nonblack pixels and matched the ordinary 1080p unplug capture byte for byte. The next PLAY press switched to the live-view layer at `0x8CF34000`, which was black despite inhibit 0. A second PLAY press restored playback on `0x9D400000` and again matched the ordinary unplug frame byte for byte. A fresh unpatched 1080p run confirmed the same layer transitions, playback `0x9D400000` to live view `0x8CF34000` and back. Its live-view snapshot retained 26,905 nonblack pixels, compared with zero in the UHD candidate snapshot, so compare live-view content independently. Guarded CFW physical keys invoked group 217 and reached 3840×2160. Its post-unplug LCD capture matched the stock candidate byte for byte. The guard stayed UP after unplug. The CFW clone suspended normally, and its NAND SHA-256 still matched the guard-up baseline after QEMU quit. The settled 3840×2160 HDMI frame shifted from mean RGB 121.22/121.22/121.22 to 5.96/128.38/5.96, and 6,919,470 of its 8,294,400 pixels were exactly RGB (0,135,0), the value produced by zero-filled packed YUV on this compositor. The VFX replay starts group `0xF3800000` channel 0 at `0x92000000` with a `0x1E00`-byte row and channel 3 at `0x93FD2000` with a `0xF00`-byte row. The current generic AIF completion updates status for those channels without moving their pixels. The unique replay confirmed populated UYVY input, zero output samples at the start, middle and end, and HDMI spans at `0x93FD2000` and `0x93FD2740` that alias the destination. Both descriptors cover 2160 rows. The VFX operation packs 3840 input pixels into 1920 output pixels per row before the HDMI scaler. The isolated follow-up models the measured packed-422 horizontal conversion before DMA completion and builds successfully. It retains every second luma sample and each output pair’s chroma from its first source pair. The hardware filter is unknown. The guarded follow-up reduced the exact zero-YUV green count from 6,919,470 to 3,461,658. A corrected full VRAM dump matched all 8,294,400 output bytes against the implemented resampling. Every one of the 2160 input rows already had zero chroma at pixels 960–2879 and neutral chroma in the two outer 960-pixel regions. The stock trace records two upstream `0xF30A1000` output starts. Both write `0x780` bytes per row at DRAM aliases `0x12000000` and `0x12001680`, exactly the two populated spans. The post-MENU loader window retains the final `0x78`-byte block at `0xF30A9000`. The current AIF implementation stores only one pending block, so consecutive MDMA writes could overwrite earlier strips before a completion consumes them. Trace 26 confirmed three successive `0x78`-byte MDMA copies to `0xF30A9000`. The pending output blocks target `0x12000780`, `0x12000F00`, and `0x12001680`, each for `0x780` bytes per row. The emulator started the initial strip and only the last pending strip. An isolated follow-up now queues each complete resize loader block in native order. The scratch ARM build linked successfully. Candidate `0ac42a8` started all four strips in order. On the captured-color card, the full 8,294,400-byte VFX output matched the source transform. The settled 4K output had RGB MAE 6.171 across 867 sampled channels, and the post-unplug LCD displayed the color photo. The cold stock repeat matched the full UYVY transform with neutral chroma across 2160 rows and zero green pixels. Its post-unplug panel showed 302,546 nonblack pixels. The guarded CFW repeat is running. A stock repeat matched the same full-buffer transform and the same HDMI pixel counts. Its post-unplug LCD contained 302,546 nonblack pixels. The guarded follow-up also recovered the LCD and preserved the guard-up NAND hash. The cold stock transfer check captured all 8,294,400 output bytes and zero green pixels. Its post-unplug PPM was unreadable after the disk incident. The separate stock color run retained a valid post-unplug LCD capture. The fresh guarded repeat invoked group 217, matched all 8,294,400 VFX output bytes, showed no green pixels in the neutral HDMI fixture, recovered the LCD, and preserved the guard-up NAND hash after suspension and quit. Its full PPM differed from the cold stock capture.

**Movie DSP startup.** The SA0 startup resident branches to a relocated second resident stage at `0x5FF00000`. Its source trampoline begins at resident offset `0x400` (`0x11FE9400`) and contains literals for `0x5FF000C8` and `0x5FF0001C`, matching routine entries in that block across all four startup images. The native setup writes the destination range `0x5FF00000–0x5FF007FF` to local registers `0x48164/68`. The second stage maps a 56-byte descriptor at `0x5FF10000` using the pointer from local register `0x481D0`. Descriptor offset `+8` supplies the next source for the window at `0x5FF20000`; local register `0x48030` supplies the length. Compare the live SA0 ARM pointer target with that descriptor layout. Frame return and decoded output remain open (playback/0001).

**RAW capture fidelity.** Three user-supplied ILCE-5000 ARWs match the pinned emulator's RAW SubIFD dimensions, layout and strip size. All three ARWs from the guarded Date Form run had all-zero RAW strips. A separate stock trace captured two full-size DMA buffers and correlated each new blank strip with all 39,302 SD sector writes. The isolated opt-in PGM sensor producer `7b4b7ca` populated the strips through the programmed DMA destinations. LibRaw decoded new captures, and a second textured input matched 14,848 sampled values per file within ARW2 quantization. Integrated candidate `720565f` kept the portrait and 4K code, and passed the stock scene-driven RAW regression in 280 s with two new JPEG/ARW pairs and zero failures. Both new ARWs decoded and matched 14,848 source samples each. Follow-up `1c0de50` accepts still-only RGB PPM and selects each Bayer site from its matching input channel. Stock capture and playback passed in 210 s with zero failures. LibRaw decoded both new ARWs, and 14,848 samples per file matched the input within quantization. The pinned default still produces blank RAW strips. With both scene options enabled, follow-up `0719e58` passed stock capture and playback in 228 s with zero failures. Two new JPEG/ARW pairs matched the shared input in independent pixel checks. The JPEG mean absolute channel error was 1.297, and each ARW matched 14,848 samples within quantization. Its embedded ARW previews and thumbnails also decoded against the shared scene. Separate stock and guarded CFW S76 trials on the same binary with both options enabled matched all three HDMI reference frames and all four existing media hashes. The guarded CFW trial kept its guard-up NAND hash and a clean FAT12 overlay after guest sync and HMP quit. Lever OFF did not suspend within the trial window. Stock playback of the newly captured card also showed the shared color scene at 3840 × 2160. Its 1080p HDMI path displayed the same still in grayscale. Candidate `0bce3f4` uses the programmed packed DMA descriptor to restore color at 1080p. The same captured-card replay passed, and the 4K frame was byte-identical to the prior output. With both scene options off, the candidate passed the stock three-wake capture and playback regression in 374 s with zero failures. A guarded CFW session on that candidate used physical MENU, half-press and full press to save two new shared-scene pairs. JPEG and RAW pixel checks passed after normal lever suspension. NAND matched the guard-up hash and the FAT12 overlay was clean. A new guarded boot showed both captures as color thumbnails in the CFW gallery. All four files were byte-identical after the second lever shutdown, and the second guard-up NAND hash and overlay audit also passed. Camera color and exposure calibration and the intermittent shutter retry remain open (RE_RAW_DEVELOP).

1. **AF + AE metering**. The clean NAND is in MF (Backup `0x010700AF = 01`). Stock AF-S is `02`. The default-off AE WIP in `hw/misc/cxd90014_opd.c` populated the meter grid and changed the P-mode shutter. The isolated `e51a286` lens trial carried the f/3.5 test value `0x139D` into the firmware record at offsets `+0x38/+0x3A`. A separate f/5.6 run traced `0x14F9` through the engine aperture check and the `0x0303` notification. P and A still showed F1.0. The gate at `0x43E3AB01` belongs to focus calibration. Opening it in an isolated A-mode control ran the focus routine body with identical F1.0 pixels. The genuine A-mode half-press trace reached `SyncYCOut`. The M-mode full-shutter regression reached the aperture wrapper and driver twice and passed in 210 s. Both saved JPEGs still reported Exif F1.0. The two empty capability words were traced to offsets in startup block 08. A synthetic input pair reached the engine clamp with F1.0 still on screen and in Exif. A second pair from a public startup trace changed the A-mode display to F1.7 while the periodic response remained the f/5.6 test value. The reference-pair M-mode repeat displayed F1.7 and saved both JPEGs with Exif F1.7 after a manual shutter retry following lens recovery. Exif maximum aperture and focal length remained zero. The one-field repeat reproduced F1.7 using block 08 offset `0x03` alone and confirmed that the stock host consumed the live F-number as attribute `0x951B`. Stock wheel input in A mode sent relative `+1/-1` and displayed F2.0 then F1.7. In M mode, Down selected Av and the wheel set F2.0. Both new JPEGs reported Exif F2.0 (§20.8). The first wheel test used a fixed lens response. A later wire trace identified the Info1 target words, and an isolated model returned the requested value in the periodic lens response. The separate SELP1650 16 mm candidate `09888e2` uses a partial field-derived startup fixture and displayed F3.5 then F4.0 on the stock A-mode wheel, with body readback `0x13DB → 0x1400`. The paired M-mode comparison displayed F3.5 and F4.0 and wrote two JPEG/ARW pairs at each setting. All four JPEGs recorded the displayed F-number and maximum-aperture APEX value 926/256. FocalLength was 0/10 on that build. Follow-up `cf0594a` added exposure-time block `0x28`. The a5000 requested it seven times, and every new JPEG recorded 16 mm with the same FNumber and maximum aperture (§20.11). See `RE_EMULATOR_FIDELITY` §20.7. AF-S completed its observed transitions without lens-drive frames or an AF evaluation peak. A live trace mapped the focus eligibility record byte at +0x4E to lens startup block 0x08 including-ID offset 0x0A. The current fixture supplies zero and the classifier returns zero. The actual kit-lens value is unverified. See `RE_EMULATOR_FIDELITY` §20.
2. Auto Review displays the emulator’s synthetic still scene on candidate `66ac86f`. Both 16:9 and 3:2 matched the saved JPEG preview at all sampled pixels and returned to live-view luma after the review timer. The cold regression passed in 210 s. A traced three-wake repeat passed in 368 s with two new JPEG/ARW pairs and successful playback. The preceding untraced run saved no new files after three wakes. The intermittent failure remains open (`RE_SA_JPEG` §6). The separate `ab6a319` Image Index check passed all eight stock thumbnail comparisons, including portrait rotations.
3. Flash. The pinned stock cold trace captured charge-enable request 1 at boot and Exif Flash `0x0010` on Fill-flash captures. Isolated QEMU candidate `5667a67` couples slot B feedback to the emulated head position. A cold stock run verified actual popup `0 → 1 → 0` across F open, capture, and F close. The charge-state byte stayed 0 on that run. A separate control switched the slot B charge input with F and delivered model NID `0x201F` with payloads 1 on open and 0 on close. Three more head-up captures selected kind `0x13` and never entered the dedicated prefire jobs. A cold AF-S comparison reached stage `0x3012` with both branch tests returning 0. Five captures used the ordinary CAIF path with Exif Flash `0x0010`. Charge completion, prefire job selection and flash exposure remain open (flash/0002).
4. Movie: the isolated emulator candidate uses an experimental IRQ 99 pulse and opt-in SA0 mailbox responses for AVC boot and initialization. Stock MOVIE input reaches `0x8503`, `0x8504`, and the firmware's initialization completion. Earlier stop tests saved a valid JPEG thumbnail and a 1,289-byte MP4 with an empty media atom. The submit trace passed both encode guards for eight allocated slots and reached descriptor preparation twice. The raw SA0 trace observed eight picture requests via mailbox A command 2, each with a sequence ID. All eight input samples were zero at submission. The completion counter stayed zero and the sixteen-slot report ring remained empty. The MP4 still has no media data. A default-off control published one zero-length report. The stock firmware read and consumed it. The offline card scan found no movie after that run. A follow-up delivered six nonempty diagnostic H.264 reports to the same reader. The board acknowledged link mode `0x0D09` during recording, the guest shell became unavailable, and the card scan found no movie. A physical output-ring dump decoded all six diagnostic frames. The engine reached state 8 after the stop key, with no hits on the model stop response and completion probes. An audio-off comparison with verified stock property `00` reached the same engine stop state and produced no card file. A denser follow-up reset on watchdog expiry before the stop request reached state 8. The stop entry saves the callback and request ID, and a separate encode-state routine checks the backend drain before it can send the saved reply. A targeted repeat captured a pre-stop unsigned divide by zero in task 36 at call site `0x43AA00BE`. The call divides using the encoder’s eight-slot table, with slot-zero numerator and denominator both zero in the failing run. The earlier timestamp division still had divisor 15. A nonzero diagnostic report denominator avoided that divide and reached stop with a zero-byte MP4. The movie YC input stops after the initial burst while the alternate live-view pin and frame interrupts continue. A partial SPICA output marker did not extend the movie burst. Encoding emulated frame data, muxing and playable output remain open (movie/0003).
5. Intermittent power-off and wake failures remain open (RE_EMULATOR_FIDELITY §19.3). A pinned soak passed 30 hot resumes. The same run failed the following USB, SD and capture checks. Separate runs verified the five-minute timeout restoration and MTP, with intermittent SD, capture, and shell failures.
6. The pinned `build-linux-acc` file passed the post-reboot `a5k_regress -n 3 -c` integrated run with zero failed checks in 425 s, including MTP, capture and playback (`RE_EMULATOR_FIDELITY` §19.3).

### Real device (only on the owner's explicit go; device currently with another agent)
- The no-HOT probe (boot/0026) shows whether the bootloader honours `pm.sus_error`.
- The card still holds the OLD module (37ad59c7). Re-upload the current builds before any device test.
- New `a5kinject`, own OSD plane, capture with our UI, USB protocol 3: none of these have been run on the device.

## 5. Files from the original working-tree batch

```
packages/custom-binary-app/platform/a5000-inproc/{camera_inproc.cpp, display_rigel.cpp, input_createevent.cpp, resync.cpp, resync.h}
packages/custom-binary-app/uicore/include/uicore/{app.h, camera_model.h, log.h, platform.h}
packages/custom-binary-app/uicore/src/{app.cpp, canvas.cpp, gfx/gfx.cpp, log.cpp, model/camera_model.cpp, ui/screens/menu_cascade.cpp}
docs/RE/input/0004. first-menu-leak-heartbeat-and-key-pairing.md   (new)
docs/RE/input/README.md, docs/RE/display/0013 (§7 partial)
```

Inner emulator tree: `eng` is clean at a1c673d; the AE/AF work-in-progress was parked on branch `eng-wip-ae-af` (6a37955, not regression-tested).

Session end: both background agents were stopped (TaskStop) before sending final reports; their VMs were shut down (HMP quit), stray Ghidra servers killed, NAND copies in the scratch deleted. The TODO checklist is in `docs/AI_DOCS/0002.TODO.md` (top block "OPEN — CFW / emuNAND / emulator").

Before committing:
1. `cd packages/custom-binary-app && ./build.sh a5000-inproc`.
2. Run the host build and `menu_compare` (uicore changed).
3. Re-run the first-MENU verification.

## 6. Where things are

- **Historical scratch harnesses.** The listed `/tmp` directories were absent after the server reboot. Current pinned-run evidence is under `packages/emulator/state/recovery/`. The historical comparison method is documented in menu/0012 §2. Use `packages/emulator/tools/compare-menu-backup.py` for an individual row's four Backup images and expected values. It requires matching before and after values and checks that each required property changes on both sides. A replay verified S16, S19 and S97. The saved stock idle control reproduced all three extra S10 status transitions before any user input. Excluding those and the documented navigation properties, the strict comparison verified Flash Mode `01 → 03` on both paths. For complete live Backup dumps use `--ram-snapshots`, which reports and normalizes stale checksums in memory. On pinned firmware 1.10 the verified RAM image is at physical `0x82EC0000` and is 780,971 bytes. Take two HMP `pmemsave` reads and compare them before accepting a snapshot. Keep the physical-key, dialog, media and power-cycle evidence for the full walk.
  - `/tmp/claude-0/s/866548953807/scratchpad/emu3/`
    - `final/`: CFW finish, twin/acceptance queue scripts `q.sh`, `h2.sh`, `p2.sh`, `g3.sh`.
    - `pb/`: menu twins, sweep sw1–sw4.
    - `audit/`: twin-walk harness, image-DB card recipe.
    - `eng/`: emulator capture/regress drivers, `tools/fatcat.py`.
    - `usbhang/s2/`: two-session launcher runs.
    - `fin/`: acceptance 2.
  - Each has an `env.sh` pattern (TAG, ports).
- **Emulator builds**:
  - `build-linux-acc` (pinned, per commit).
  - `build-linux-eng` (working).
  - `build-linux-fid`, `build-linux-hot` (older; do not rebuild in place).
  - Export inner → outer: `QEMU_TREE=/root/projects/a5k-qemu-eng packages/emulator/tools/export-qemu.sh` (exports HEAD only).
- **Key reports**:
  - boot/0028 (CFW integration),
  - menu/0011–0014,
  - display/0013,
  - usb/0003–0004,
  - emulator/RE_EMULATOR_FIDELITY (§14–19), RE_ENGINE_START, RE_SA_JPEG, RE_LENS_EMOUNT,
  - input/0004 (uncommitted).
- **Builds** (from `packages/custom-binary-app`):
  - `./build.sh a5000-inproc`
  - module: `docker run --rm -v "$PWD":/work a5k-cross make -C /work/emunand emunand shadow` (the `shadow` target must stay md5 6c31410791ebbbf74a8fdd28479ae646)
  - usb: `make -C /work/usb` in the same container
  - `sh -n emunand/launcher/LAUNCH.SH`

## 7. Suggested first steps next session

1. `git status`: deal with the §5 batch (build, verify, commit, push).
2. Check whether the two background agents left a final report in the conversation. If not, their state is the files listed above plus the inner `eng` branch log.
3. Restart work as two agents:
   - **CFW finish**: §4 CFW items 1–6, ending with boot/0029.
   - **Emulator**: §4 emulator items 1–6.

   Keep the pinned-binary rule. Update `docs/assets/re-progress.svg` and `packages/custom-binary-app/STATUS.md` after the acceptance.
