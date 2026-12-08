# Track B M0 status — portable UI core + a5000 platform + launcher (2026-11-15)

> Scope: implementation of NATIVE_PORT_PLAN **M0** ("window + keys + launcher + safety net"), including a **real Rigel window**.
> Rigel/SDCom/input runtime facts are in `TRACKB_RUNTIME.md`, deployment in `NATIVE_DEPLOY.md`, architecture in `NATIVE_PORT_PLAN.md`.
> Nothing was written to the real device — everything ran on the emulator (QEMU `sony-a5000`, stock 1.10, pristine NAND copy).

## 0. One-line result
**The model-independent `libuicore` + a5000 platform adapter + launcher APK** are implemented. On the emulator we confirmed the full path:
**install the launcher over USB → "A5K UI" appears in the application list → launch**. We also ran the native `a5kui` binary directly in the guest and confirmed from the logs
**real Rigel window creation, event0, abstract-action mapping, SDCom connect attempt, screenshot, and clean SIGTERM shutdown**.

## 1. Architecture (reflecting the user requirements: portability + abstract actions)
```
app/native/
  uicore/              libuicore.a — zero platform header includes. Loop/canvas/font/screen stack/app controller/keymap.
                       Interfaces: Display, Input, CameraControl, Storage, Clock, Log (uicore/platform.h)
  platform/a5000/      Rigel display · event0 input · SDCom camera control · chroot/bionic · crash cleanup · main · launcher(APK)
  platform/host/       Host simulator (PPM/SDL + fake camera) — proves the library does not depend on a5000
  platform/a6400/      keymap stub (TODO) — no SDCom/Rigel/Android, im.elf RAM mod path (cfw/docs/A6400_PORTABILITY.md)
  platform/common/     ctl socket (a5kctl), PPM stub display — shared by platforms (not core)
```
- **Input = abstract ACTION** (`uicore::Action`: NAV_*, CONFIRM, BACK, MENU, PLAYBACK, SHUTTER_HALF/FULL, MOVIE_REC,
  DELETE, DIAL_MAIN/SUB_CW/CCW, ZOOM_T/W, FN, CUSTOM_1..5, TOUCH). Screens do not know physical keys.
- **Per-model binding table = data** (static `Binding[]` in `platform/<model>/keymap.cpp`). Supports per-context
  (CTX_SHOOTING/MENU/PLAYBACK/GLOBAL) mappings + user overrides (persisted in Storage). a5000 = event0 ISV (CLAUDE.md §5, trash can **595**), host = keyboard ASCII, a6400 = stub.
- How to add interfaces/keymaps: `app/native/uicore/README.md`.

## 2. Build
```
# Host simulator (clang; SDL window with SDL=1)
app/native/build.sh host
# a5000 bionic ARM (docker a5k-ndk) — binaries bundled by the launcher
app/native/build.sh a5000-ndk      # -> platform/a5000/build/ndk/{a5kui,a5kctl}, strip -> liba5kui.so/liba5kctl.so
# Launcher APK (bundle ndk binaries + assembleRelease + API10 check)
app/native/build.sh launcher       # -> platform/a5000/launcher/.../a5kui-launcher-release.apk
# (cross/glibc build is also possible: build.sh a5000-cross)
```
- Flags: `-Os -fno-exceptions -fno-rtti`, armv7-a thumb, vfpv3-d16, **no NEON**.
- The bionic `libsdcom.so` does not export the header-inline accessors (getId/getData/listener destructor) → defined out-of-line in `camera_sdcom.cpp`
  using the documented object layout (`-DA5K_SDCOM_INLINE_FALLBACK`). The glibc build uses the library symbols.
- Binary: `liba5kui.so` 17.7KB (stripped), NEEDED = libsdcom/libosal_uipc/libdl/liblog/libstdc++/libc/libm. gralloc/dihal are dlopen'ed.
- Launcher APK: package `dev.oein.a5knative`, minSdk/targetSdk 10, passes **"0 reference(s) above API 10"**,
  bundles `lib/armeabi/{liba5kui.so, liba5kctl.so}`. Reuses libtweak.so (RootShell, same as Track A).

## 3. Launcher behavior (NATIVE_DEPLOY §3)
- Transparent Activity (Theme.Translucent) — so the live view shows through. onResume: AppInfoReceive(ABT) + APO/NO + native startup.
- Startup one-liner (libtweak `nativeExec`, root outside the chroot): copy the extracted `liba5kui.so` to tmpfs `/android/a5k/a5kui` and chmod →
  `busybox chroot /android /system/bin/sh -c "LD_LIBRARY_PATH=/system/lib /a5k/a5kui --emu"`. onPause/onDestroy: `kill -TERM` via the pid file.
- a5kui runs inside the chroot, so paths are chroot-relative (`/a5k/...` = native `/android/a5k/...`).

## 4. Emulator verification (ports 46560–46569)
### 4.1 Deployment path (USB install → app list → launch) — run4
- `pmca-console install -d socket -f a5kui-launcher-release.apk` → `Package: dev.oein.a5knative … Task completed successfully`
  (`test/emu/install.log`).
- MENU → Application → **"A5K UI"** appears in the application list (`test/emu/m0_applist_a5kui.png`) → launch (Enter).
- Limitation: during the observation stage right after launch, an **engine oops** (`RE_ENGINE_OOPS` = host vCPU starvation, unrelated to firmware/our code, reproduces several times per session)
  interrupted observing logs / app-mode SDCom on the launcher→a5kui path. Install, listing, and launch themselves were confirmed.

### 4.2 Running the native binary directly (observation shell, standalone) — run6 (full log)
```
a5kui(a5000) start pid=623 display=rigel sd_dry=0 rgl_dry=0 allowWrite=0
rigel: alloc[0]=0 stride=640 slot=5        # ws_hal_alloc usage 0x133 succeeded
rigel: alloc[1]=0 stride=640 slot=6
rigel: createWindow=0x13990                # rglCreateWindow("UX_DEBUG_CLIENT",640,480) succeeded
rigel: window up (order 0)                 # rglShowWindow + rglSetWindowParam order=0 (topmost)
input: /dev/input/event0 opened
ctl: listening on /a5k/a5kctl.sock
camera: connect = -5 (not app mode)        # SDCom: -5 because standalone (not an app) — per TRACKB §3.1. Core retries
action: NAV_RIGHT raw=106 value=1          # a5kctl key 106 → a5000 keymap(CTX_MENU) → NAV_RIGHT
action: CONFIRM   raw=232 value=1
action: MENU      raw=514 value=1
action: DELETE    raw=595 value=1          # trash can 595 → DELETE (TRACKB confirmed value)
app: screenshot /a5k/shot.ppm -> ok
# kill -TERM 623 → a5kui not in ps (ALIVE=0): SIGTERM handler cleans up then _exit (brick-safe §1)
```
- Screenshot `test/emu/m0_emu_a5kui_shot.png`: the screen a5kui rendered in the guest (header "DISP RIGEL FRAME 9", the mapped actions in the ACTIONS panel,
  CAMERA CONNECT NO). **The window was created with the real Rigel backend** (not a stub fallback).
- Note: Rigel **composition (display on screen)** is rendered by the server only in app (Scalar) mode (TRACKB §1.3). Being standalone it does not appear on the panel, but
  the whole client path (alloc→create→show→order→swap) succeeded. Canvas content was checked via the shot.

### 4.3 Host simulator
- `a5kui_host --sock … --shot …` + `a5kctl key <ascii>` → verified action mapping/rendering (`test/host/m0_host_screenshot.png`).
  Proves the library has no a5000 dependency (display = PPM stub or SDL, camera = fake).

## 5. Still remaining (after M1 / observation deferred)
- **Rigel composited screen dump in app mode + SDCom connect=0**: needs confirmation in a session that enters normally via the launcher (interrupted by the engine oops this time).
  The binary is proven by the standalone run — only "app-mode observation" remains.
- Rigel blend/opacity fields, whether premultiplied (TRACKB §1.7).
- 0x1000 OpenCamera/0x1002 GetParameters: OpenCamera changes state, so excluded from M0 (to M1 live view).
- Baked font/icon atlas (`uicore/gen`, output of a different work branch) exists. M0 uses the built-in 5x7 font (firmware-derived assets are outside M0 scope).
  Switching the canvas to `uicore/gen` would apply the stock fonts/icons.

## 6. Reproduction procedure (emulator)
Prerequisites: in `emulator/`, `A5K_QEMU=<qemu-m0c>`, a pristine NAND copy, ports 46560–46569.
1. Boot: `A5K_SHELL=46561 A5K_NAND=<clone> A5K_QEMU=<q> ./run.sh -display none -monitor tcp:127.0.0.1:46560,server,nowait -M usb-socket=127.0.0.1:46562`
   — **do not poke the UART shell during boot** (access before the RT kernel stabilizes triggers an engine oops). Wait quietly ~110s.
2. (Deploy) PMCA `install -d socket -f <launcher.apk>` → App List → launch A5K UI.
   Or (binary verification) `a5kshell push liba5kui.so a5kui; push liba5kctl.so a5kctl` →
   `busybox chroot /android /system/bin/sh -c "LD_LIBRARY_PATH=/system/lib /a5k/a5kui --emu" &` → `cat /android/a5k/a5kui.log`.
3. Keys: `busybox chroot /android /a5k/a5kctl key 106` etc. Screenshot: `a5kctl shot /a5k/shot.ppm` → `a5kshell pull`.
4. Shutdown: `kill -TERM $(cat /android/a5k/a5kui.pid)` → confirm it is gone from `ps`.

## 7. Brick safety (CLAUDE.md §1)
No contact with flash/`/usr`/`/system`/Backup.bin. Everything is either (a) the normal app install area or (b) tmpfs `/android/a5k`. libsdcom object size `static_assert`,
SIGSEGV/BUS/ILL/FPE/ABRT/TERM/INT/HUP → disconnect + display release + `_exit`. SDCom is volatile engine state (recovers on reboot). **Brick risk 0.**
