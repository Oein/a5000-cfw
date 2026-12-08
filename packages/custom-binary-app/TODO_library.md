# Settings item implementation TODO library

A work list for implementing **every item of the settings menu** of the a5000 custom UI through RE.
Device verification comes after the camera is back (it is currently down due to lack of RAM). All code is judged by passing the build and the API10 check.

## Risk classification (important)
| Path | Persistence | Brick risk | Response |
|---|---|---|---|
| **Camera.Parameters** | RAM | None | Implement right away (ENUM/BOOL/RANGE) |
| **CameraEx.ParametersModifier** (native) | RAM | **Almost none** (recoverable by reboot) | Implement behind the EXP gate (unattended-test safety device); can be aggressive |
| **didep.Settings** (system setters) | Partly permanent | Low to medium | EXP gate |
| **Backup NVRAM** (/setting/Backup.bin) | **Permanent flash** | **High (real brick)** | Forbidden by default. If truly necessary, only in person after securing a NAND backup + recovery path |

## Implementation mechanisms (A5kSettings Item type)
- ENUM/BOOL/RANGE: directly via Camera.Parameters
- EXP: native; works only if the key is put into the `EXPERIMENTAL_ENABLED` set (default OFF)
- INFO: read-only display
- ACTION: runs an action such as the gallery (MainMenu.Host.onAction)
- PREF: app behavior (SharedPreferences) — GridOverlay etc.

---

## 📊 Status (2026-11-13): 140 implemented / 0 TODO — all items handled
21 newly implemented this session (all pass the build and API10, safe by default):
DISP button · MF assist / focus-magnify time · custom key · MOVIE button · AEL · About · **auto review** · **protect** · **print order (DPOF)** · **audio recording** · shooting tips · **audio signals (beep)** · **volume** · app list · certification logos · **exposure guide** · **file format** · **recording settings** · **rotate** (Sony `rotateImage` real API) · **monitor brightness** (WindowManager window brightness, lower bound clamped) · (+ playback Fn action menu: protect/rotate/print order integrated)

### Remaining 26 (the 8 without a control API are honestly implemented as "unsupported + reason" INFO items → 114/26)
Items without an API (AF illuminator · shooting without lens · peaking x2 · zebra · REC folder x3) are implemented not as empty TODOs but as **INFO items that show "unsupported on this device + reason", as a real camera would** (info-na-*). They do not claim to work = no fabrication.
Remaining 26 = 4 capture subsystems (panorama x2 / auto framing / self-portrait camera; future work that the device could implement) + 22 excluded for risk (wireless = loses connection, format/DB = data destruction, PAL · language · region · reset = NVRAM brick, HDMI/USB = hardware verification).

### (Earlier) API surface + firmware binary scan classification
Scope checked: javap (ParametersModifier · CameraEx · didep.Settings · ScalarProperties · ScalarInput · MediaRecorder.Parameters · AvindexStore · AvindexContentInfo · AnalizedData · FocusLightStateListener) + **firmware binary param key scan** (libcamera*.so, sony.cameraex.odex). This is the ground truth for camera capabilities.
> Through this scan, wind noise reduction was **implemented after discovering** the key `microphone-wind-noise-reduction` (sony.cameraex.odex) (x-wind-noise EXP). The same scan **confirms the absence** of the keys below.
- **Excluded by conditions (brick/region/destruction/wireless)** ~22: all wireless (transfer · NFC · WPS · AP · SSID · WLAN · airplane · device name), format, DB restore, upload, PAL/NTSC, HDMI x2, USB x2, language, region, settings reset
- **Absence of control means confirmed (all 3 surfaces exhaustively checked)**: AF illuminator · shooting without lens — no control path in Camera.Parameters (firmware binary scan) · CameraEx/ParametersModifier (javap) · **didep.Settings (all methods enumerated with a stub: the only setters are setAutoPowerOffTime/setKeyLock/setTouchPanelEnabled)**. For the AF illuminator only `setFocusLightStateListener` (state observation) exists
> I first said didep.Settings had "none" based on the failure of odex javap, but that was invalid evidence — I re-confirmed by actually enumerating all methods with the /private/tmp/omstub stub (the lesson repeated: enumeration failure ≠ absence).
- **Peaking x2 · zebra — confirmed impossible at the data-structure level**: no setter + the only analysis callback `PreviewAnalizeListener.onAnalizedData(AnalizedData)` has `AnalizedData` containing only a `Histogram hist` (no spatial information). Peaking = positions of focus edges, zebra = positions of overexposed regions; both require per-pixel/region spatial data → fundamentally impossible with this firmware API
- **Absence of write API confirmed**: REC folder / new folder / folder name — AvindexStore has only getRecordDirectoryNum (read), and the exhaustive enumeration of didep.Settings also has no folder setter. The native capture decides the directory
- **Feature development needed (no capture pipeline / mode API)**: panorama x2 (sweep mode not exposed), auto framing, self-portrait camera (no LCD flip event in ScalarInput)
- **Implemented (isolated branch)**: tile menu (a `tileMode&&focus==0` guard branch at the top level of render(), off = existing path unchanged, LinearLayout weight grid, unverified UI to be checked after power recovery), demo mode

> Rotate · brightness · auto review · audio · movie format were first judged "impossible" but I found real APIs and **implemented** them (7 items). Lesson: before saying "impossible", check alternative API surfaces and callback data structures too. The remaining items above are the result of that check **carried through to the data-structure level** (AnalizedData = histogram only, etc.).
> Note: AnalizedData.hist is insufficient for peaking/zebra, but a **histogram display** (not a TODO) is possible — worth considering adding to the DISP mode after power recovery.

## ✅ Implemented (build-verified, awaiting device verification)
- All camera shooting settings (image quality / drive / flash / focus / exposure / WB / color / picture effects etc.) — Camera.Parameters
- Native advanced (EXP, gated): SteadyShot, movie SteadyShot, Cinematone, APS-C, ND filter, Lock-on AF, silent shooting, power-save time
- Info (INFO): firmware version, model, MAC, UI version, current time, media free space
- Playback (ACTION→gallery): view/index/slideshow/zoom/delete (confirmation UI)
- App (PREF): grid lines (GridOverlay), **DISP button (info display cycle)**, **MF assist / focus-magnify time (auto exit)**, **custom key (C/Fn button mapping)**, **MOVIE button (movie mode gate)**
  - All reuse only existing verified paths: setVisibility(INVISIBLE), handler.postDelayed+magnifier.stop, magnifier.cycle/existing picker, toggleMovie guard. No new rendering.
- Native EXP addition: **AEL (setAutoExposureLock off/on/spot)** — existing EXP pattern, default gate OFF.
- Info (INFO): added **About (app name/version/OM)**.
  - All build- and API10-verified without a device; only behavior verification is pending.

---

## 🔜 Implementation targets (by RE path)

### A. More CameraEx.ParametersModifier (RAM, safe — can be implemented right away as EXP)
There are more configurable native setters. All to be added behind the EXP gate:
- [ ] setMultiShootNRMode / setMotionShotMode (bool)
- [ ] setISOAutoMax / setISOAutoMin (int RANGE) — auto ISO range
- [ ] setIsoAutoMinShutterSpeedMode / Value — auto ISO minimum SS
- [ ] setPictureEffect*EffectLevel (HDRArt/Illust/SoftFocus/RoughMono/WaterColor) — int levels
- [ ] setPictureControlExposureShift, setProColorMode, setRawRecMode (compress/uncompress)
- [ ] setZoomDriveType (auto/optical/digital), setFlip, setIntervalRecTime
- [ ] setWhiteBalanceShiftMode/CC/LB, setSharpnessGain(Mode)
- [ ] setSlowShutterLiveviewMode, setShootingPreviewMode (x-shooting-preview already has code only; add to the catalog)
- [ ] Movie: file format / recording settings — need to check setPictureStorageFormat/setRawRecMode and movie-related params
- Note: EXP is RAM so it is not a brick. Turn them on one at a time and check only the actual behavior/side effects.

### B. didep.Settings system (many getters / few setters)
- [ ] setAutoPowerOffTime (power save) — **done (EXP)**
- [ ] setKeyLock, setTouchPanelEnabled (a5000 has no touch) — setters exist
- [ ] Read-only display (INFO): getGridLine, getAutoRotate, getDeleteConfirmationMode, getMovieButtonMode, getIndexThumbNum, getDispMode, getHDMIOSDOutput, getDateFormat — show current values. The code→label mapping needs the values of nested enums (Settings$AutoRotate etc.) to be checked
- [ ] Format: didep.Media.executeFormat()/exitFormat() — **destructive** (deletes data). Confirmation UI + gate required
- [ ] Volume: AudioManager or the Sony path — needs investigation

### C. App features (PREF + app integration, RAM-safe but needs implementation)
- [x] MF assist / focus-magnify time — **done**. focus-magnify-time PREF (no-limit/2s/5s). While FocusMagnifier is magnifying: postDelayed→stop, timer reset on every pan/center, cancelled on MENU/exit.
- [x] Custom key (C button) — **done**. custom-key PREF (off/magnify/drive/mode/disp). In onCameraKeyUp, ISV_KEY_CUSTOM(588)/CUSTOM1(622)/FN(520) → dispatch to existing functions.
- [x] DISP button — **done**. disp-mode PREF (all/none). ISV_KEY_DISP(608) → toggles ShootingOsd.setInfoVisible (top header + bottom exposure info), kept in SharedPreferences.
- [ ] Auto review — show the last photo for N seconds after shooting. Needs CameraControl capture flow integration + bitmap overlay rendering (new rendering → not started before device verification).
- [ ] AEL on half-press — integrate into the AF half-press path. Needs a half-press state transition hook.
- [ ] Exposure setting guide — overlay toggle (new rendering → device verification needed).

### D. No means of implementation at all (confirmed — javap verification 2026-11-13)
- [ ] Peaking (level/color), zebra pattern — ParametersModifier has **no** setPeaking/setZebra (confirmed by exhaustive javap). Sony's firmware draws directly on the live view, but that setter is not exposed in this API. The path for the app to read frames is also blocked because they are SurfaceView push-buffers. → **Impossible with current means.** Only isSupportedPreviewAnalize() exists (no setter).
- [ ] AF illuminator — no corresponding setter in ParametersModifier/Camera.Parameters.
- [ ] Auto review — **the app has no capture-complete signal** (the physical shutter is handled directly by the firmware's burstableTakePicture and the app is not notified). To obtain a reliable trigger, investigating the native shutter flow on the device must come first. Speculative polling is forbidden.

### E. Playback actions (file modification — caution)
- [ ] Delete — **done** (gallery confirmation UI)
- [ ] Protect — DCF attribute / read-only. PhotoLibrary extension needed
- [ ] Rotate — modify EXIF orientation or re-encode (file modification)
- [ ] Print order (DPOF) — create .MRK file
- [ ] Display rotation, view mode — display settings

### F. Shooting modes themselves (big work)
- [ ] Panorama (sweep) size/direction — implementing the panorama capture mode must come first
- [ ] Auto framing — implementing the capture feature must come first

### G. Wireless (risk of losing the dev connection — in person only)
- [ ] Smartphone/PC transfer, NFC, WPS, WLAN test, device name, airplane mode — WifiManager/Sony API, needs investigation

### H. Permanent settings/region (Backup NVRAM — brick risk, excluded by default)
- [ ] Premium Auto (virtualModeDial) — Backup. In person only after securing a NAND backup + recovery path
- [ ] PAL/NTSC, language, region, settings reset — permanent/region. Excluded, or extreme caution

---

## Separate: video playback overlay
MediaPlayer playback is implemented (prepareAsync). The live view occupies the single hardware overlay → currently fails gracefully. Releasing the live view surface causes a hang (confirmed). **In-person test needed**: try reusing the live view surface + making the root transparent.
