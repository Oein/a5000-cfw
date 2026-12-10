# custom-binary-app (Track B, route-b) — STATUS

> Current main focus. A native custom UI that ptrace-injects `a5kinproc.so` into im.elf. For direction/TODO see `docs/AI_DOCS/0002.TODO.md`; for RE details see `docs/RE/`.

Last updated: 2026-12-10

## Behavior (verified on the real device)
- route-b injection (a5kinject offset `c37cc`) is stable, im.elf does not crash, teardown = `/android/a5k/stop` (.so swap under a new filename).
- Rendering: VDF **detour-and-swap** (single buffer in place, continuous ch53 scanout). Input: createEvent + InfraDial hooks (nav keys, MENU, dials, ownership consumed).
- Camera reads: **while shooting live view is active**, real values of mode/aperture/shutter/ISO (`model/CAMERA` live-view gate, `docs/RE/camera/0002`). Battery and exposure compensation always.
- The shooting OSD is ours (Path A full-rate). App-launcher actions show a device-seal toast (to prevent dropping to stock).

## Current issues (real device 2026-11-19)
- ⛔ **Pressing MENU does not show our menu on the panel** (funcMode=23 state). Root cause fully RE'd in `docs/RE/display/0005`: funcMode 23 submits OSD via **path B** (FbContainer, phys carried as a BMP handle at record `+28`) while our detour-swap only rewrites path A's phys at `+20`, so the stock widget FB keeps ch53. The recommended fixes — **① consume DISP to block entry to 23** and **② set `mgr+100` (present-disable) while our menu is up** — are **implemented** (`display_rigel.cpp` `stockShooting_consumeDisp`/`stockShooting_end`). 2026-12-10 static audit (`0005 §6`) found the remaining risk: **`funcModeTick()` unconditionally hands a funcMode-23 to stock**, undoing ② if a MENU/DISP keypress *leaks* and spuriously drives stock into 23 while our menu is pushed. So the fix holds only if MENU consumption is perfectly reliable — **awaiting a runtime ch53-record + funcMode dump on device/emulator** (checklist in `0005 §6`) to confirm and, if leaks are real, add a `funcModeTick` our-menu-up guard. No blind code change (device-validated path).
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
