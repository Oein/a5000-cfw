# a5000 full-system emulator (`sony-a5000` QEMU machine)

**English** | [한국어](README_KO.md)

Goal: run the official Sony ILCE-5000 (α5000) firmware 1.10 **unmodified**, without the real camera, behaving like the real camera.

## Layout
| Path | Contents |
|---|---|
| `qemu/` | **Not in this repository** (git-ignored local checkout, see *Getting QEMU* below). QEMU v10.1.0 + the a5000 machine (`hw/arm/sony_a5000.c`, `hw/timer/cxd4115_timer.c`, `hw/misc/cxd90014_*.c`, `hw/block/cxd90014_nand.c`, `hw/display/{cxd90014_vph,dmp_smaph,dmp_shader}.c`, Cortex-A5 in `target/arm/tcg/cpu32.c`) |
| `qemu-overlay/` | **All new QEMU source files** (machine, device models, GPU), at their QEMU paths — read the emulator code here |
| `patches/qemu-v10.1.0-sony-a5000.patch` | Only the small edits to existing upstream files (build glue, Cortex-A5, A9MPCore, L2C-310) |
| `setup-qemu.sh` | Creates `qemu/` = upstream v10.1.0 + overlay + patch |
| `run.sh` | Boots the stock kernel + initrd (stock `console=ttynull` by default; `A5K_SHELL=<port>` = root shell on UART2 as a TCP socket, `A5K_DEBUG_CONSOLE=1` = the same console on stdio) |
| `provision/` | Factory-style NAND programming initramfs (the Sony FTL formats an empty NAND, then writes your `NAND.BIN`) |
| `tools/` | `mkdata.py` (build `data/` from the updater), `a5ktrace.c` (TCG trace plugin, build: `cc -shared -fPIC -o tools/liba5ktrace.dylib tools/a5ktrace.c -Iqemu/include/qemu $(pkg-config --cflags --libs glib-2.0) -undefined dynamic_lookup`), `mon.py` (HMP), `klog.py` (Sony klog ring), `a5kshell.py` (guest shell + file push/pull), `wbi.py` (WBI snapshot lookup / page walk), `sym.py` (kernel symbols), `osdpoke.c` (Track B route-(b) pixel-path PoC: freestanding ARM, writes a rectangle into the panel-OSD framebuffer via `/dev/mem`), `a5kinject.c` + `inj_so.c` (Track B route-(b) ptrace injector + payload: load a `.so` into the running im.elf via `__libc_dlopen_mode` and draw the rectangle from inside im.elf), `supp_so.c` (Track B route-(b) §4: hook send_update to suppress stock OSD draw -> recover ~42% CPU + persist our OSD, reboot-recoverable), `mdl_so.c` (Track B route-(b) §2: in-process read of engine/view state via stock viewManagerIf::getCurrentFuncEventMode), `gate2_so.c` + `gate_so.c` (Track B route-(b) §4: reversible stock-draw gate -> ~29% CPU recovered, detach-reversible), `mset_so.c` (§2: in-process requestModelExecute safe invoke), `set2_so.c` + `rd_so.c` (§16: in-process ParamList SET + getModelInfo READ -> shooting mode 0x12C=SCN), `ss_so.c` (§17: 4-param model/STILL_REC SET + read-back; multi-param ParamList ABI), `aspect_so.c` (§18: OSD-VISIBLE reversible SET -> aspect 16:9<->4:3, read-back+screendump verified), `key_so.c` + `ui_so.c` (§21: live key input via InputService::createEvent hook -> key-driven menu nav) |
| `re/` | Kernel symbols (`kernel_syms.txt`). The ELF rebuild (`vmlinux.elf`) and real-camera logs stay local (not published) |
| `docs/` | Emulator build/run guides (`BOOT.md`, `BUILD_LINUX.md`) + `runtime/`. The reverse-engineering notes moved to [`../../docs/RE/emulator/`](../../docs/RE/emulator/README.md) (e.g. `HARDWARE.md` = SoC model with the source of every value V/S/H) |

All commands below run from the repository root.

## Inputs you provide (not in this repository)
| Path | What |
|---|---|
| `firmware/unpacked/...` | Sony's official updater `Update_ILCE5000V110.exe`, unpacked (fwtool layout; or set `A5K_FW`) |
| `data/NAND.BIN` | NAND dump of **your own** camera (or pass the path to `provision.sh`) |
| `data/*.bin`, `data/wbi/` | Factory RAM snapshot, hand-off page and sub-micro frames, generated from the updater by `tools/mkdata.py` |

Step-by-step instructions: [`data/README.md`](data/README.md).

## Getting QEMU
The `qemu/` directory is **not published**. It is rebuilt from upstream QEMU `v10.1.0` plus this repository:
```sh
./setup-qemu.sh     # clone v10.1.0 into qemu/, copy qemu-overlay/, apply the patch
```
Developers working in `qemu/` (branch `sony-a5000`) run `tools/export-qemu.sh` after each QEMU commit to refresh `qemu-overlay/` and the patch.
SD card: `-drive if=sd` / `A5K_SD`.
Machine options, appended to `run.sh` as extra `-M` arguments (e.g. `./run.sh -M rtc-lost=on`): `rtc-lost=on` = clock backup lost (first-boot area/date/time setup); `lens=none|ekit` = empty E-mount (default) or kit lens (power + handshake + the UART1 serial HLE, `../../docs/RE/emulator/RE_LENS_EMOUNT.md` §9); `shoot-mode=p|a|s|m|scn` = power up in that shooting mode instead of SCN (`../../docs/RE/emulator/RE_MODE_DIAL.md`); camera clock = QEMU RTC (`-rtc base=...`). `movie-play=on` = H.264 and AAC decoders for MP4 playback in the stock gallery (host `ffmpeg` and `ffprobe` do the decoding, `../../docs/RE/playback/0004. end-of-stream-and-stop-contract.md` §9; add `yc-codec=on` for colour). It also turns on the display field bit that fast forward needs (`../../docs/RE/playback/0006. trick-play-field-bit.md`). `v60=on` = the real 59.94 Hz engine V period instead of 33.37 ms, off by default; use it with `-icount shift=1,sleep=on`, because `auto` overloads the guest (`../../docs/RE/emulator/RE_MOVIE_STANDBY.md` §6). `sd-write-us=N` = time the SD card is busy after each write (default 10000, chosen and not measured; with 0 every second MP4 recording fails, §6.8).

For `movie-play=on`, `run.sh` checks that `ffmpeg` and `ffprobe`
can run from the host PATH before starting QEMU.

`-M movie-scene=on,yc-codec=on` enables the modeled 1440 × 1080
Movie live-view path. Supply the scene with
`-global cxd90014-aif.lv-source=file:/path/scene.ppm`. This profile
uses the native RC, SPICA and APL buffers with an identity model for
the SPICA filter. It also supplies the AVCHD 1920 × 1080 60i preview
and the encoder's two field surfaces. [Native Movie scene verification](../../docs/RE/movie/0007.%20native-apl-setup-and-completion.md#modeled-movie-preview)

For the native 1440 × 1080 MP4 recording profile, add
`-global cxd90014-sa.x-avc-scene=on` alongside `movie-scene=on`.
This diagnostic uses host FFmpeg with `libx264` to encode the
native scene buffer as a closed group of up to 30 pictures while
the scene stays unchanged. A changing scene can use a two-picture
group with a verified encoder reference.
The native muxer and audio path produce the MP4. [Scene capture and playback](../../docs/RE/movie/0007.%20native-apl-setup-and-completion.md#native-gallery-playback-of-the-scene-recording)
Also add `-global cxd90014-sa.jpeg-input=on`, so the clip's THM thumbnail is encoded from the scene instead of a synthetic grey block. [THM thumbnail](../../docs/RE/movie/0009.%20final-gop-and-thm-thumbnail.md)
With `movie-play=on`, the AAC and AC-3 playback decoders fill the PCM ring with zeros after each stop and clear it on the setup command `0x07`, so playback ends in silence instead of about 0.2 s of old ring audio. Under `x-avc-scene`, MP4 VGA 3M requests (40 × 30 macroblocks) get the firmware-header test picture instead of failing, because the VGA source comes over the unmodelled IIB (`x-avc-scene-vga=on` records the scene instead, see the options table); the playback decoder takes the field size from the clip's record, so VGA clips play. Nothing changes without these options. [Clip-end silence and other formats](../../docs/RE/movie/0010.%20clip-end-silence-second-clip-and-other-formats.md)

For AVCHD 60i, use `x-avc-scene=on` with the AVCHD recorder options
including `avc-interlaced-fixture=on`. The firmware's field headers
drive the scene encoder. The recorded four-color scene plays in the
native Gallery. Plane prediction also allows native Stop to publish
the moving luma ramp. [AVCHD scene capture](../../docs/RE/movie/0005.%20avchd-encoder-request-and-field-pictures.md#field-scenes-through-the-native-mux)
The 24p FH setting uses the modeled 648-line APL preview surface on the stock LCD.
The AVCHD scene encoder can expand that surface to full progressive pictures. Native 24p startup timing and final clip publication remain open. [24p FH preview and encoder checks](../../docs/RE/movie/0005.%20avchd-encoder-request-and-field-pictures.md#24p-fh-preview-surface)

### Opt-in test and diagnostic options (integration 2026-12-22)

All of these are off by default except `rc-strips`; with the defaults the model behaves as before apart from the default changes listed below.
`x-avc-scene`, `sa3-aac-encode`, `sa3-ac3-encode`, `avc-decode` and `aac-decode` on `cxd90014-sa` now print one warning at start-up when `ffmpeg` (or `ffprobe`, for the decoders) is not in the host PATH.
Default change (no option): the CCNR RC develop path uses a copy of the CamCore develop descriptor saved while its RAW and IIB channels ran. A CamCore frame end before the RC start no longer drops a strip and shifts the rest of the frame right by 76 or 52 pixels (`../../docs/RE/imaging/0017. face-detector-model-and-framing-crop.md` §12). Interrupt timing is unchanged.
The RAW read (ch0) and the IIB channel (ch4) now each copy their descriptor words when they start, so a frame end between the two starts no longer drops strip 1 either (§13).
Default change (option to turn it off): the RC group models the strip bank at `0xF388B000`, so the Clear Image Zoom live view moves its 16 strips and the lower rows (y 362 and below) are no longer black; MDMA RC strip lists may run to 128 items and end at the strip whose output control has bit 13 clear (`../../docs/RE/display/0016. stock-shooting-marks-inventory.md` §22). `-global cxd90014-aif.rc-strips=off` stops the strip move; the 128-item MDMA rule has no option. With the strip move on, Clear Image Zoom frames are also resampled horizontally from the strip-bank scaler words (§23), so the scene enlarges in both directions; `-global cxd90014-aif.rc-hscale=off` keeps the §22 vertical-only stretch. Non-zoom frames are unchanged.
Default change with `-M yc-codec=on` only (yc-codec is off by default): the resize/rotate unit reads the compressed 1 B/px YC surface when its reader (`unit + 0xD000`) has bypass 0 and +0x28 equal to channel 0's bytes per line. At Movie REC the 1440 × 1080 → 180 × 135 THM job is now moved instead of refused (`../../docs/RE/movie/0009. final-gop-and-thm-thumbnail.md` §2).

| Option | Default | What it does |
|---|---|---|
| `-M ca-exposure-data=on` | off | CaptureDataComm fills MakerNote 0x9050 from the modelled state: SonyExposureTime = the requested Tv (an echo), SonyFNumber = the Av code the lens reports (else the requested Av), ShutterCount/ShutterCount2 = exposures in this session, ReleaseMode2 = CaptureSettingNotfy byte 7, FlashStatus from the flash class and fire bits, SonyDateTime2 = the micro clock (UTC); the rest stays zero (`../../docs/RE/emulator/RE_EMULATOR_FIDELITY.md` §20.16.1) |
| `-M ca-exposure-hold=on` | off | the shutter stays open for the requested Tv (max 64 s) instead of a fixed 10 ms |
| `-global a5k-lens.lens-id=N` | 0 | block 07 lens ID, e.g. 32793 = E PZ 16-50mm |
| `-global a5k-lens.zoom=on` | off | with the SELP1650 fixture (`aperture=350,focal-length=16`): reports the zoom position; set the focal length at run time with `qom-set <lens> x-focal-length 160..500` (mm × 10). The reported open aperture follows the published 1/3-stop curve (f/3.5 16–17 mm … f/5.6 35–50 mm, log2 between knots; end codes unchanged); without `zoom`/`power-zoom` the 16 mm code is unchanged (§20.16.3) |
| `-global a5k-lens.optics=on` (with the SELP1650 fixture) | off | the lens sends the public SELP1650 16 mm optical rows (block 05 slots A–D with the 2F row echo, block 06, block 0x28; 2F declared in block 01), so MakerNote VignettingCorrParams, DistortionCorrParams and ChromaticAberrationCorrParams are filled; every focal length uses the 16 mm rows (§20.16.2) |
| `-global a5k-lens.x-poff-turn-us=N` | 0 (= 549 ms) | diagnostic: block 16 power-off answer time (`../../docs/RE/emulator/RE_INTERMITTENT_FAULTS.md` §1a); not a lens model |
| `-global a5k-lens.power-zoom=on` (diagnostic `x-pz-ack=off`) | off (`x-pz-ack` on) | SELP1650 power zoom: the zoom lever (`T`/`W`, `Shift` = fast) drives the lens with block 1E, and the focal readout and Exif FocalLength follow (16–50 mm). Implies `zoom=on`, lens ID 0x8019, f/3.5 and 16 mm. Speed bounds, travel time and the `1E 00` stop answer are hypotheses (`../../docs/RE/emulator/RE_EMULATOR_FIDELITY.md` §20.15). Key holds sent with HMP `sendkey` run on the guest clock, so wait for `x-focal-length` to settle before the next input |
| `-global generic-sdhci.read-stall-ms=N` (+ `read-stall-lba`, `-blocks`, `-nth`) | 0 | test fixture: the Nth CMD17/CMD18 that overlaps the LBA range starts its data phase N ms late; trace `sdhci_read_stall_*` (`../../docs/RE/boot/0031. guard-load-card-read-timeout.md`) |
| `-global cxd90014-dmac.delay-us=N` | 0 | BOSS DMAC transfers complete N µs after the start instead of inside the start write |
| `-global cxd90014-dmac.chain-mask=M` | 0 | follow the descriptor chain only when `XDDES & M` (0x8000 keeps every observed chain) |
| `-global cxd90014-dmac.drop-ch=C` + `drop-nth=N` or `drop-after-ms=T` | -1 / 0 / 0 | one start on global channel C never completes (forced timeout) |
| `-global cxd90014-sysctl.ms-present=on` | off | MSIN# reads low (Memory Stick inserted); there is no Memory Stick model |
| `-global cxd90014-aif.ccnr-atlas-colour=on` (with `-M ccnr-gray=on`) | off | native-path stills in colour: the CamCore develop applies the firmware's WB gains, colour matrix and saturation/B&W chroma gain to an RGB `raw-source` scene, after a per-pixel bilinear demosaic of the RGGB field (per-pixel luma, 4:2:2 chroma; flat areas match the old per-quad develop, only edges move); no tone curve (`../../docs/RE/emulator/RE_SA_JPEG.md` §12, §14) |
| `-global cxd90014-aif.ccnr-atlas-tone=on` (with `ccnr-atlas-colour=on`) | off | adds the firmware's 96-entry tone curve (0xF3115300, Creative Style contrast included) to the colour develop; `ccnr-atlas-colour=on` alone is unchanged (`../../docs/RE/emulator/RE_SA_JPEG.md` §13) |
| `-global cxd90014-aif.demosaic=malvar` (with `ccnr-atlas-colour=on`) | `bilinear` | demosaic of the colour develop: `bilinear` (3 × 3) or `malvar`, the Malvar-He-Cutler 5 × 5 gradient-corrected filters (less false colour and fringing at edges); each filter sums to 8, so flat areas and the patch table are unchanged and only pixels near edges move. Any other value is rejected; no effect with colour off (`../../docs/RE/emulator/RE_SA_JPEG.md` §15) |
| `-global cxd90014-aif.rc-strips=off` | on | turns off the RC strip bank move used by Clear Image Zoom (see the default change above); trace event `cxd_aif_strip` |
| `-global cxd90014-aif.rc-hscale=off` | on (under `rc-strips`) | turns off the horizontal resampling of the Clear Image Zoom strip bank: with it on, a non-identity centred crop of a compressed YC strip is resampled per row from the scaler words (step `+0x34`, accumulator `+0x58`), so the live view also enlarges horizontally; identity crops (focus magnifier entry, every non-zoom frame) keep the verbatim copy. Off restores the §22 behaviour (vertical stretch only); trace events `cxd_aif_strip_regs`, `cxd_aif_strip_regs2` (`../../docs/RE/display/0016. stock-shooting-marks-inventory.md` §23) |
| `-global cxd90014-aif.raw-black-reference=N` | 0 (= legacy 128) | black pedestal of the synthetic RAW in the ARW2 packed domain; the gray and colour develops subtract the same value, so the JPEG is unchanged. 256 puts a true-black scene on the firmware's SR2 BlackLevel 512 after LibRaw (the legacy 128 decodes to about 256, below it) (`../../docs/RE/emulator/RE_RAW_DEVELOP.md`, calibration section) |
| `-global cxd90014-sa.jpeg-input=on` | off | the plain 0x14/0x16 encodes use their packed YC 4:2:2 input (command +0x34, a DRAM bus address, pitch +0x20) when `jpeg-scene` and `jpeg-pipeline` are off, so the movie THM shows the scene; streamed still strips and panorama input keep their sources, and still encode sizes are unchanged (movie/0009 §2.3) |
| `-global cxd90014-sa.x-avc-scene-vga=on` (with `x-avc-scene=on`, `avc-mp4-spans=on`, `-M movie-scene=on`) | off | MP4 VGA 3M records the scene instead of the test picture: the 640 × 480 encoder source and, with `jpeg-input=on`, the 160 × 120 THM (green without it) are downscaled from the last complete Movie preview frame, standing in for the unmodelled IIB resize (0xF30A1000 / 0xF30B1000). 1440 × 1080 MP4 video is unchanged (with the option on, its 160 × 120 THM also comes from the preview frame) (`../../docs/RE/movie/0011. vga-scene-thumbnail-and-the-two-avchd-items.md`) |
| `-M flash-light=on` (with `-M flash-prefire=on` and a `cxd90014-aif.raw-source`; run time `qom-set /machine flash-light`, level `qom-set <opd> x-flash-level N`) | off | the main flash adds `G = flash-level × 2^(code/8) × iris transmission / 344` times each pixel's scene value to the next still RAW, independent of the shutter time; code from MainfireValueNotify byte 1 (CaptureSettingNotfy byte 6 without a prefire). ISO gain, prefire and red-eye light are not modelled; trace `a5k_flash_light` (`../../docs/RE/flash/0003. charge-timing-and-mode-sequences.md` §14) |
| trace events `a5k_flash_tx`, `a5k_flash_status`, `cxd_dmac_*` | off | flash request TLVs and FULL/BUSY changes; DMAC starts, chain checks, XDACS writes, drops and aborts |
| trace events `cxd_p2s_reg`, `cxd_p2s_exposure`, `cxd_opd_live` | off | sensor register writes, the exposure per live frame and the live OPD level, to time the live AE loop (§20.16.4) |

The DMAC options are documented in `../../docs/RE/binaries/0035. soc-dma-engines-and-driver-dma-map.md` §10.
Integration check (inner branch `sony-a5000-integ-20261222`, A5K_DET, kit lens, M mode). With the defaults, a stock cold boot reaches the shooting screen, one release writes two decodable 5456 × 3064 JPEGs, playback works and lever OFF suspends. Smoke runs, one per group of options:
- `ca-exposure-data`, `ca-exposure-hold`, `lens-id=32793`, zoom fixture with `x-focal-length 500`, `x-poff-turn-us=549000`: MakerNote 0x9050 +0x3A/+0x3C = 0x1955/0x13BD (1/644 s), Exif FocalLength 50 mm, 0x940C LensType2 0x8019, flash trace lines.
- `read-stall-ms=300` at LBA 16384: one held CMD18 (start and end trace lines).
- `delay-us=200`, `chain-mask=0x8000`: 0 `nochain` events.
- `ms-present=on`: +0x10 reads 0x0D000000 instead of 0x0D010000.
- The ffmpeg warning prints only when the option is on and ffmpeg is missing.

The read-stall and DMAC smoke runs each passed capture, playback and lever OFF, alone and together. One earlier combined run, made while a parallel QEMU build was loading the host, stopped after the sub-micro power-off ack. A repeat without the build passed.

### Keys (QEMU window)
| Host key | Camera button | Emulated hardware path |
|---|---|---|
| Enter (or keypad Enter) | control wheel centre (OK) | ADC unit 1 ch 1 (ch 0x0D) ladder, level 45 |
| ↑ / ← / ↓ / → | control wheel up / left / down / right | same ladder, levels 182 / 356 / 520 / 686 |
| Delete / Backspace (Mac: ⌫) | DELETE (trash) | ADC unit 1 ch 0 (ch 0x0C) ladder, level 45 |
| `M` | MENU | sub-micro slot A frame byte 28 bit 2 |
| `P` | PLAY (playback) | sub-micro slot A frame byte 28 bit 1 |
| `F` | flash head: each press flips it up / down | sub-micro slot A frame byte 29 bit 1 (FLASH_POPUP, active low) |
| `R` | MOVIE (record) | GPIO P10.10, active low |
| `H` | Toggle the LCD panel hinge | GPIO P5.2, starts upright |
| `O` | power lever (slide switch: each press flips OFF / ON; starts ON) | sub-micro slot A frame byte 28 bit 0 (1 = ON); while the camera is off, lever ON powers it up |
| `S` | shutter half press (S1, key 0x1F1) | GPIO P0.1 + P0.11 low (active low) |
| `Shift+S`, or `Space` | shutter full press (S1 + S2, key 0xA7) | additionally GPIO P1.5 + P0.13 low |
| `T` / `W` | zoom lever tele / wide (slow) | ADC unit 1 ch 3 (ch 0x0F), level 400 / 478 (value 0x8001 / 1 → event0 610 / 611) |
| `Shift+T` / `Shift+W` | zoom lever tele / wide (fast) | same channel, level 301 / 162 (value 0x8002 / 2) |
| `]` / `[` | control wheel rotate CW / CCW (event0 525 / 526); `Shift` = x4 | `cxd90014-jog` 16-bit counter at 0xF2404014 (`../../docs/RE/emulator/RE_WHEEL_ZOOM_DATE.md`) |

Keys are also accepted from the HMP monitor: `sendkey ret 300`, `sendkey down 300`, `sendkey m 300`, ... Hold keys for about 300 ms: av-cam samples the buttons only every ~43 ms of guest time, and the default 100 ms press is often missed.
The ↑ / ↓ / ← / → arrows drive the control-wheel 4-way **and move the stock MENU highlight in that exact direction** (verified in the 3×2 tile menu, `../../docs/RE/emulator/RE_ENGINE_TICK.md` §11.6). The ADC ladder levels are firmware-verified (`RE_INPUT_I2C_POWER.md` §7), so when a single key is sent and the UI is allowed to settle before the screendump, ↑ = up, ↓ = down, ← = left, → = right, with no swap. **For scripted menu navigation send one directional key at a time and wait (a few seconds) before the screendump**: the whole input→engine→UI→GPU pipeline lags by roughly one key, so firing keys back-to-back makes a screendump show the *previous* key's result and look like "↑ went left". This latency is firmware/engine timing (av-cam ~43 ms sampling + input.ko 4×10 ms debounce), not a key-mapping bug.
QEMU's own hot keys: Ctrl+Opt+G releases the mouse, Ctrl+Opt+1 / 2 switch between the panel (console 0) and the debug frame-buffer view.
Keys pressed in the first ~20 s after the first-boot dialog appears are ignored by the firmware (input service not active yet).

**Shooting mode ("mode dial").** The a5000 has **no mode-dial hardware** — the shooting mode is a soft dial (the on-screen `PAS_ModeDial` widget) whose position is persisted in Backup, not a key/ADC/GPIO input (`../../docs/RE/emulator/RE_MODE_DIAL.md`). To boot in P/A/S/M instead of SCN use the machine option **`-M sony-a5000,shoot-mode=p|a|s|m|scn`** (verified: OSD SCN→P, SCN→M); it pre-sets the persisted dial (Backup 0x1070009 exposure mode + 0x10708BF dial position) in the RAM Backup copy via the loader, exactly as the on-screen selector would. There is no host **key** for it (adding fake dial hardware would break fidelity).

**Orientation sensor inputs.** Use `-M orientation-inputs=ll|lh|hl|hh` or
`qom-set /machine orientation-inputs hl` through the monitor. The two
letters control low/high stimuli on ADC unit 0 channels 6 and 7 in
that order. The default `ll` preserves the existing level input.
See [orientation ADC verification](../../docs/RE/emulator/RE_SA_JPEG.md#11-orientation-adc-stimulus).

### USB (virtual cable)
The USB device controller (`cxd90014-usbhdc`, `../../docs/RE/emulator/RE_USB_DEVICE_CONTROLLER.md`) serves the camera's real USB gadget over
TCP with the "A5KU" protocol (`../../docs/RE/emulator/RE_USB_HOST_PATH.md` §5). A connected TCP client is a plugged cable (VBUS on); when the
client disconnects the cable is pulled. Without a client the camera sees no cable, as before. The cable stays plugged across
a guest reboot.
```sh
./run.sh -M usb-socket=127.0.0.1:7643        # or: -chardev socket,id=usb0,host=127.0.0.1,port=7643,server=on,wait=off -global cxd90014-usbhdc.chardev=usb0
```
Host side: Sony-PMCA-RE with the `socket` backend from `tools/pmca-socket/` (see its README):
```sh
python3 pmca-console.py info -d socket       # A5K_USB=host:port (default 127.0.0.1:7643), A5K_USB_TIMEOUT=ms, A5K_USB_DEBUG=1
```

### NFC (virtual phone)
The board's NFC "One-touch" chip (`a5k-nfc`, a FeliCa Plug–class dynamic Type 3 tag on SIO2, `../../docs/RE/emulator/RE_NFC.md` §4) is
always present; with no phone on the antenna (default) the firmware sees an idle tag like on the real camera. A host
"phone" talks to it over a chardev with a line protocol:
```sh
./run.sh -chardev socket,id=nfc,host=127.0.0.1,port=7644,server=on,wait=off -M sony-a5000,nfc=nfc
nc 127.0.0.1 7644
tap            # field on, wait for the chip power-on, read the tag, hold 500 ms, field off ("tap 2000" holds 2 s)
read           # read AIB + NDEF and decode: aib ..., ndef ..., mime application/x-sony-pmm ssid=... pass=..., aar ..., done
cmd 06 01 80 00   # one raw reader command [cmd][n][block list] -> resp <hex> | timeout (no reply in 2 s)
field on|off   # RF field (RFDET P0.8 low / high)
status         # power, SEL, field, last set-parameter frame, IRQ count
```
- The tag is live only while the firmware has NFC switched on (shooting/playback screen, N-mark shown); in the MENU or with
  NFC off the chip stays unpowered and commands time out. The answers (the camera's Wi-Fi Direct SSID/passphrase from
  Backup, PlayMemories app record) are built by the stock firmware, not by the model.
- After the last NDEF block is read the firmware hands over: the UI leaves the shooting screen for PlayMemories Camera
  Apps ("searching for access point"), which ends with "no access point found" because there is no Wi-Fi model yet.
- Async lines from the model: `ev power on|off`, `ev setparam <hex>`. Trace: `-trace 'a5k_nfc_*'` (the reply trace
  contains the tag bytes, i.e. the camera's Wi-Fi credentials: keep such logs local).

### Wi-Fi (virtual air)
The AR6003 SDIO module on mmc1 (`ar6003-sdio`, `../../docs/RE/emulator/RE_WIFI.md`) is present by default (`-M wifi=on`, the stock
hardware; `wifi=off` leaves the bus empty, the menu then shows "System Error" when Wi-Fi starts). The stock kernel driver
and userspace run unmodified; the chip firmware is an HLE that also plays the radio and its peers ("virtual air"). Without
a netdev the camera can still turn Wi-Fi on and scan, but frames leave nowhere. Attach one QEMU netdev for the whole air:
```sh
./run.sh -netdev user,id=w0,net=192.168.77.0/24,hostfwd=tcp:127.0.0.1:8080-:80 -global ar6003-sdio.netdev=w0 \
  -global 'ar6003-sdio.aps=ssid=TestAP,psk=testpass123;ssid=OpenAP,ch=1'
```
- `aps=` lists the virtual access points the camera scans and joins (`ssid=`, optional `psk=` = WPA2-PSK/CCMP passphrase,
  `ch=` 1–13, `bssid=`; entries separated by `;`, default one open `QEMU-AP` on channel 6). In station mode the netdev is
  the network behind the AP: `-netdev user` gives the camera an address over DHCP and reaches the host at the slirp
  gateway (192.168.77.2 above).
- `ar6003-sdio.mac=` sets the module's MAC (default `02:a5:4b:00:00:01`, locally administered; `-nic user,model=ar6003-sdio`
  works too and then uses QEMU's generated MAC).
- AP / smartphone mode (Send to Smartphone): when the camera starts its own network a virtual client can join it with
  `qom-set /machine/ar6003 client-join "SSID,PASSWORD"` (HMP; the SSID and password are the ones the camera shows; an
  empty SSID joins whatever the camera started) or automatically with `-global ar6003-sdio.client=auto
  -global ar6003-sdio.client-psk=PASSWORD`. The netdev peer then stands in for that client (its MAC is rewritten), e.g.
  `-netdev user,id=w0,net=10.0.0.0/16,host=10.0.1.200,hostfwd=tcp:127.0.0.1:8080-10.0.0.1:8080`.
- Trace: `-trace 'ar6003_*'` (SDIO commands, BMI, HTC, WMI, the air, EAPOL).

### HDMI (virtual cable)
The on-SoC HDMI transmitter (`cxd90014-hdmi`) and CEC controller (`cxd90014-cec`) are polled by the
stock `hdmi.ko` / `cec.ko` with no IRQ (`../../docs/RE/emulator/RE_HDMI.md`). By default no cable is plugged and the
camera behaves exactly as before. `-M hdmi=on` plugs the cable into a virtual 1080p TV; it is
hot-pluggable at run time.
```sh
./run.sh -M hdmi=on                              # boot with the cable in
# or, from the HMP monitor, at any time:
#   qom-set /machine hdmi on     (unplug: ... off)
```
- The HDMI picture is **QEMU console 1** (`-display` window: Ctrl+Opt+2 shows it; headless:
  `screendump FILE vph 1`). The panel stays on console 0. With no cable console 1 shows a "no signal"
  surface.
- The firmware reads a built-in generic 1920×1080p60 EDID over the TX's DDC master; `-M hdmi-edid=FILE`
  (128 or 256 bytes) supplies a real monitor's EDID instead. The EDID carries a CEC physical address so
  the camera's CEC allocates a logical address and the virtual TV answers the basic queries.
- For an opt-in native playback check, run `qom-set /machine/cec x-test-tv-right true` in the monitor.
  The virtual TV sends one Right press and release when the camera has an allocated CEC address and
  RX enabled. [S87 test and results](../../docs/RE/emulator/RE_HDMI.md#virtual-tv-right-test)

### Guest shell (Track B)
A root shell inside the running guest, next to the stock UI (`../../docs/RE/emulator/RE_GUEST_SHELL.md`). `A5K_SHELL=<port>` sets the machine
option `console=ttyAM1`: only the `console=ttynull` token of the stock cmdline becomes `console=ttyAM1 amba2.console=1`, and
UART2 (unused by the stock system) is served as a TCP socket. Stock init then runs its own root `ash` there; the UI comes up
as usual. Without the option the cmdline is unchanged.

> **Emulator-only developer aid.** The real camera has no accessible UART: on real hardware every CFW / deployment step
> goes over USB. Use this shell for inspecting and iterating inside the emulator; test real deployment flows over the
> USB virtual cable (`pmca-console`).
```sh
A5K_SHELL=46310 ./run.sh                      # = -M console=ttyAM1,shell-socket=127.0.0.1:46310 -serial null
python3 tools/a5kshell.py --port 46310        # interactive (Ctrl-] quits); --job-control makes Ctrl-C work
python3 tools/a5kshell.py --port 46310 push hello            # -> /android/a5k/hello (tmpfs, exec ok), md5 checked
python3 tools/a5kshell.py --port 46310 run '/android/a5k/hello; echo rc=$?'
python3 tools/a5kshell.py --port 46310 pull /android/a5k/out.bin out.bin
```
- Transfers use stock busybox only (`stty raw` + `cat`, ~50 KB/s) and are checked with md5. Push targets outside `/android`
  are refused (needs `--force`); `/android` is a tmpfs, so pushed files are lost at power-off.
- Keep the shell socket drained: UART output is written with `qemu_chr_fe_write_all()`, so a client that stays connected
  but stops reading blocks the vCPU that prints (with the BQL held) and with it the whole machine. Leave `a5kshell.py`
  running (it keeps reading) or disconnect.
- Other machine options: `console=ttynull|ttyAM1|ttyAM0`, `debug-console=on` (= `console=ttyAM1`; with `run.sh`:
  `A5K_DEBUG_CONSOLE=1` puts it on stdio). Without `shell-socket=` UART2 is the third `-serial`
  (`-serial null -serial null -serial tcp:...`). `console=ttyAM0` (`A5K_DEBUG_CONSOLE=ttyAM0`) is for early-boot logs only:
  UART0 belongs to av-cam's monitor and the UI does not start.
- Host load: do not run the emulator at background priority (e.g. `taskpolicy -b`) or many instances on one busy host.
  A starved guest CPU0 exposes a firmware race that real hardware never hits (kernel oops `PC is at 0x4394aa4c`, task
  `liro-kliro_113`; open, `../../docs/RE/emulator/RE_ENGINE_OOPS.md`).
- The firmware's idle power save turns the camera off after about 5 minutes without key input (VM suspended until the
  power lever `O`, `S`/`M`/`P` or HMP `system_wakeup` powers it on again). Like the real camera this is a warm off: the
  next power-on resumes the kept RAM image (HOT resume, `warm-resume=on`), and the debug shell survives it (the debug
  console runs with `loglevel=4` to avoid a Sony UART driver deadlock, `../../docs/RE/emulator/RE_UART_RESUME.md`); with `-M warm-resume=off` it cold-boots and `/android/a5k` is lost. Send a harmless
  key over HMP now and then, or work within that window.

## Status (2026-11-15)
- ✅ Guest root shell next to the stock UI (`../../docs/RE/emulator/RE_GUEST_SHELL.md`): `console=ttyAM1` + `shell-socket=` (UART2), `tools/a5kshell.py` push/pull with md5 check; a static ARM binary pushed to `/android/a5k` runs while the shooting screen stays up. `debug-console=on` now maps to UART2 (UART0 = av-cam's monitor port; `console=ttyAM0` warns that the UI will not start)
- ✅ Quad Cortex-A5 (VFPv4-D16), GIC, L2C-310, CXD4115 timers/WDT, SYSCTL, PL011, clock generator, USB OTG/HDC reset, BOSS DMAC
- ✅ Timing fidelity (`../../docs/RE/emulator/RE_EMULATOR_FIDELITY.md`): jiffies follow real time under MTTCG (lost tick matches slewed back, 0.63 → 1.00); **deterministic SMP mode** `-accel tcg,thread=single,rr-parallel=on,rr-quantum=100000,rr-irqoff-grace=4096,rr-shift-min=1,rr-shift-max=4,rr-irq-hold=1 -icount shift=auto,sleep=on` (`A5K_DET=1`) closes the `liro.ko` suspend race and the av-cam `kliro_*` oopses (0 in 27 APO cycles, guest time 0.84–1.0 × real); `rr-irq-hold` delivers a cross-CPU interrupt at the sender's position in the round, which closed the CPU hot-unplug stall in the off sequence (§17.3); GPU jobs run on a worker thread
- ⏳ Power-off sequence occasionally stops after the sub-micro ack (3 in 33 APO cycles, deterministic mode; `RE_EMULATOR_FIDELITY.md` §4.5)
- ✅ SD card remove / insert at run time: `qom-set /machine sd-card on|off` + HMP `eject -f sd0` / `change sd0 FILE` (`tools/a5kkey.py card out|in`); NO CARD and the stock image-database dialog appear like on the camera; `-M sd-card=off` boots with the slot empty
- ✅ SS power-on from the factory WBI (`-M wbi-snapshot=DIR`) restored (it had been dropped by an overlay export); HOT / SS / COLD chosen from the off data and `pm.sus_error`; SS still stops at the `im.elf` settings assert (`RE_WARM_RESUME.md` §8)
- ✅ `tools/a5kkey.py` (control map + card / HDMI / wake helper) and `tools/a5k_regress.sh` (boot, shell, jiffies, keys, USB MTP, APO cycles, card; ~4–6 min)
- ✅ NAND: ARM7 NAND firmware HLE (mailbox, LDEC LZ77) + raw NAND backing file; `provision.sh` writes a NAND dump through the Sony FTL
- ✅ Two-stage boot like the real camera (`docs/BOOT.md`): the bootloader's NAND work is replayed through the Sony NAND stack, then the **kernel read from NAND** boots
- ✅ Stock init → compressed rootfs and /usr mounted → 33 kernel modules → Android → **LIRO starts the av-cam.bin camera engine** → im.elf creates the input devices and initialises GLES
- ✅ Engine hardware: SYSV frame timer, VPH vsync 60 Hz (IRQ 98/101/102), SIO, GPIO, ADC → VDF programs the 640×480 panel
- ✅ av-cam memory DMA, sub-microcontroller HLE (transport + recorded frame replay, `../../docs/RE/emulator/RE_SUBMICRO_LINK.md`), camera timing event block 0xF3C30000 (engine frame 29.97 fps + 1 MHz comparators)
- ✅ GIC SPI targets from the real camera → CPU1-3 tick, RCU healthy → stage i0/i1/i2 and appFw initialised
- ✅ BOSS LDEC LZ77 decoder (memory mode, /dev/ldec), per-CPU hwtimers free-running → VPH programs the panel OSD layer every frame
- ✅ **GPU P3D command-list execution** (decoder, rasteriser, textures, blending, `../../docs/RE/emulator/RE_GPU_P3D_CMD.md`) + shader interpreter (`../../docs/RE/emulator/RE_GPU_P3D_SHADER.md`) + RGBA4444 OSD → **the stock UI renders in the QEMU window**
- ✅ SD card: sub-micro slot switch model → stock media stack initialises the card and reads FAT
- ✅ Camera buttons (`../../docs/RE/emulator/RE_ENGINE_TICK.md` §11): wheel/centre = ADC ladder ch 0x0D, DELETE = ch 0x0C, MOVIE = GPIO P10.10, MENU/PLAY = sub-micro slot A byte 28
- ✅ Sub-micro RTC (`../../docs/RE/emulator/RE_RTC.md` §9): camera clock = host time (`-rtc base=`), a date set in the menu is acknowledged and kept for the session → a normal boot goes straight to the shooting screen
- ✅ First-boot setup (`rtc-lost=on`) completes: area (world map) → date/time → PlayMemories notice → shooting-screen OSD
- ✅ Lens serial HLE (`../../docs/RE/emulator/RE_LENS_EMOUNT.md` §9, §10): `lens=none` = the firmware's empty-mount idle state (BL state 0, "no lens"); `lens=ekit` = a kit-lens MCU model (`a5k-lens`) that acknowledges lens power, echoes the mount handshake, then speaks the E-mount serial protocol over **UART1** (new peripheral-paced mode of `cxd90014-mdma`, ch0 RX ring / ch1 TX). It completes the whole startup handshake — capability bitmap (block 1), lens info (7), startup info (9) and blocks 0x0b/0x08/0x0d/0x10/0x0a — so the firmware recognises the lens and settles in BL state 0x05 with no SYNC-TIMEOUT/DETACH escalation. The live-view fields that still read "F--"/no focal length come from the periodic Info1/2 frames and lens-info aperture bytes, which are **not decoded** (undecoded content, `../../docs/RE/emulator/RE_LENS_EMOUNT.md` §9.8)
- ✅ Shutter idle level fixed (the camera had booted with S1/S2 held): MENU and the wheel centre button now work in shooting mode; shutter and zoom lever wired (`../../docs/RE/emulator/RE_ENGINE_TICK.md` §12)
- ⏳ With SD: the image-database repair view (AUTOREPAIR) stays blank, and Format from the menu hangs; neither issues an SD command — under investigation
- ✅ GPU: all 779 draws from first boot to the shooting screen render (Rigel compositing included); depth/stencil, mipmaps, border wrap added and tested with synthetic lists (`tools/test_dmp_p3d.py`, `tools/test_dmp_shader.c`)
- ⏳ GPU: geometry programs (real point/line drawing), 14 GLES1-package shader opcodes, ETC1, depth/mip memory layouts unconfirmed (`../../docs/RE/emulator/RE_GPU_P3D_CMD.md` §7)
- ✅ Updater mode: with `/setting/updater/mode` in the emulated NAND the stage-1 loader boots the updater core (nflasha1) like the bootloader; it reaches a root shell and the UFP USB wait (`../../docs/RE/emulator/RE_UPDATER_BOOT.md`)
- ⏳ Camera front end: sensor writer (P2S, IRQ 38), front-end frame IRQs, AIF channel groups (IRQs 40–50) modelled; capture errors gone. YC output now reaches VPH ch51 (SYSV master-clock fix, `../../docs/RE/emulator/RE_LIVEVIEW.md`); live view still black because no ISP writes the plane (`../../docs/RE/emulator/RE_SENSOR_ISP.md` §7)
- ✅ SA DSP cores: null model (`cxd90014_sa.c`) completes the imager's defect-table job → the engine reaches monitoring; the shooting screen now shows the exposure readout (shutter/aperture scales). Live view now reaches YC state 2 (the SYSV master-clock fix; `437737D4` ~3/s, VPH ch51 programmed — measured 2026-11-16, `../../docs/RE/emulator/RE_LIVEVIEW.md`); PLAY and SD work: no-card playback view; with a card the image-database dialog creates the database on the card (first SD writes) (`../../docs/RE/emulator/RE_PLAYBACK_SWITCH.md`)
- ✅ Live-view path: with SYSV as the master V clock the firmware enables the panel YUV layer and programs ch51 every frame (`../../docs/RE/emulator/RE_LIVEVIEW_PIPELINE.md`). ch51 is an 8-bit luma plane (1024×516) scaled to the panel; nothing fills it yet (no ISP model), so it is black like a capped lens; `-global cxd90014-aif.lv-source=bars|ramp|file:PATH.pgm` writes a test luma frame into that buffer at the resize output (debug, `../../docs/RE/emulator/RE_LIVEVIEW_IMAGE.md`)
- The LCD test option `-global cxd90014-vph.x-zebra-preview=on` renders diagonal marks over the luma window programmed by the native Zebra setting. Use it with a bright `cxd90014-aif.lv-source=file:PATH.pgm` scene. The default is off. The diagonal geometry and darkness are synthetic. [Register measurements](../../docs/RE/backup/0003.%20zebra-live-apply-path.md)
- ⏳ Still capture (lever-off RAW pass, `../../docs/RE/emulator/RE_RAW_DEVELOP.md`): the stage-1 loader now loads the bootloader load table's `\sabin\` rows (Backup 0xFA0080: `idt_cam.bin`, `sa_dfdet.bin`) → IDT init OK and the cold-boot ZIT defect job succeeds; IDT develop block (IRQ 72) and OPD units (IRQs 67–70) modelled → the lever-off capture passes the RAW development pass (flag 22 0x40/0x400) and the IRQ 69 OPD pass, then stops at a deliberate trap in task 74 (`439B193C`, result handling, not decoded)
- ✅ USB device (`../../docs/RE/emulator/RE_USB_DEVICE_CONTROLLER.md` §9, `../../docs/RE/emulator/RE_USB_HOST_PATH.md` §9): F_USB20HDC + HDMAC + VBUS glue model with a TCP virtual cable ("A5KU"); the camera enumerates (MTP 054C:08D3), `pmca-console info -d socket` prints ILCE-5000 / 1.10, `install -f <apk>` installs an app that then appears in the Application List and starts (`../../docs/RE/emulator/RE_USB_APP_INSTALL.md`), and the updater core enumerates as 054C:03E2 and runs the PMCA updater shell. After SWITCH_MODE the camera powers off like the real one (sub-micro power-off handshake, DDR controller, p0.10 power-off line) and the sub-micro power-cycles it into the updater: `pmca-console updatershell -d socket` reaches the updater shell with no manual reset (second PMCA run with `-m ILCE-5000`, `../../docs/RE/emulator/RE_REBOOT.md`). Machine option `poff=auto|restart|off` (default `auto`) decides what the power-off line does: `auto` follows the off data the CPU sent in the slot-A TX frame (+0x15 = 0x20 → power cycle, otherwise the camera stays off = VM suspended, `info status` → `paused (suspended)`; power lever `O`, after an idle power save also `S`/`M`/`P`, or HMP `system_wakeup` powers it on again, `../../docs/RE/emulator/RE_REBOOT.md` B.7). A warm off (idle power save, power lever) with `sus_error` 0 keeps DDR and the next power-on resumes the running system in place like the real camera's HOT boot (same screen, uptime continues, no stage 1; CPU fix: MMU enable takes effect for instruction fetch at the next branch); `-M warm-resume=off` restores the cold power-on (`../../docs/RE/emulator/RE_WARM_RESUME.md` §7).
- ✅ NFC (`../../docs/RE/emulator/RE_NFC.md` §4): board-level FeliCa Plug–class tag on SIO2 (`a5k-nfc`); RFDET idles high (the firmware no longer sees a phone at boot), one IRQ 125 per reader command (stub makes 125 edge-triggered, H), host "virtual phone" (`nfc=<chardev>`: `field`, `cmd`, `read`, `tap`, `status`). A tap reads the firmware-built NDEF tag (AIB + `application/x-sony-pmm` Wi-Fi Direct record + PlayMemories AAR), writes are rejected (`01A5`), and the handover opens PlayMemories Camera Apps, which stops at the Wi-Fi start (no Wi-Fi model yet)
- ✅ HDMI (`../../docs/RE/emulator/RE_HDMI.md` §6): on-SoC TX core (`cxd90014-hdmi`, 0xF2A24000) + CEC (`cxd90014-cec`, 0xF3C10000), polled with no IRQ. `-M hdmi=on` (default off = no cable, stock) plugs the cable into a virtual 1080p TV; it is hot-pluggable at run time (`qom-set /machine hdmi on`). The firmware detects HPD, reads the built-in generic EDID over the TX's DDC master (`edid=<file>` to override), programs the TX (PHY on, AVI VIC 16 = 1080p60) and switches the **line** output on; the camera UI then appears on **QEMU console 1** (`screendump FILE vph 1`), scaled to 1920×1080, with the panel on console 0 as before. CEC allocates a logical address and the virtual TV answers Give Physical Address / Power Status. Fix along the way: SYS_STAT +0x024 bit0 is a "busy" flag that reads 0, not OMAP4 P_STABLE (the power-on cell waits for it to clear). Cable out = unchanged, no CEC churn
- ⬜ Sensor/ISP (live view), lens aperture/focus/zoom content (periodic Info frames, undecoded), audio
- ⬜ Live F-number on the OSD (`../../docs/RE/emulator/RE_LIVEVIEW.md` §3, re-measured 2026-11-16; corrects `../../docs/RE/emulator/RE_LENS_EMOUNT.md` §11.7): the live-view/AE pipeline now **runs** (YC state 2 reached, AE float path `4372A38C` hit 128–180×/run), yet the OSD still shows `F--`, so the F-number is **not** gated on YC state 2. With `lens=ekit` the lens link goes idle after the 8 startup blocks (zero periodic block 5/6 even with live view running), so av-cam never fetches a current aperture and `camInfo.fNumber` stays invalid. The real gap is the **periodic lens-aperture request trigger** (not the VD we model); SDCom `0x1002` also times out (daemon not Scalar-active). `a5k-lens` has inert `aperture` / `focal-length` props as the knob for when that trigger is decoded

## Firmware and legal notice
- This repository contains **no Sony firmware, binaries or device dumps.** To run it you need a NAND dump extracted from **a camera you own** and files from Sony's publicly distributed official updater (see `data/README.md`). Do not upload those files to this repository or its issues.
- This project is **not affiliated with, endorsed or sponsored by Sony Group Corporation.** "Sony", "α", "ILCE" and "BIONZ" are trademarks of their respective owners.
- The documents are reverse-engineering observations made for interoperability (emulation). Analysing or bypassing protection features such as battery authentication is out of scope.
- Work on real hardware is at your own risk. This emulator never writes to a real camera.

## License
- QEMU code (`qemu-overlay/`, `patches/`), `tools/`, `provision/` and scripts: **GPL-2.0-or-later** (`LICENSE`, same as QEMU)
- Documentation (`docs/`, `*.md`): **CC BY 4.0**
- QEMU itself remains under its original authors' licenses (`qemu/COPYING`, `qemu/LICENSE`).
