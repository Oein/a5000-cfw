# Settings key ↔ SDCom parameter conversion table (NATIVE_PORT_PLAN gap R1)

Data: `app/docs/settings_sdcom_map.tsv` (386 rows, columns = setting_id / android_key / android_value / sdcom_paramId /
sdcom_value / source / verified / notes). This document explains how the table was built, coverage, value encoding, and items with no SDCom path.
Unconfirmed content is marked `[?]`. 2026-11-15, firmware 1.10.

## 1. Summary of conclusions
- **The conversion lives in one place, the HAL.** `CameraHardwareDiadem::s_paramTable` in `android_libcamera.so` (`/system/lib/libcamera.so`)
  (0x2a848, 16 bytes × 133 entries) is the entire table. Entry i = SDCom paramId **256+i**.
  `convertFromCamParams` (0x23920) converts `Camera.Parameters` into SDCom Int/IntArray parameters with this table, and
  `setParameters` (0x21d10) sends them as **0x1003 CameraSetParameters**. `getParameters` sends **0x1002** and uses the same table
  in reverse (`convertToCamParams` 0x23dcc). The supported lists (`*-values`, `min-*`/`max-*`) arrive via **0x100a**
  (`s_supportedParamsTable` 0x2b098, a separate id space starting at 256).
- **The values carried over SDCom are "A-side" values.** enum = the **index** into the HAL string list, bool = 0/1, int = the number as is,
  IntArray = CSV integers. Converting to engine values (D) is done by ScalarDaemon (§4). The native a5kui just sends
  A values exactly as the HAL does. D values are noted only for reference in the table's notes.
- **Emulator dynamic verification result**: across 13 0x1002 snapshots (before/after changing settings), the 0x1002 integers of **101 parameters**
  matched the app's `Camera.Parameters` strings per this table, with 0 mismatches (9 special types differ only in format, §5).
  Via the set path (10 app `POST /api/camera` calls + 24 `sdprobe 0x1003` calls), **30 (paramId, value) pairs** were verified by set→get.
- **Issues found on the app side** (code changes are out of scope, report only): (1) The app's 5 ENUMs (`quick-af`, `mulit-shoot-nr-iso`,
  `digital-zoom-type`, `prv-mag`, `color-depth-type`) have only `*-values` in the HAL and **no settings key**. The app's
  `p.set(key)` is dropped by the HAL, and the current value is always absent (`--`). (2) The ParametersModifier methods called by `x-tracking-focus` (included in EXPERIMENTAL_ENABLED),
  `x-nd-filter`, `x-silent-shutter`, `x-raw-rec`, `x-motion-shot` **do not exist** in the a5000
  `sony.cameraex` (only in the OpenMemories stubs) → `NoSuchMethodError` on the real device (an Error, so it is not caught by
  `catch (Exception)`) [? need to confirm on the real device whether the app crashes]. (3) `x-wind-noise` is an audio key, not a camera key, so
  putting it in `Camera.Parameters` gets it dropped. (4) `VIDEO_ENCODING_BIT_RATE_STD` used by `movie-quality=std` is not in the a5000 list.

## 2. Method
### 2.1 Static
| Target | What was extracted | Tool |
|---|---|---|
| `nflasha16/lib/libcamera.so` | `s_paramTable` 133 entries {key char*, type, values char**, count}, `s_supportedParamsTable`. Key/value strings resolved via `.rel.dyn` R_ARM_ABS32 (→ `CameraParameters::KEY_*` in `libcamera_client.so`) and RELATIVE | Custom ELF parser (`python3 -I`), IDA decompile (`re/ida/scalar/android_libcamera.so.c`) |
| `/usr/lib/libScalarDaemon.so` | `CommandProcessorCameraSetParameters::s_ADParamKeyConvTable` (0x1590e0, 20B × 111) = {paramId, engine key, kind, conversion table id, storage variable}; `g_ConvParamKeyTable` (0x168000, 12B × 81) = {conversion table id, (D,A) pair array, count}. The count is 0 in the file and filled by a static constructor (near decompile 0xe5bf4 `dword_168008 = 19` …) | Same parser + decompile |
| `framework/sony.cameraex.odex` | The `Camera.Parameters` keys and constant strings used by each `CameraEx.ParametersModifier` setter. The odex header is `dey\n100` (Sony variant), so the copy's header was changed to `036` and then de-odexed with baksmali 2.5.2 | baksmali (jadx fails on the bodies because of quick instructions) |
| `libaudio.so`, `libmediaplayerexservice.so` (+`libmediaex.so`) | Audio (`microphone-*`), movie (`output-format` etc.) HAL tables | Same parser |

### 2.2 Dynamic (emulator, real device not used)
- A copy of `qemu-system-arm-sgc1m`, a pristine NAND clone per run, ports 46520~46522.
- Install the Track A debug APK over USB (PMCA `install -d socket`) → MENU → Application → Application list → launch a5000 UI
  (only in this state does `sdprobe connect(0x1540432,12)` return 0; without the app it is -5 — same as the real device).
- In the guest: the existing `app/native/sdcom/SDPROBE` (0x1002 read, `0x1003:52=0,<id>=<v>` write) and a temporary static HTTP client
  (a musl static binary built with zig, existing only in scratch) call the app's `/api/camera/params` (=`Camera.Parameters.flatten()`) and
  `POST /api/camera`. At every step 0x1002 + params were captured together and cross-checked against the table.
- Note: launching ILCE Remote directly with `am start` made the app die with a null write and get caught by Sony's exception monitor (`Exception>`). Launching via the launcher
  works normally. Once, an av-cam (LIRO) exception also occurred while idle (appears to be the existing `RE_ENGINE_OOPS` family).

## 3. Coverage (A5kSettings.CATALOG 140 items)
| Type | Count | SDCom path |
|---|---|---|
| ENUM/BOOL/RANGE | 53 | **48 = direct 0x1003 parameters** (all paramId·values in the table). 5 are virtual keys (§6.1) |
| EXP | 6 (+13 EXP_VALUES definitions) | `x-steadyshot`→331, `x-movie-steadyshot`→372, `x-apsc`→350, `x-cinema-tone`→373, `x-shooting-preview`→333, `x-ael`→329, `x-hdr-level`→275 go via 0x1003. `x-wind-noise` is 0x3100 (audio). 5 have no path on the a5000 (§6.2). `x-sys-poweroff` is didep.Settings |
| PREF | 19 | App's own settings. Exceptions: `movie-format`/`movie-quality` → 0x300a MovieSetParameters (1792~1796), `movie-audio` → 0x3100 (1024) [?] |
| INFO / ACTION | 46 / 16 | Not SDCom 0x1003 (§6.3) |

The table has 68 distinct SDCom paramIds. 0x1003 parameters that the app catalog does not use (lens-correction details 307~315,
WB shift 374~376, RGB matrix 377~378, sharpness gain 386~387, color depth 379~384, `pe-*-level`, bracketing details
319/321/324/325/327, `camera-gain` 371, `face-frame-rendering` 303, `auto-wb-lock` 305, etc.) are also covered; the full `s_paramTable` is
in the scratch dump, and the encoding rules are the same as §4.

## 4. Value encoding
### 4.1 0x1003 message format (exactly as HAL `setParameters`)
1. **The first parameter must be Int id 52 (0x34) = `atogachi-mode` (0/1)**. ScalarDaemon `CommandProcessorCameraSetParameters`
   applies nothing if the first parameter is not 52 (`SyncProcessor::extractSDComMessage` 0xf5d90: `getId(first) != 52 → return`). If 1, it is
   `s_bForceSetMode`.
2. Then include only the parameters to change (the HAL also sends only keys present in `createEmptyParameters`). Multiple may go in one message.
3. Response: Int id 1 (result), Int id 90. The HAL stores the id 90 value (`this+120`). On the emulator, a successful set returned id1=0,
   and a set ignored due to mode also returned id1=0 → **the result code cannot tell you whether it was applied, so re-read with 0x1002 to confirm.**

### 4.2 By type
| HAL type | SDCom parameter | Value |
|---|---|---|
| 1 enum | Int (type 1) | Index into the HAL string list. E.g. whitebalance `daylight`=4, `shade`=7, `color-temp`=15 |
| 3 bool | Int | `"true"`=1, otherwise 0 |
| 4 int | Int | The `getInt` value as is (ISO = number 100/400…, 0=AUTO; EV = 1/3-step integer −9..9; color temperature = K) |
| 5 intarray | IntArray (type 5) | `"a,b,c"` → [a,b,c] (`color-select-channels` 302, `rgb-matrix` 378) |
| 10 special | — | 256 `picture-size` → IntArray [w,h] (`getPictureSize`); 317 `focus-point-x` → IntArray [x,y] (merges the x/y keys). 268 `shutter-speed-nume`, 347~349 `max-mag-*`, 357~369 `image-pixel-size-*` are **read-only** (log only on set) |
| 0 none | — | 288 `auto-review-time`, 289 `picture-destination`, 337/339~342 UNDEFINED: not sent by the HAL |

### 4.3 ScalarDaemon side (reference, not a5kui's job)
`s_ADParamKeyConvTable` kind: 1 = A→D using the (D,A) pairs of `g_ConvParamKeyTable[conversion table id]`, A not in the table is **rejected**
(`convertAtoDValue` returns 1); 2 = integer as is; 4/5 = dedicated handling (jump table 0xf6e66, e.g. ISO uses
A=ISO number in conversion table 5); 0 = ignored (258, 262, 289). The table notes' `SD s_<variable> D=<n>` / `NOT in conv table -> rejected` refer to this.
For WB, all of the HAL list within A 0..16 is in the conversion table (including underwater; per-model support is separate).

### 4.4 Interdependencies (observed dynamically)
- **Items locked by scene mode (263)**: in `landscape`, sets of WB·ISO·EV·DRO·creative style·picture effect are not reflected in 0x1002.
  After switching to `aperture-priority`, the previously sent WB 4, ISO 400, EV 3 appeared all at once (along with per-mode remembered values 272/304/318/320/355/388 also changing).
- While picture effect (286) is on, a set of color-mode (282) is ignored. With RAW (330=1,2), picture-effect sets are ignored (succeeded after 330=0).
- Setting self-timer (328)=2 changed drive-mode (318) from burst to single.
- Once, 282=3 was reflected and then reverted to 1 on the next read [? app re-apply or engine].
⇒ a5kui should default to "set → re-read 0x1002 → update UI", and do a full re-read after a mode switch.

## 5. Dynamic verification details
- Read path: 0x1002 integers ↔ `Camera.Parameters` strings matched in every snapshot across 101 parameters. Special types differing only in format:
  256/358~367 (IntArray [w,h] ↔ `"WxH"`), 268 (`[n,d]` ↔ nume/deno two keys), 317 (`[x,y]` ↔ x/y two keys).
- Set-path verified pairs (table `verified=dyn(set+get)`): 260={4,7,15}, 263=18, 266={3,−3}, 269=400, 270=2, 272=0, 280=5500,
  281=−1, 290=2, 283=2, 286=1, 304=1, 306=1, 318={0,1}, 328=2, 329=1, 330=0, 333=3, 335=2, 344=1, 350=0, 351=1,
  355=2, 356=0, 388=0, 282=3.
- Sets not reflected on the emulator (`dyn(rejected)`, cause [?]): 331=2 (anti-blur onetime, presumably no OSS lens),
  336=1 (multi-shoot-nr), 370=2 (flex-spot size), app `focusMode=auto` (no AF lens), app `liveViewEffect` (332 unchanged).
- The a5000 supported lists (`*-values`, min/max) reported by the emulator are attached in the notes as `a5k-supported` / `not in …-values on a5000`.
  E.g. whitebalance 13 kinds (no fluorescent/twilight/underwater-blue·green), color-mode 7 kinds, flash-mode
  auto/on/off, image-aspect 3:2/16:9, focus-area-type multi/center/flex-spot/local/spot/wide, burst-drive-speed low only.
  [? some ranges such as saturation −16..16, max-pe-rough-mono 0 may differ from the real device — re-confirm with 0x100a on the real device]

## 6. Items with no SDCom 0x1003 path and what is needed
### 6.1 Virtual keys (app ENUMs but no HAL settings key)
| App key | Actual path |
|---|---|
| `quick-af` | `CameraEx.setQuickAutoFocus` → HAL `sendCommand(0x1000001C)` `setQuickFocus` → **0x1006 CameraAutoFocus** + Int 66 (0x42): af_wiae→0, af_woaf→1, afc_woaf→2. This is an AF trigger, not a stored setting. The menu's "pre-AF" stored value is [? Backup prop candidate] |
| `mulit-shoot-nr-iso` | Only the value list (ISO) exists. Multi-shoot NR = 336 `multi-shoot-nr` + 269 ISO [?] |
| `digital-zoom-type` | `setDigitalZoomMode` → 344 smart / 345 super-resolution / 346 precision (bool). Magnification via 0x1030 CameraSetDigitalZoom + Int 102 (≥100), release 0x1031 |
| `prv-mag` | 353 `prv-mag-mode` bool + 354 `prv-mag-time` int. Real-time magnify is `setPreviewMagnification` (native command) [? msgId] |
| `color-depth-type` | `setColorDepth(c,n)` → 379~384 `color-depth-<color>` int −7..7 |

### 6.2 No path at all on the a5000
`x-nd-filter`, `x-tracking-focus`, `x-silent-shutter`, `x-raw-rec`, `x-motion-shot`: the a5000 `sony.cameraex` has no such methods
and the HAL `s_paramTable` has no matching keys. No 0x1003 path natively either [? whether other messages exist was not investigated; the feature is probably absent on this model].

### 6.3 Channels other than 0x1003
| Item | Channel |
|---|---|
| `x-wind-noise` | 0x3100 AudioSetParameters, param 1025 `microphone-wind-noise-reduction` off=0/on=1 (no "auto") [? id: presumed from the order 1024/1025 in the Audio AD table] |
| `movie-audio` | 0x3100 param 1024 `microphone-enable` false/true [?] (the app handles it via `setAudioSource`) |
| `movie-format` / `movie-quality` | 0x300a MovieSetParameters: 1792 output-format AVCHD/MPEG4, 1793 video-size, 1794 video-aspect, 1795 video-enc-bit-rate LP/SP/HQ/FS/FH/FX/PS, 1796 frame-rate 60i…24p. `std` is not in the list |
| `x-sys-poweroff` | didep.Settings → natively a Backup prop [? propId, `re/static/bkid_whitelist.md`] |
| SS / aperture | 0x101a / 0x1019 etc. (not settings parameters). 267/268 are 0x1002 read-only |
| `info-na-*` (zebra, peaking, AF assist light, language/region/PAL, HDMI, USB, REC folder) | Backup prop or VDF/system services (CLAUDE.md §5, `bkid_whitelist.md`) |
| `sys-*` ACTION, playback items, Wi-Fi | Each is a system service/file operation (NATIVE_PORT_PLAN §2, §5) |
| PREF (grid, DISP, beep, brightness …) | App-internal state, no SDCom needed |

### 6.4 App value label mismatches (rows marked `app value label only` in the table)
The app's VAL table has labels for strings the HAL does not have: image-size `middle` (HAL `midium`), flex-spot `s/m/l` (HAL
`small/midium/large`), burst-drive-speed `mid/hi` (HAL `middle/high`), color-mode `bw/night-scene/autumn-leaves`
(HAL `mono/night/red-leaves`), flash-mode `slow-sync/rear-sync` (flash-type values). The real choices come from `*-values`,
so behavior is unaffected and only labels are missing. `jpeg-quality` is an int (50/25) in the HAL but the app labels are extrafine/fine/standard.

## 7. Open items [?]
1. The meaning of 0x1003 response id 1/id 90 (cannot distinguish success/ignored). The HAL has a branch that treats id1==0 as an error, so the interpretation is mixed.
2. Whether the 5 rejected cases above are emulator limits or real constraints — confirm on the real device.
3. Id assignment of Audio 1024/1025 and Movie 1792~1796 (need to confirm ids against HAL `convertFromCamParams`) and dynamic verification.
4. Native message ids of `setPreviewMagnification` / `setColorSelectToChannel` (libcameraex_jni → HAL sendCommand code).
5. Backup propIds of stored settings such as pre-AF and power-save time.
6. Whether some range values in the emulator's supported lists (saturation ±16 etc.) match the real device.

## 8. Reproduction
scratch (`re-r1/scripts/`): `dump_paramtable.py` (HAL table), `dump_sd_tables.py` + `conv2.py` (daemon tables), `xcheck.py`
(0x1002↔params cross-check), `gen_map.py` (generates this TSV). De-odex: after patching the odex copy's header to `036`, `baksmali x -a 10 -d <framework copy>`.
Decompile/de-odex outputs were not put in the repository.
