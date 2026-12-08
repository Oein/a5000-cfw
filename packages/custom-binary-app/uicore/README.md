# libuicore — Model-independent UI core

> Purpose: keep the a5000's custom camera UI logic (loop, graphics, widgets, screen stack, app controller) at **zero platform dependency**,
> so that it can later be ported as-is to the a6400 (no SDCom, Rigel, or Android at all; controlled by an im.elf RAM mod loader — `cfw/docs/A6400_PORTABILITY.md`).
> The core lives in the `uicore::` namespace. A C++ subset (`-fno-exceptions -fno-rtti`, no STL dependence),
> and it compiles with bionic gcc / glibc gcc / host clang alike.

## Directories
```
app/native/
  uicore/                  libuicore.a (this library) — platform headers must not be included
    include/uicore/        public interface (platform.h, app.h, screen.h, canvas.h, action.h, keymap.h, types.h, log.h)
    src/                   implementation (app, canvas, screen_test, keymap, action, log) + font_data.h (built-in 5x7 font)
    common.mk  Makefile    TARGET=host|ndk|cross -> build/<TARGET>/libuicore.a
  platform/
    a5000/                 a5000 adapter + main + launcher (APK). Rigel display · event0 input · SDCom camera control · chroot/bionic
    host/                  host simulator adapter (SDL2/PPM + fake camera) — proves the library does not depend on the a5000
    a6400/                 (STUB) keymap only. Adapter to be added after capturing the buttons
    common/                ctl socket (a5kctl), PPM stub display — shared by platforms (not core)
```

## Core ↔ platform boundary (`uicore/platform.h`)
The core talks to the outside only through the pure virtual interfaces below. The platform builds the implementations and passes them to `App::init` in a `Platform` struct.

| Interface | Role | a5000 implementation | a6400 (planned) |
|---|---|---|---|
| `Display` | Back-buffer (Canvas) composition/display, dirty rect, size/format | Rigel UX_DEBUG_CLIENT window (`ws_hal_*`/`rgl*`) | grm_gles/dmpgles2 or im.elf window path |
| `Input` | Blocking poll of raw key/touch events | event0 (ISV) + ctl socket | im.elf input hooking |
| `CameraControl` | Setting get/set (catalog id), shutter/AF/zoom/exposure steps, info reads | SDCom (ScalarDaemon) | im.elf internal messages/hooking |
| `Storage` | prefs/file persistence | tmpfs flat files | RAM/files |
| `Clock` | `nowMs()` | gettimeofday | same |
| `Log` | One-line log sink | file + stderr | same |

The core **does not init `Display`/`Input` directly** (the platform main handles backend fallback). The core retries the camera connect.

## Input = abstract ACTIONs (not physical keys)
Screens **do not know physical keys.** They consume only `uicore::Action` (NAV_UP/DOWN/LEFT/RIGHT, CONFIRM, BACK, MENU, PLAYBACK,
SHUTTER_HALF/FULL, MOVIE_REC, DELETE, DIAL_MAIN_CW/CCW, DIAL_SUB_CW/CCW, ZOOM_T/W, FN, CUSTOM_1..5, TOUCH).
- The platform provides the **physical raw code → Action** binding table as **data** (the static `Binding[]` in `platform/<model>/keymap.cpp`).
- `Binding{ raw, context, action }`. `Context` (GLOBAL/SHOOTING/MENU/PLAYBACK) provides **per-context mapping**
  (e.g., wheel rotation = NAV in menus, exposure change on the shooting screen). `CTX_GLOBAL` is the fallback for every context.
- The core's `KeyMap` resolves an Action from (raw, the active screen's context). Priority: user override → (raw,ctx) → (raw,GLOBAL).
- User remapping/custom keys are `KeyMap` overrides (added at runtime), loaded/saved to `Storage` (key prefix `keymap.`).

### How to add buttons for a new model
1. Fill in that model's **physical code → Action** table in `platform/<model>/keymap.cpp`. Reuse the existing Action vocabulary
   (front dial→DIAL_MAIN, rear dial→DIAL_SUB, C1..C3→CUSTOM_1..3, AEL/AF-ON/Fn/touch, etc.). Even if the buttons differ, **the screens and core stay the same**.
2. If contexts differ, add `CTX_*` rows (shooting/menu/playback).
3. Capture the raw codes with input hooking on the real device/emulator and enter them (for the a5000 see CLAUDE.md §5 + TRACKB_RUNTIME; trash = 595).

## Adding a new platform (a6400 example)
1. Create 6 adapters in `platform/a6400/`:
   - `display_*` (grm_gles/dmpgles2 or an im.elf window), `input_*` (im.elf input hooking → raw events),
     `camera_*` (`CameraControl` via im.elf internal messages/hooking — no SDCom), `sys_*` (Clock/Log/Storage), `keymap.cpp`, `main`.
2. In `main`, put the adapters into `Platform` and call `App::init(opt, plat)` → `app.run()`.
3. Build: add a target to `uicore/common.mk` or reuse the existing ndk/cross targets. **No changes** to the core/screen code.
4. Currently `platform/a6400/keymap.cpp` is a TODO stub (physical codes not yet determined). See `cfw/docs/A6400_PORTABILITY.md`.

## Build
```
# host simulator (PPM; SDL window with SDL=1)
app/native/build.sh host           # or make -C platform/host [SDL=1]
# a5000 bionic ARM (docker a5k-ndk) → platform/a5000/build/ndk/{a5kui,a5kctl}
app/native/build.sh a5000-ndk
# launcher APK (bundles the ndk binaries + assemble + API10 check)
app/native/build.sh launcher
```
For detailed M0 run/verification procedures see `app/docs/M0_STATUS.md`.
