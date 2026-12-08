# Track A golden reference screenshots (a5000 UI app)

A collection of screen captures of the running Track A app (`app/camera-ui`,
package `dev.oein.a5kui`, v`a5k-2.2-complete`), which serve as the pixel-comparison baseline for the native port (`app/native/uicore/`).

- **`<screen>__<state>.png`** = **853×480 real app pixels** obtained through the app's own debug API (`/api/debug/screenshot`).
  The primary baseline for native UI comparison.
- **`hmp/<screen>__<state>.png`** = **640×480 real panel** composite obtained with QEMU HMP `screendump`
  (live view video plane = color bars laid behind the OSD). The secondary baseline for checking layout/composition.

Capture environment: the `sony-a5000` QEMU machine from `emulator/` (`qemu-system-arm-sgc1m`), fw 1.10, a pristine NAND clone,
an SD card (see "SD card" below), `-global cxd90014-aif.lv-source=bars` (live view source = color bars).

---

## ⚠️ Important: the app build variant used for the captures (golden variant)

Using the real-device Track A APK **as is** makes the app freeze on menu/mode transitions in the emulator. Cause:
`LiveView.pausePreview()` → `CameraSequence.stopPreviewSequence()` gets no completion notification from the emulator's camera engine (av-cam), so the UI thread blocks in native code (not implemented on the engine side; the same family as `emulator/docs/RE_PLAYBACK_SWITCH.md`). So for the captures I built and used **a variant in which `LiveView.startSequence()` is a no-op**
(`<scratchpad>/golden/variant/`). Result:

- Transitions that call `pausePreview` (menu / mode picker / quick bar, etc.) no longer freeze.
- The app's **853×480 screenshots have a black background** (the preview frame sequence is not run, so there is no live view JPEG background).
  → They contain **only the clean UI overlay pixels**, which is actually ideal for native comparison.
- The **layout, colors, fonts, and placement** of the OSD/menu/widgets are identical to the real-device app (UI code untouched; only the sequence is disabled).
- The HMP 640 screendumps still show the color bars (live view plane) + the OSD composited.

So color/layout/typography comparison remains valid, and for the "OSD over live view" composition only the HMP side should be consulted.

---

## Input (key) injection methods — for replay scripts

The two paths behave **differently**, so the distinction matters. The captures were mostly made with **(B) the app debug key API**.

- **(A) HMP `sendkey <k> 300`** (`emulator/tools/mon.py <monport> "sendkey down 300"`):
  Goes in through the virtual evdev (event0), and the app's `DialReader` (which reads event0 directly) interprets the directional input as a **wheel rotation (dial)**
  → the `onDial` path. Sending `down` on the shooting screen **does not open** the quick bar, it only changes a value.
  However, inside pickers/grids/menus `onDial` is wired to that screen's navigation, so it can be used for movement.
  GPIO/ADC keys such as shutter full-press (S2) and zoom can be injected only through this path (e.g. `sendkey spc 300` = S2).
- **(B) App debug key API** `GET /api/debug/key?code=<ISV_KEY>` (debug build, port 8080):
  Delivered straight to `onCameraKeyUp(code)` → means a **D-pad press**. Because it bypasses DialReader,
  it is used for deterministic actions such as opening the quick bar / menu navigation. The keys in the sequences below are all these **ISV codes**.

ISV key codes: **UP=103, DOWN=108, LEFT=105, RIGHT=106, ENTER (center)=232, MENU=514, PLAY=207, SK1=229**.
S2 (shutter full-press) is (A) HMP `sendkey spc 300`.

To hit the API from inside the emulator guest, I put a small static ARM HTTP GET binary `hget` on tmpfs
(`<scratchpad>/golden/hget/hget`, `/android/a5k/hget "/api/debug/key?code=108" <out>`). If Wi-Fi forwarding works from the host, you can also just
reach `:8080` with `wget`/`curl`.

Assumed starting state: **the shooting screen right after launching the app** (default scene mode = landscape, menu style = default (3-level) cascade).
For install/launch, the path is `emulator/docs/RE_USB_APP_INSTALL.md` (USB `install -f`) → MENU→Application→Application list→`a5000 UI`.

---

## Capture list

Notation: key sequences use (B) ISV codes. "Grid/list movement" is movement inside a picker (either codes or HMP arrows work).

### Shooting OSD
| File | Description | Key sequence from the shooting screen |
|---|---|---|
| `shooting__initial` | Default shooting OSD (landscape mode, MF, battery/remaining shots, 30"·±0.0·ISO AUTO) | (none, right after launch) |
| `shooting__program` | Program auto (P) mode OSD | `ENTER` → `UP UP LEFT` → `ENTER` |
| `shooting__manual` | Manual exposure (M) OSD, shutter value 1/640 with yellow active highlight | `ENTER` → `DOWN` (P→M) → `ENTER` |
| `shooting__manual_iso_target` | Wheel target toggled to ISO in M mode (ISO AUTO yellow highlight) | (in the manual state) `RIGHT` |

### Mode picker
| File | Description | Key sequence |
|---|---|---|
| `modepicker__grid` | Shooting mode selection (14-tile grid, current = landscape highlighted) | `ENTER` |
| `modepicker__program_sel` | "Program auto" highlighted in the grid (before confirming) | `ENTER` → `UP UP LEFT` |

### Quick bar / value modal (DOWN key)
| File | Description | Key sequence |
|---|---|---|
| `quickbar__open` | Bottom quick bar (WB/DISP/focus mode/focus area tiles, footer hints) | `DOWN` |
| `quickbar__value_modal` | Quick bar CENTER → full value modal (white balance option radio list) | `DOWN` → `ENTER` |

### Drive / self-timer picker (LEFT key)
| File | Description | Key sequence |
|---|---|---|
| `drivepicker__open` | 2-column picker: drive mode (left) + self-timer (right) | `LEFT` |

### Main menu — cascade (mirror) variant ★native design target★
Left category rail (focus 0) ↔ group layer2 (focus 1) ↔ item layer3 (focus 2). `RIGHT` = deeper, `LEFT` = back.
| File | Description | Key sequence |
|---|---|---|
| `menu__cascade__root` | Menu root = category focus (Camera settings, 1/7, rail + group preview) | `MENU` |
| `menu__cascade__group_focus` | Group (layer2) focus: image quality/image orange, layer3 dim, breadcrumb | `MENU` → `RIGHT` |
| `menu__cascade__item_focus` | Item (layer3) focus: image size (L) orange, layer2 dim (number badge gray) | `MENU` → `RIGHT` → `RIGHT` |
| `menu__cascade__expo_group` | Exposure/metering group focus (6/8), item value preview | `MENU` → `RIGHT` → `DOWN×5` |
| `menu__cascade__cat_camera` | Category rail = Camera settings (1/7) | `MENU` (state after returning with `LEFT` on the rail) |
| `menu__cascade__cat_custom` | Category = Custom settings (2/7). INFO items (zebra/peaking "—") shown | `DOWN` on the rail |
| `menu__cascade__cat_wireless` | Category = Wireless (3/7), airplane mode action | `DOWN×2` on the rail |
| `menu__cascade__cat_application` | Category = Application (4/7), About = version display | `DOWN×3` on the rail |
| `menu__cascade__cat_playback` | Category = Playback (5/7), delete/view/slideshow actions (▶) | `DOWN×4` on the rail |
| `menu__cascade__cat_setup` | Category = Setup (6/7), tile menu = default (3-level) shown | `DOWN×5` on the rail |
| `menu__cascade__cat_mymenu` | Category = My Menu (7/7), quick bar slots 1~6 | `DOWN×6` on the rail |

To reach the rail focus, press `LEFT` repeatedly from item/group focus (in the cascade, item navigation flows as a single scroll across
group and category boundaries — e.g. keep pressing `DOWN` from the last Wireless item and it moves on to the Application and Playback items).

### Menu — by setting type (item focus & value picker)
| File | Description | Key sequence |
|---|---|---|
| `menu__picker_enum` | ENUM value picker modal (image size: S/Midium/L) | `MENU`→`RIGHT`→`RIGHT`→`ENTER` |
| `menu__picker_range` | RANGE value picker (exposure compensation, scrolling number list, 0 selected) | `MENU`→`RIGHT`→`DOWN×5`→`RIGHT`→`ENTER` |
| `menu__item_exp_bool` | EXP item "Auto HDR level (EV) = Experimental (disabled)" focused (gate-off display) | `MENU`→`RIGHT`→`DOWN×5`→`RIGHT`→`DOWN×6` |
| `menu__item_bool` | State where the BOOL item "Long exposure NR = On" is visible (high ISO NR focused) | `MENU`→`RIGHT`→`DOWN×5`→`RIGHT`→`DOWN×9` |
| `menu__picker_bool` | BOOL value picker (long exposure NR: Off/On) | `DOWN`→`ENTER` from the state above |
| `picker__option_list` | OptionPicker grid (device name selection, cancel + presets). Shown over the live view | `MENU`→`DOWN×2`→`RIGHT`→`RIGHT`→(`DOWN` until Edit device name)→`ENTER` |

INFO type: no dedicated picker. Displayed as a `—` gray non-selectable row and skipped during navigation.
Many examples are visible in `menu__cascade__cat_custom` (zebra/peaking), `cat_wireless` (transfer/NFC, etc.), and `menu__cascade__root` (panorama).

### Menu — tile variant (reference only, not a native design target)
> Coordinator decision (2026-11-15): **the native menu uses only the cascade/mirror**. The tile captures below
> are for inventory/reference only and are not a native implementation target.

| File | Description | Key sequence |
|---|---|---|
| `menu__tilepref_item` | Setup > Sound/Display > "Tile menu = default (3-level)" item focused (style toggle setting) | `MENU`→`DOWN×5`→`RIGHT`→`RIGHT`→`DOWN×3` |
| `menu__tilepref_picker` | Tile menu value picker (default (3-level)/tile) | `ENTER` from above |
| `menu__tiles__root` | Tile menu root (7-color category tiles) | Select tile menu = tile, close the menu, then reopen with `MENU` |
| `menu__tiles__drilldown` | Enter a category from the tiles → group list (switches to cascade) | `ENTER` on the tile root |

### Gallery (PLAY key)
| File | Description | Key sequence |
|---|---|---|
| `gallery__empty` | Gallery empty state ("No photos") | `PLAY` (207) |

### Self-timer countdown
| File | Description | Key sequence |
|---|---|---|
| `hmp/shooting__countdown` | Self-timer countdown overlay (large orange digit "9" over the live view) | Drive picker (`LEFT`)→self-timer column (`RIGHT`)→select 10 s (`DOWN×5`)→`ENTER`, then **HMP `sendkey spc 300`** (S2) → capture during the countdown |

> ⚠️ For the countdown, only the **HMP (640) version** shows the digit clearly. The 853 app-API screenshot was excluded because capture latency (awaitFrame ~3s)
> prevents catching a specific digit frame. For the overlay layout/colors, use `hmp/shooting__countdown.png` as the baseline.

---

## Unreachable in the emulator (not captured) — reasons

When porting to native, these screens need a separate (real device / mock) reference.

- **Gallery image states (grid with photos / single / EXIF / zoom)** — **unreachable.**
  The app gallery depends only on the Sony media index (`AvindexStore`/`com.sony.scalar.providers.avindex`), but
  the emulator **does not model the SA DSP (JPEG decode, thumbnails, face core)** (`emulator/docs/RE_SD_MEDIA_SERVICE.md`,
  `RE_PLAYBACK_SWITCH.md`), so even after putting a DCF JPEG on the card and running "Create image DB", the index stays at **0 entries**.
  Same even when the DCF path/filename/EXIF (Make=SONY, Model, DateTimeOriginal, etc.) are matched (`total:0`). → The app shows only "No
  photos". Thumbnail/decoding itself is done by the app through BitmapFactory, but it cannot get an index to put on the list.
- **Delete confirmation modal (ConfirmModal)** — opens only on gallery delete (DELETE key, when photos exist) → impossible for the reason above.
  (System actions such as format/reset/airplane mode are not in the default `EXPERIMENTAL_ENABLED`, so the modal does not open at all.)
- **Progress overlay (BusyOverlay)** — in code, `busyOverlay.show("Restore image DB",
  "Restoring… please wait")` is called only from `doRecovery()` (image DB recovery). But this a5000 runtime has no `didep.Media`, so the **"Restore image DB" item is
  disabled (gray) → unselectable** (confirmed in Setup > Storage/Media). Therefore BusyOverlay is unreachable through ordinary UI paths.
- **Auto review (preview right after shooting)** — **unreachable.** Real still capture does not complete in the emulator
  (`emulator/docs/RE_STILL_CAPTURE.md`: RAW buffer DMM gate / SA DSP). Even when S2 is pressed, the app log shows
  `Remote shutter: {"status":"timeout","ms":30334}` and returns to the shooting screen (the app is fine; only the capture times out) → no review.

## SD card

I built a FAT32 1 GiB image based on `emulator/tools/mksd.py` and put `DCIM/100MSDCF/DSC0000{1..6}.JPG` on it
(6 synthetic JPEGs: gradient/checker/rings/color bars/landscape, sips-encoded, with SONY/ILCE-5000 EXIF added via exiftool).
The generation script is `<scratchpad>/golden/mksdjpg.py` (imports mksd.py). As noted under "Unreachable" above, they are not reflected in the gallery, but
the flow from the DB creation prompt to creation ("Done") works normally.
