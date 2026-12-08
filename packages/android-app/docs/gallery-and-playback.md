# Gallery · Playback session notes (2026-11-13)

A session of full gallery/playback overhaul for Track A (Android app, `camera-ui/`). Real-device verification was done with telnet/adb + a debug API (:8080) key-injection + screenshot loop.
The deep RE evidence is in `NOTES.md` · `TODO_TRACKB.md`; settings items are in `TODO_library.md`.

---

## 0. Core architecture facts (confirmed in this session)

### HW photo decode = OptimizedImage / OptimizedImageView
- `com.sony.scalar.graphics.OptimizedImageFactory.decodeImage(avindexKey, Options)` → `OptimizedImage` (DeviceMemory = HW memory, not a Bitmap).
- `Options.imageType`: **THUM=1** (EXIF thumbnail 160×120), **SCN=2** (screennail ~1080p), **MAIN=3** (full 20MP).
- Display is via `OptimizedImageView` (SurfaceView/HW YUV overlay) — `setOptimizedImage` / `setScale(float, BoundType)` / `translate(Point, TranslationType)` / `setPivot(Point)` / `setDisplayRotationAngle`.
- **Constraint 1**: There is no OptimizedImage → Bitmap conversion path (only getWidth/Height/ImageFormat/isValid/release). → Showing 12 grid images simultaneously via HW is impossible.
- **Constraint 2**: There is only one HW overlay plane → only "one at a time" OptimizedImage is safe (holding 2 simultaneously hangs). It also contends with the live-view and movie VDF planes.
- Decode key: `avindex://...` (`PhotoLibrary.hwIndexKey(folder, file)` = AvindexStore query). Initialize `AvindexStore.getExternalMediaIds()` before decoding (grain-lab pattern).

### Stock playback strategy (RE confirmed, `rootfs_usr/lib/libObj.so`)
- Stock is **two-stage**: normal single view uses **SCN (screennail) only**, and **MAIN (full) is decoded only when zooming**. (`pbCapSize` caps of 640×480/640×360/1080p, `"Already keep Main YC → ReqDeliver if absent"`.)
- Prefetch (PreCache) + async callbacks + cancelling prior decodes (ClearPriorReadCache) + miss placeholder (setReadingImageCenter).
- Our app **does not adopt** prefetch (because of the HW 1-image constraint, hang), but adopts the 2-stage zoom.

---

## 1. Gallery single view (`Gallery.java`, `HwPhotoView.java`)

| Item | Details |
|---|---|
| **HW decode** | Navigation/fit display **prefers SCN** (more than enough for the 853×480 panel, at a fraction of MAIN's cost). `HwPhotoView.decodeKey` SCN → MAIN on failure. |
| **Progressive loading** | On navigation, keep the previous image + show "Loading", then after a **0.2 s stop debounce** decode SCN → swap. Decodes are skipped during fast scrolling (token). (A thumbnail placeholder in between was tried but made decoding slower, so it was removed) |
| **Center-based zoom** | `OptimizedImageView` default pivot=(0,0) top-left, so it zoomed toward the top-left → **`setPivot(view center)` right before zoom**. (Firmware disassembly evidence: ViewInfo.pivot = Point(0,0)) |
| **2-stage zoom (MAIN swap)** | From 1.7x, decode MAIN in the background → swap silently when ready (SCN screen stays, no "zooming" text). One-at-a-time: the swap (applyImage) bundles SCN release + MAIN set so two exist only momentarily → avoids the hang. STEP 1.15. |
| **pan** | `translate(Point, TRANS_TYPE_INNER)`. Direction inverted (matches the on-screen movement direction). |
| **EXIF overlay** | **OK(ENTER) = EXIF toggle** (not zoom; zoom is the T lever). `F1.8 / 1/1600 / ISO3200` + `35mm / date`. Semi-transparent box at top-left. Persists across photos with values updated; hidden while loading, for movies, and in grid. Data from `PhotoLibrary.details(id)` (aperture/exposureTime/iso/focalLength/date). |
| **HALT prevention** | Repeated `OptimizedImageView.release` (StopRendering) on every navigation destabilized the HAL → died, so changed to `hideHwQuick` (setVisibility GONE only). The actual clear() is once on close/showGrid/movie transition. DB queries (hwKey/orientation) also moved to the io thread. |

## 2. Gallery grid (index) view

| Item | Details |
|---|---|
| **UP bug** | In grid, UP used to exit to single view via `toggleGrid()` → now **moves up a row** (`moveGrid(-COLS)`). Entering single view is only via OK or the T lever. |
| **Page turning** | Aligned **per 12-image page** containing the selected cell (`gridTop = (index/perPage)*rows`). ▶ on the last cell → next 12 (cursor on first cell), ◀ on the first cell → previous 12 (cursor on last cell), UP on the top row → previous 12. No row-by-row scrolling. |
| **Cursor-first loading** | Thumbnails are submitted in order of distance from the cursor (single-thread io → submission order = loading order). |
| **Lightweight thumbnails** | `PhotoLibrary.micro()` source changed from the 1080p screennail → **prefer the EXIF thumbnail (a few KB)**. First cache generation is dramatically faster (no 1080p decode/re-encode). Letterboxing is hidden by CENTER_CROP. Cache `/sdcard/ILCEREMO/THUMB`. |

## 3. Movies

### Thumbnails
- The `.THM` DCF sidecar = a **160×120 low-resolution JPEG** is the source → inherently low quality (not our re-encoding). Limited because there is no 1080p screennail as with photos.

### Playback — **Track A impossible, confirmed** (details `TODO_TRACKB.md §5`)
All 4 paths on the real device caused a **hard device reset**:
1. `android.media.MediaPlayer` (stagefright/OMX)
2. `com.sony.scalar.media.MediaPlayer` + `setDisplay` + `setZOrderOnTop(true)`
3. The above with `setZOrderOnTop` removed (hole-punch)
4. The above with `setDisplay` also removed (no surface passed, same sequence as Sony's reference `MediaPlayerManager`)

- **Cause**: The HW video decoder (VDF plane) is exclusive to the im.elf/MprIf engine. The scalar MediaPlayer is the correct engine path (`libmediaex.so` IMediaPlayerExService→MprIf), but preparing/starting **inside our Android app process window** makes the VDF plane collide with Android composition → kernel/engine down. The reference app works because it has the stock native rendering context.
- **Current**: `Gallery.MOVIE_PLAYBACK_ENABLED=false` guard — pressing OK only shows the message "Movie playback is being prepared" (prevents resets). Thumbnails, delete, navigation work normally. The scalar playback code is preserved for Track B reference.
- **Track B homework**: Play directly on the VDF plane via native `MprIf::PlayMovie` (libmpr.so). Tied to the same plane-ownership problem as "preview frame acquisition (VDF plane)".

## 4. Live-view recovery (after closing the gallery)

- Entering the gallery calls `liveView.stop()` (camera release) → re-acquired on close. However, the **hwView (OptimizedImageView) overlay was not returned, so the live view was blank**.
- Fix: on close, **removeView the `hwView` from the view tree** (force-destroy the surface → overlay returned), re-add on open. + after `LiveView.openCameraOnly()` (re-acquire camera only), **recreate the live-view SurfaceView via GONE→VISIBLE** → the new surface's `surfaceCreated` calls `startPreview`. Resolves contention with the old surface's overlay.

## 5. Misc

- **Exposure bar dim** (`ShootingOsd.java`): exposure items that cannot be adjusted in the current mode are grayed + semi-transparent (auto feel). M: shutter·aperture·ISO adjustable, EV only when ISO AUTO / A: shutter dim / S: aperture dim / P: shutter·aperture dim / AUTO·scene: all dim.
- **Debug marker removed**: removed the `[HW]/[SW]` indicator from the single-view infoBar.
- **Hint fix**: "OK zoom" → "OK info   T zoom" (OK became the EXIF toggle).

---

## 6. Settings — preserving EXP code for a6400 (Track C)

- EXP settings not present on the a5000 (**APS-C/ND filter/cinema tone/silent shooting/RAW compression/motion shot**) are simply not registered as a5000 menu Items (not visible), while the **`applyNative`/`EXP_VALUES`/label code is kept for Track C (a6400 app)**. Worth preserving since the SDK is shared by higher-end models. (Deleted, then restored.)
- The a5000 measured-menu baseline = `re/static/stock_menu_inventory.md` (the decompiled settings_tree is a catalog shared by higher models, hence inaccurate).

## 7. Roadmap (confirmed by the user)

- **Track A** — a5000 Android app (current main focus, nearly complete)
- **Track B** — a5000 native Rigel+SDCom standalone UI (including movie playback)
- **Track C** — a6400 app support
- **Track D** — a6400 CFW

### Remaining for Track A
1. **Real-device behavior verification** (mostly only built): toggling EXP-gated settings (SteadyShot·ND·Lock-on AF·AEL·power-save etc.), gated ACTIONs (DB restore·airplane·device name — safe ones first), tile menu · demo-mode UI.
2. **4 capture subsystems** (panorama sweep ×2 · auto framing · self-camera) — new capture pipeline development.
3. Minor polish (movie thumbnail ARGB color etc.).
- Movie playback is handed off to Track B.

---

## 8. Safety/operations notes

- **A device reset = physical reboot required** (no remote recovery). Several resets occurred from movie-playback experiments in this session. HW plane/video decoder access is the main risk.
- Install: bring a background app up → `sync; echo 3 > /proc/sys/vm/drop_caches` → `adb install -r` → relaunch. If the app is in the foreground during install, it hangs.
- Every build must pass `tools/check-api-level.py` "0 reference(s) above API 10".
