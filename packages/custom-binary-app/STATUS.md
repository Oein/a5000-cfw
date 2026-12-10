# custom-binary-app (Track B, route-b) — STATUS

> Current main focus. A native custom UI that ptrace-injects `a5kinproc.so` into im.elf. For direction/TODO see `docs/AI_DOCS/0002.TODO.md`; for RE details see `docs/RE/`.

Last updated: 2026-12-10

## Behavior (verified on the real device)
- route-b injection (a5kinject offset `c37cc`) is stable, im.elf does not crash, teardown = `/android/a5k/stop` (.so swap under a new filename).
- Rendering: VDF **detour-and-swap** (single buffer in place, continuous ch53 scanout). Input: createEvent + InfraDial hooks (nav keys, MENU, dials, ownership consumed).
- Camera reads: **while shooting live view is active**, real values of mode/aperture/shutter/ISO (`model/CAMERA` live-view gate, `docs/RE/camera/0002`). Battery and exposure compensation always.
- The shooting OSD is ours (Path A full-rate). App-launcher actions show a device-seal toast (to prevent dropping to stock).

## Current issues (real device 2026-11-19)
- 🟢 **funcMode-23 MENU/DISP leak — VERIFIED ABSENT (fixes ①② hold, no extra guard needed; 2026-12-10 emulator).** Background: funcMode 23 submits OSD via **path B** (FbContainer, phys carried as a BMP handle at record `+28`) while our detour-swap only rewrites path A's phys at `+20`, so the stock widget FB keeps ch53. The recommended fixes — **① consume DISP to block entry to 23** and **② set `mgr+100` (present-disable) while our menu is up** — are **implemented** (`display_rigel.cpp` `stockShooting_consumeDisp`/`stockShooting_end`). 2026-12-10 static audit (`0005 §6`) found the remaining risk: **`funcModeTick()` unconditionally hands a funcMode-23 to stock**, undoing ② if a MENU/DISP keypress *leaks* and spuriously drives stock into 23 while our menu is pushed. So the fix holds only if MENU consumption is perfectly reliable. **2026-12-10 EMULATOR VERIFICATION (route-b injected, ~40 MENU/DISP presses across both our-OSD and §6-target passthrough modes): NO leak — stock never entered funcMode 23, funcMode stayed 3, the createEvent hook consumed every MENU/DISP before it reached stock, and fix ② toggled correctly (MENU → `mgr+100` 0→1, close → restored). ⇒ `funcModeTick` guard is NOT needed on this evidence; no code change made (confirmed-safe, not blind).** Caveats: emulator key edges are cleaner than real-device mechanical input (an on-device pass would remove all doubt; MENU is double-covered, DISP has a one-frame theoretical gap that did not manifest); and because the fixes PREVENT entry to 23, no path-B record was produced, so the `0005 §1.2` +28-vs-+16 device-seal stays OPEN by construction (needs a separate deliberate-drive-into-23 dump). Deploy for this run used a new SD-card transfer path (see below), not serial. Separately, in passthrough mode our menu did not render on the emulated panel — that is the rung-② render-wall (docs 0007/0010/0011), proven NOT a funcMode-23 issue (funcMode=3 throughout).
- Responsiveness: present uses an uncached `/dev/mem` mapping, so ~8MB/s (24~33ms). A **cached mapping** (`GRM_bitmapWriteLockBits`) is the real fix, being verified (`docs/RE/display/0006` planned). Per-row dirty present is a complement (reducing the scan).
- OSD shown outside shooting modes (funcMode gating not applied), monitor brightness not applied (AM_LOCAL bug) — `docs/AI_DOCS/0002.TODO.md`.

## Build/deploy
- `./build.sh a5000-inproc` (docker a5k-cross) → `platform/a5000-inproc/build/a5kinproc.so`.
- Deploy: adb staging→telnet cp→`/android/a5k/` → `a5kinject <im.elf pid> <so> c37cc`. tmpfs is lost on reboot → redeploy.

## Layout
- `uicore/` — platform-independent UI core (canvas, gfx, screens, model). `platform/a5000-inproc/` — route-b adapter (display_rigel, input_createevent, camera_inproc, engine.h, actions). `platform/host/` — host simulator.
- Some build inputs such as `sysroot*`, `toolchain*`, `aosp/` are gitignored (firmware-derived/re-acquired).

## Debug tools (2026-11-21)
- **sdctl** (`sdcom/sdctl.cpp`, standalone, `#ifdef A5K_DEBUG_API`): SDCom get/set/sweep. Verified on the real device — `mode N` actually changes the mode, and `sweep` extracts the set↔get mapping (exposureMode 0~24 mostly self-mapped, flash{0,1,2}, drive{0,1,3}, wb locks to 0 in auto mode = mode-dependent).
- **In-app debug channel** (`platform/a5000-inproc/debug_channel.cpp`, `#ifdef A5K_DEBUG`, `build.sh a5000-inproc DEBUG=1`→`build-debug/`): a thread inside a5kinproc runs `/android/a5k/dbgcmd`→executes→`dbgout`. **Verified on the real device (192.168.10.181, debug .so injected)**: channel startup, `help`, and **`setparam 263 → SR_OK` (SDCom 0x1003 accepted)** confirmed; recovery and teardown OK, im.elf did not crash. However **in-proc engine reads (getparam/getgroup) give "read failed" in the track-A app foreground context** — the a5kinproc Engine is not fully initialized (needs re-verification in the stock camera foreground). The SDCom path works regardless of context.

## Runtime verification checklist (2026-12-10) — emulator now-feasible, real device authoritative

The RE/analysis side of Track B is closed; what remains is runtime CONFIRMATION of already-written behavior. The emulator route-b venue is now unblocked (SD FAT-injector deploy + a5kinject proven in-emulator, display/0005 §7), so every item below can be exercised on the emulator; a real device is the authoritative final pass and is strictly easier for deploy (adb/telnet vs the serial corruption the SD-injector works around) and for anything needing a live sensor feed.

**Deploy recipe (both venues):**
- Emulator: build `a5kinproc.so` (`./build.sh a5000-inproc`), inject it into a FAT32 SD image copy with `scratchpad/fm23/fatinject.py` (host has no mkfs.vfat/mtools/loop), boot `run.sh` with `A5K_SD=` + `A5K_SHELL=`, in-guest `cp /android/mnt/sdcard/… /android/a5k/` then `a5kinject <im.elf pid> <so> c37cc`. Drive input via QMP keys.
- Real device (2026-12-10, PROVEN): the device has no adb reaching it (telnet-only) and no nc/wget/base64, so deploy is **mac-hosted stdlib FTP server + `busybox ftpget`** → md5-verify into tmpfs `/android/a5k/` → `a5kinject <pid> /android/a5k/a5kinproc.so c37cc`. Access chain + recipe: memory `realdevice-access-chain`. Teardown = `touch /android/a5k/stop` / reboot.

**Items — status after the 2026-12-10 emulator pass + first real-device injection (details display/0005 §8):**
1. **funcMode gating hand-to-stock (issue 2)** — IMPLEMENTED (`funcModeTick`, runs only when `g_hts.eng` set = passthrough/openView). **Entry PASS** (emulator, forced drive): MENU→funcMode 23→`funcMode gate -> STOCK`+autoStock=1, and it undoes `presentDisable` (§6 interaction real). **Resume INCONCLUSIVE** on emulator (stuck at 23, `camModelReadable=0`) → needs a device pass where stock leaves 23.
2. **Monitor brightness group-120 (issue 6)** — WIRED (`camera_inproc.cpp:413`). **PASS** (emulator): `applySetting(105,opt)` → group 120, raw 0/1 read-back==raw; raw 3/4 rejected by the emulator's clamped {0,1} model (read-back guard correct, not a bug) — real device has 5 levels. Device read-back/visible-brightness check still to do.
3. **§1.2 ch53 path-B device-seal (display/0005 §6.2)** — **phys@+20 CONFIRMED present** (emulator, driven into 23): records carry raw phys at +20 + correlated BMP handle at +28 (confirms 0007 §7, contradicts original §1.2). BUT the captured record is the SenserIf path-A record, not the distinct **FbContainer** path-B widget — emulator render-wall never composited the stock menu → **FbContainer +20-vs-+28 seal stays OPEN**, needs the real device (where the stock menu renders).
4. **Menu render on panel** — ✅ **RESOLVED on real device**: user-confirmed our custom OSD + menu render on the stock shooting live-view and MENU opens our menu → **VDF detour-swap wins on hardware; the render-wall was emulator-only** (no-sensor/degraded model). 🟡 **NEW sub-issue:** first menu frame is not drawn immediately ("draws later under some condition") — hypothesis: our frame is latched to the next stock ch53 present, sparse in funcMode 23 (immediate in frame-rate live-view). Trigger confirmation + fix (one-shot present on menu-open, or self-present in 23) in progress; no blind device-path change (§1).
5. **In-proc engine reads in the stock foreground** — ✅ **PASS on real device**: `ui.log` shows live battery 92%, shutter, focus/area/wb/ev read with real values in the stock-camera foreground (the prior "read failed" was the track-A app foreground only).
