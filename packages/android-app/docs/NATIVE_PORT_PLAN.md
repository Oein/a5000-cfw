# Track B native porting plan (Java app → native process)

> Written 2026-11-15. Sources: porting-plan analysis (read-only) + reconciled with `NATIVE_DEPLOY.md` (deployment RE).
> Related: `NATIVE_DEPLOY.md` (USB deployment · root execution), `TRACKB_RUNTIME.md` (Rigel/SDCom/input runtime, in progress),
> `emulator/docs/RE_WIFI.md`, `emulator/docs/RE_NFC.md` (in progress), CLAUDE.md §1·§2·§5.

## 0. Reconciled conclusions (resolving conflicts between the two analyses)

| Issue | Deployment RE | Porting plan | **Adopted** |
|---|---|---|---|
| root execution | One-line command via Sony's native debug command service (osal_uipc, same path as Tweak `nativeExec`) → **root outside the chroot** | G-ROOT unresolved | **Resolved**: the launcher sends commands through this service |
| Toolchain | glibc (outside chroot) | bionic (inside chroot) — the Rigel client libraries (`gralloc.diadem.so` `rgl*`, `libdihal.so` `ws_hal_*`, `libma.so`), `libjpeg.so`, `libarbiter_proxy.so` exist only in `/android/system/lib` | **Main UI = bionic**, run as root with `busybox chroot /android /a5k/a5kui` (started via the backdoor). **glibc helper** = glibc-only libraries (`libmpr.so` movie playback etc.) |
| Common | `libsdcom.so`·`libosal_uipc.so` exist on both sides. event0 is also readable from Android `/dev` (Track A `DialReader`) | | |

Key remaining gaps: Rigel UX_DEBUG_CLIENT window composition details (alpha/slots), D2A (state 5) entry conditions, **R1** settings string key ↔ SDCom (paramId, value) conversion table.

## 1. Process layout
```
[Launcher APK dev.oein.a5knative]  Java ~300 lines, minSdk10, transparent theme
   onResume: AppInfoReceive(ABT) notification → engine D2A + receive all keys, swallow all keys
             Via Sony debug command service: copy bundled lib*.so → /android/a5k/ → run a5kui via chroot /android (root)
   onPause:  SIGTERM → a5kui does SDCom disconnect·window release within 10 s
   [temporary] Wi-Fi bridge: expose WifiManager/DirectManager over a unix socket
      │ unix socket /a5k/ctl
[a5kui]  bionic C++ main UI (single-thread poll loop + 1 worker)
      │ unix socket
[a5kmpr] glibc helper (glibc-only things such as libmpr movie playback)
```

## 2. Java app inventory → native counterparts (summary)
`app/camera-ui/.../ilceremote/` 49 files, 12,814 lines.

| Feature | Java API | Native path |
|---|---|---|
| Keys/dial | ScalarInput, event0, AppInfoReceive | event0 EV_KEY = ISV_KEY (CLAUDE.md §5), ABT notification [GAP: trash/Fn/DISP/C codes] |
| Screen | Android View | Rigel `rglCreateWindow("UX_DEBUG_CLIENT",640,480)` + `ws_hal_alloc`×2, software RGBA canvas, logical 853×480 → X ×0.75 squeeze [GAP: alpha/slots] |
| Live view | startPreview, CameraSequence | SDCom `0x1000`/`0x1004`, laid beneath the VDF plane, `0x0604`/`0x0603`; `0x0124`/`0x0127` for MJPEG [GAP] |
| 140 settings | Camera.Parameters, ParametersModifier, didep.Settings | `0x1003`/`0x1002` param 256~388 [GAP R1 conversion table], UIGet* `0x08xx`, native-only ones via Backup prop (EXP gate) |
| SS/F/EV, shutter, AF, zoom, magnify | CameraEx | `0x101a/0x1019/0x102d`, `0x100b/0x100c/0x1008`, `0x1006/0x1007`, `0x102e/f`, `0x1032/3/6` |
| Events | listeners | `RegisterEvent 0x0001` [GAP: register↔receive ID round trip, StoreImageComplete] |
| Movie recording | scalar MediaRecorder | `0x3000`→`0x300a`→`0x3002/3003` [GAP: mode switching] |
| Gallery | AvindexStore, OptimizedImage | DCIM scan + EXIF thumbnails + libjpeg scaled decode [GAP: IMDB consistency on delete → delete is gated] |
| Movie playback | (impossible in Track A) | a5kmpr: `MprIf::PlayMovie` [GAP: arguments · VDF ownership] |
| Battery/temperature/orientation | BatteryManager etc. | `0x0706` temperature [GAP: battery · orientation osal path] |
| Wi-Fi / HTTP API | WifiManager, DirectManager, NanoHTTPD | §5 |

## 3. Architecture
- C++ subset, `-Os -fno-exceptions -fno-rtti`, `-march=armv7-a -mthumb -mfpu=vfpv3-d16` (no NEON).
- Layers: platform (rigel, sdcom, input, backup, wifi, mpr, host simulator) → gfx (software canvas, baked font/icon atlases) → ui (widgets · screen stack, exactly Track A's visual spec, Track A screenshots = golden) → model (CameraState, SettingsCatalog generated from `A5kSettings.java`) → app (MainActivity logic port).
- Event loop: `poll()` over event0, SDCom self-pipe, timerfd, worker pipe, ctl/HTTP sockets.
- Persistence: SD `ILCEREMO/` (same format as Track A), no `/setting` writes, re-apply last settings at startup (to cope with A2D restore).
- Crash safety (CLAUDE.md §1): SEGV/BUS/ILL/FPE/ABRT/TERM/INT/HUP handlers → release events → SDCom disconnect → release windows/buffers → `_exit`. libsdcom object size `static_assert` (IntParam 0x10, IPC 0x44, Msg 0x48). `SD_DRYRUN=1`, `RGL_DRYRUN=1`. State-changing commands need `--allow-write` + EXP gate.
- Memory: a5kui RSS ≤ 6MB (font ~400KB, icons ≤1MB, thumbnails ~1MB, single view ~1.6MB), screen buffers live in MA space. No full 20MP decode.

## 4. Milestones (each stage verified on the emulator)
- **M0** window + keys + launcher + safety net: host simulator, UX_DEBUG_CLIENT test pattern, event0, ABT, signal cleanup, `a5kctl key/shot`, launcher APK. Verification: USB install → run from App List → pattern over stock → `sendkey` log → process cleanup on app exit.
- **M1** SDCom core + shooting OSD: state reading, SS/F/EV/ISO via wheel, half-press AF, shutter, events, settings restore.
- **M2** menu + 140 settings: prerequisite R1 conversion table (static HAL/ScalarDaemon tables + emulator dynamic diff), catalog generator, menu (cascade)/quick bar/modal/picker, automatic set→get sweep.
- **M3** gallery/playback: DCIM, thumbnails, scaled decode, zoom, slideshow; M3b a5kmpr movies (possibly real-device only).
- **M4** live-view integration: layout tracking, magnify, grid, histogram, focus frame, MJPEG.
- **M5** the rest: movie recording, self-timer, drive, review, beep, brightness, Wi-Fi/HTTP (§5), NFC, system actions.
- **M6** standalone (without launcher) · replacement switch-over: do not start until the CLAUDE.md §2 conditions are met.

Emulator limits (current): live view is a test pattern, still capture stalls at the RAW development stage (in progress), no models for lens UART, wheel rotation, audio, Wi-Fi/NFC (RE in progress).

## 5. Wi-Fi (independent of OpenMemories, own design)
**Design decision (2026-11-16): OSD Wi-Fi status = a single 4-state icon (NONE hidden, no space / CONNECTING arcs light up sequentially / CONNECTED 3 arcs full / AP full + "AP" label)**. `CameraState.wifiStatus`, top-right group (remaining shots · Wi-Fi · battery · %), no slot when NONE, arcs/dots with 4x4 coverage AA, the debug text line is not reproduced. Host fake: `A5K_FAKE_WIFI=none|connecting|connected|ap`.

Camera layer: `ath6kl_sdio.ko` + `rootfs_usr/wlan/ath/*` firmware, `wpa_supplicant` v2.0-devel (P2P), `dhcpd`, native WCM `libNetService.so`, Android `libhardware_legacy.so` requests the native CT service (`CT_ID_*`: START_WPA_SUPPLICANT, GET_MAC_ADDRESS, SET/GET_DEVICE_NAME, SET_NETWORK_ENABLE, saved AP, GO credential, WPS PIN …) via osal. Stock services: orb-server (:10000, remote-control WebAPI), DLNA, PTP.

| Stage | Feature | Approach |
|---|---|---|
| W1 (M1~2) | Read status | CT GET family [GAP W-CT queue/format], temporarily `wpa_cli status` |
| W2 (M5) | Station | Temporary launcher Java bridge (`StationMode`), final CT START_WPA_SUPPLICANT. Own supplicant forbidden |
| W3 (M5) | AP (Wi-Fi Direct GO, 192.168.122.1) | Temporary bridge (`AccessPointMode`), final CT GO credential + P2P_GROUP_ADD + dhcpd [GAP] |
| W4 (M5) | Native HTTP server | Replaces NanoHTTPD, all of Track A's `/api/...`, raw streaming, debug API double-gated |
| W5 (M5) | Dev access | `busybox telnetd` when dev settings are on, HTTP PUT upload |
| W6 | Stock wireless features (smartphone/PC transfer, TV, NFC, Smart Remote, WPS …) | Stage 1: hand off to stock screens; stage 2: native after RE of CT/orb-server/DLNA/PTP |

NFC one-touch: designed together with W3 using the results of `emulator/docs/RE_NFC.md`.

## 6. Directories
```
app/native/a5kui/
  Makefile (TARGET=ndk|host), src/{core,platform,gfx,ui,model,app,net,ctl}/,
  helper/a5kmpr.cpp (glibc), gen/ (generated), tools/ (gen_catalog.py, gen_sdcom.py, extract_icons.py, bake_fonts.py; python3 -I),
  assets/ (firmware-derived — do not commit to the public repo), launcher/ (Gradle APK, check-api-level.py), test/{host,emu}/
```

## 7. RE gap priorities
1. Rigel window composition details + D2A conditions (M0) — `TRACKB_RUNTIME.md` in progress
2. R1 settings conversion table (M2)
3. Event ID round trip
4. W-CT protocol
5. DCIM delete vs. IMDB consistency
6. `MprIf::PlayMovie` arguments
7. Battery/orientation/AutoPowerOff osal path
8. Format · DB restore (no method other than in-process → keep disabled)
9. Uncaptured key codes

## 8. Portability: UI core library (added 2026-11-15)
To port to the a6400, the UI core is separated from the platform (`cfw/docs/A6400_PORTABILITY.md`: the a6400 has no SDCom, Rigel, or Android; the entry path is an ivica00-style RAM mod loader + im.elf hooking — confirmed by the user on a real device).
```
app/native/uicore/            libuicore (static library) — zero platform headers
  include/uicore/platform.h   Display / Input / CameraControl / Storage / Clock / Log interfaces
  src/{core,gfx,ui,model,app}/
app/native/platform/a5000/    Rigel display, event0 input, SDCom camera control, crash safety, main → a5kui
app/native/platform/host/     Mac simulator (SDL2/PPM + fake camera)
app/native/platform/a6400/    (planned) im.elf hooking-based adapter
```
- CameraControl is abstracted in units of settings-catalog ids: a5000 = SDCom conversion via `settings_sdcom_map.tsv`, a6400 = per-model mapping table.
- Key codes use platform-neutral codes + per-platform conversion tables.
- Screens consume only **abstract actions** (NAV_*, CONFIRM, BACK, MENU, SHUTTER_HALF/FULL, DIAL_MAIN/SUB_CW/CCW, ZOOM_T/W, FN, CUSTOM_n, TOUCH, etc.). Per-model button differences (a5000: control wheel · MENU/PLAY/MOVIE/trash/zoom lever, a6400: front/rear dials · C1~C3 · AEL · AF-ON · Fn · touch, etc.) are handled only through the **data table** in `platform/<model>/keymap.*` (physical key → action, per-screen-context overrides, saved user remapping).

## 9. Text input (improved over the stock keyboard) — added 2026-11-15
There is no physical keyboard, so settings that need typing require text input, and the stock grid keyboard is slow because you wander across cells in 2D. **Improve on it, don't copy it** (design north star: better controls). An adaptive text-input widget goes in uicore `ui/widgets`.
- **Targets (TEXT input)**: device name (`sys-devicename`), Wi-Fi SSID/password (`info-na-wifi-config`), (if possible) folder name/custom names. Add a TEXT type to the settings catalog.
- **a5000 main approach = wheel-based 1D input + assist**: instead of a 2D grid, scrub a horizontal character strip with the control wheel → CONFIRM to commit. Groups (abc/ABC/123/symbols) switch with FN/left-right, DELETE = backspace. A row of recent values · suggestions · presets at the top (for device name, keep Track A's presets as quick picks + free input). Autocomplete.
- **a6400 = touch QWERTY**: it has touch, so a full QWERTY. Uses the same widget interface (`editText(field, constraints)`), and the platform `InputCapabilities` (has_touch/has_dial) auto-selects the input method → only a capability flag is added to the Input abstraction.
- **Live validation · masking**: check Wi-Fi password 8~63 chars / SSID length while typing, password masking + show toggle.
- **The stock keyboard = functional baseline (reference), not a design goal** (the golden is "the bar to beat").
- Apply paths: device name = CT `SET_DEVICE_NAME`, Wi-Fi credentials = CT/Direct (§5 W3) — re-confirm [?].
