# uicore/tools — build-time asset tools

Bakes the Sony icons and fonts used by the native UI core (`libuicore`) into atlases **ahead of time on the host**
(`app/docs/NATIVE_PORT_PLAN.md` §3/§6/§8). The runtime loader is `src/gfx/assets_loader.{h,cpp}`.

| Tool | Input | Output |
|---|---|---|
| `extract_icons.py` | `framework-res.apk` + Track A Java sources | `build/assets/icons.bin`, `gen/icons.h` |
| `bake_fonts.py` | firmware `/system/fonts` + Java sources (+strings.xml) | `build/assets/font_<face>_<px>.bin`, `gen/fonts.h` |

## ⚠️ Do not commit (.gitignore)
`build/assets/` is **firmware-derived data** (Sony icon pixels, Sony/licensed font rasters).
**Do not commit it to any public repository (especially `emulator/` = GitHub PUBLIC).** A `build/assets/.gitignore` (`*`) is in place,
and if uicore is put under git, also add the following to the parent `.gitignore`:
```
app/native/uicore/build/
```
`gen/icons.h` and `gen/fonts.h` contain only resource names, coordinates, and metrics, no pixels. They can be committed in a private repository,
but do not put them in a public repository; regenerate them at build time (they are a list of Sony resource names).

## Setup (Pillow)
The tools use only the Python 3 standard library + **Pillow** (the wheel that includes FreeType). If the system python lacks it, use a venv:
```sh
python3 -m venv ~/.venvs/a5k-assets
~/.venvs/a5k-assets/bin/pip install pillow        # verified with 13.0.0
```

## Running
Firmware files are **untrusted data** → always use `-I`, and pass paths as arguments. From the repository root:
```sh
PY=~/.venvs/a5k-assets/bin/python
FW=firmware/unpacked/firmware.tar_unpacked/0700_part_image/dev/nflasha16_unpacked_unpacked   # = /system
J=app/camera-ui/app/src/main/java/dev/oein/ilceremote
U=app/native/uicore

$PY -I $U/tools/extract_icons.py --apk $FW/framework/framework-res.apk --java $J \
    --out $U/build/assets --gen $U/gen            # [--rle] [--extra names.txt] [--dump DIR]

$PY -I $U/tools/bake_fonts.py --fonts $FW/fonts --java $J \
    --text app/camera-ui/app/src/main/res/values/strings.xml \
    --out $U/build/assets --gen $U/gen            # [--ui-sizes 12,15] [--osd-sizes 15,16,24]
                                                  # [--di-sizes 24] [--no-ksx1001] [--xscale 0.75] [--dump DIR]
```
`--dump DIR` saves the atlases as PNG (for visual inspection; do not commit DIR either).

### Optional compact font pack

The default asset directory and existing card bundles keep the original
UIFA atlases. A separate pack can shorten the atlases while preserving
the existing glyph masks, metrics, and on-card filenames. The UI reads
either approved layout. The standalone `FontAtlas::load` checksum
parameter still selects the original layout when passed the original
catalog checksum.

Generate the separate pack from a complete original baked asset
directory. The generator uses the current `gen/fonts.h` catalog.

```sh
APP=packages/custom-binary-app
U="$APP/uicore"
STAGE="$(mktemp -d)"
python3 -I "$U/tools/compact_fonts.py" \
    --source "$U/build/assets" --out "$STAGE/assets" \
    --checksums "$STAGE/fonts_packed.h"
cmp "$U/gen/fonts_packed.h" "$STAGE/fonts_packed.h"
```

Build the UI with the matching catalog and generated checksum header.
If the header differs, regenerate the pair in the build's source tree
before assembling a compact payload. Use `--assets "$STAGE/assets"`
with `mkcard.py` or `mkpayload_dir.py` and select the matching
`--ui-so`. The builders validate the generated pack manifest and UI
marker before writing output. The stage's `.uifa` files become the
ordinary `FUI*.BIN` and `FOSD*.BIN` files on the card. The packer-only
manifest stays in the host staging directory. The original `--assets`
default still uses `uicore/build/assets`.

Use a fresh staging directory for payload updates and keep a full copy
of the original on-card `A5K/ASSETS` directory. When updating an existing
payload in place, install the compatible UI and its module checksums
before installing the compact assets. Before installing an older UI
and its matching module checksums, restore the whole original
`A5K/ASSETS` directory. Omitting assets during directory assembly does
not remove assets from an existing output directory.

Run the host-only generator and pairing regression with
`python3 -I "$U/tools/test_compact_fonts.py" -v`. It uses synthetic
glyphs and does not need firmware resources.

### Collecting icon names
Collects the string literals in the Java sources (excluding comments) and, among the APK drawable names, picks
(1) those equal to a literal, and (2) those that decompose as `prefix ("s_16_..._") + literal (1~2 concatenated) [+ a suffix like "_normal"]`
(to statically resolve dynamic names such as `SonyIcons.get("..._mode_" + name)`). The range may be slightly broad
(e.g. the code has the literal `"zoom"`, so `..._osd_icon_mode_zoom` is also included). If something is missing, use `--extra`.
Density: `drawable-nodpi > drawable-mdpi > drawable > drawable-normal > others`. For `.9.png`, the 1px border is removed.

### Rationale for font sizes
Java `text(sizeSp, bold)` calls: bold=false (= `SonyFonts.ui()`, MYingHei) is mostly 12 and 15; bold=true (= `osd()`, Univers) is
15, 16, and 24. Device density 1.0 → sp = px. One-off large text such as 96 (countdown), 26 (magnifier), and 46 is not baked (add to `--osd-sizes` if needed).
Track A applies `setTextScaleX(0.75)` (stretch correction for the 16:9 LCD) to all text, so the fonts are **pre-compressed horizontally by 0.75** when baked
(4x supersampling → BOX downscale, no hinting). The value is recorded in the header `xscale_q8` and in `FONTS_XSCALE_Q8`.

## Binary formats (all little-endian)

### `icons.bin` — RGBA icon atlas
```
Header (32 B)
  0  char[4] magic      "UIIA"
  4  u16     version    1
  6  u16     format     0 = raw RGBA8888, 1 = RLE
  8  u16     atlas_w
 10  u16     atlas_h
 12  u32     count
 16  u32     names_off  (file-relative)
 20  u32     pixels_off (file-relative, 4-byte aligned)
 24  u32     pixels_size
 28  u32     checksum   FNV-1a32(Entry table) == gen/icons.h ICONS_CHECKSUM
Entry[count] (12 B, in IconId order)  @32
  u16 x, y, w, h ; u32 name_off (relative to names_off, NUL-terminated ASCII)
names  @names_off
pixels @pixels_off
  raw: atlas_w*atlas_h*4 bytes, byte order R,G,B,A, straight (non-premultiplied) alpha
  RLE: the whole atlas as a pixel (4B) stream: ctrl(u8)
       ctrl & 0x80 → repeat (ctrl&0x7f)+1 times, followed by 1 pixel
       otherwise   → followed by ctrl+1 literal pixels
```

### `font_<face>_<px>.bin` — A8 glyph atlas
```
Header (36 B)
  0  char[4] magic      "UIFA"
  4  u16     version    1
  6  u16     px         em pixel size
  8  u16     atlas_w
 10  u16     atlas_h
 12  i16     ascent     above the baseline (positive)
 14  i16     descent    below the baseline (positive)
 16  i16     line_height
 18  u16     xscale_q8  256 = 1.0, 192 = 0.75 (horizontal scale already applied)
 20  u32     count
 24  u32     glyphs_off = 36
 28  u32     pixels_off (4-byte aligned)
 32  u32     checksum   FNV-1a32(Glyph table) == gen/fonts.h kFonts[i].checksum
Glyph[count] (16 B, ascending cp → binary search)
  u32 cp ; u16 x, y ; u8 w, h ; i8 left ; i8 top ; u16 advance_q6 ; u16 reserved
  Drawing: pen (penX, baseline) → bitmap top-left (penX + left, baseline − top); penX += advance_q6/64
  If w=h=0 it is a whitespace-like glyph (advance only)
pixels @pixels_off: atlas_w*atlas_h bytes of coverage (0..255)
```

## Current results (firmware 1.10, 2026-11-15)
- 42 icons, atlas 512×408 RGBA = **816 KB RAM** (raw file 818 KB / `--rle` file 185 KB, unpacked to 816 KB on load).
  Names used by Java that are missing from the APK: none.
- Fonts (default): ui 12/15 px with 2461 glyphs each (ASCII 95 + KS X 1001 Hangul 2350 + 16 symbols), osd 15/16/24 px with 111 glyphs each.
  Total file size 826 KB, resident ~0.81 MB. With `--no-ksx1001` (only the 357 Hangul characters in app strings), the two ui sizes total ~140 KB.
  Enabling Sony_DI_Icons 24px (1316 glyphs) adds +740 KB.
- Characters missing from MYingHei: `U+203A ›`, `U+25B8 ▸` (present in app strings; Android uses a system fallback) → the loader draws them as `?`.
  In the native UI, replace them with other symbols or draw them directly.
- Hangul/symbols missing from osd (Univers) fall back to the ui font via `FontAtlas::draw(..., fallback=&ui)`.

## Loader (`src/gfx/assets_loader.h`)
```cpp
FileAssetDir dir; AssetSource src; assetsFileSource(&dir, "/android/a5k/assets", &src);
IconAtlas icons; icons.load(src, "icons.bin", ICONS_CHECKSUM);
FontAtlas ui;    ui.load(src, kFonts[FONT_UI_15].file, kFonts[FONT_UI_15].checksum);
icons.blit(rgba, 640, 480, 640*4, x, y, ICON_S_16_DD_PARTS_OSD_ICON_ISO);
ui.draw(rgba, 640, 480, 640*4, x, baseline, "Shooting mode", rgb(255,255,255), /*fallback*/0);
```
No platform headers. The default source is `fopen/fread` (malloc), or `mmap` with `-DUICORE_ASSETS_MMAP`.
Other repositories (the a6400 mod loader etc.) only need to implement the `AssetSource{ctx, open, close}` callbacks.
It verifies all header fields, coordinates, alignment, and checksums, and `load()` returns false on any mismatch.
