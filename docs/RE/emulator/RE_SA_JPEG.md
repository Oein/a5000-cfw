# RE: the JPEG codec on the SA (ZIMA) cores, the SPICA units, and the emulator's JPEG HLE (fw 1.10)

Scope: after develop, a still capture stops in the SA DSP stage (`RE_ENGINE_START.md` §2.5). This document covers:
- the JPEG driver's protocol with the SA cores;
- the SPICA image accelerator that feeds the still encoder;
- the HLE that stands in for the Sony DSP programs (`sa_jpeg_*`, `sa_zima_*`).

Method:
- static: Ghidra on av-cam (VA base 0x43541000, Thumb);
- runtime: the `a5ktrace` plugin (probes on the SDF error logger `43621BAC`) and QEMU trace events (`cxd_sa_*`,
  `cxd_spica_*`).

Tags: `[V]` = read from the code or seen at run time, `[H]` = inference, or a choice made by us. Related documents:
`RE_SA_DSP.md` (SA manager, register map, the "null SA"), `RE_ENGINE_START.md` §2.5.

---------------------------------------------------------------------------------------------------------------------

## 0. Summary

| Question | Answer |
|---|---|
| Who encodes the still JPEG? | The JPEG driver task `tsk_jpeg` (loop `438C5790`, queue 0x640100), through the SA manager (task 44, queue 0x101), on SA0 ("ZMA0"). The main image is encoded in **vertical strips** ("tanzaku": `dgi_jpeg_tanz_ready` / `_tanz_encode` / `_tanz_sort`). The input is streamed from the SPICA accelerator. The 1920×1080 preview and the 160×120 thumbnail use the plain encode. [V] |
| Why was SA0 booted three times with no file? | Two blockers in a row. (1) **SPICA was not modelled.** The SDF step `43A1B196` → `ddl_spica` `438DA7A4` waited 20 s for its callback flag (log 0x7053 / 0xEE). The module failed (0x6017 / 0x658), and SDF closed the JPEG driver and retried the whole module, which re-opens the driver and reboots SA0 [V]. (2) **Nothing answered the command doorbell** at SA `+0x00C` [V]. |
| What does the HLE do? | SPICA: completes jobs (status bit 4 / bit 12, IRQ 81). SA0/SA2: answers the doorbell. Encode writes a baseline scan that matches the header the CPU wrote. Strip encode reports sizes, and the strip sort writes the whole scan. Decode runs a real baseline decoder. Fill fills. All **[H] HLE**: the picture is synthetic, not the camera image. |
| Result | A full press writes `DCIM/100MSDCF/_DSC6486.JPG` and `_DSC6486.ARW` through the firmware's own file path. The JPG decodes on the host. Playback decodes the preview and shows the picture: the resize/rotate unit copies it into the display buffer in two strips (§7). |

---------------------------------------------------------------------------------------------------------------------

## 1. Open: booting the codec program [V]

1. `ddl_jpeg_open` (`438BD014`) → `tsk_jpeg` cmd 0 → `438C39D4`. This sends cmd 0x14 to queue 0x101:
   - byte 9 = codec, from table `43B2DD2C`: open modes 0/2/4/5/9 → 0xE0, 1/3/6/7/8 → 0xE8;
   - byte 10 = system mode.
2. Task 44 (`43ACA518`) allocates a handle and replies 0x14 (the "sa_ack") at once. Byte 0x15 is the codec unit,
   from table `43B2F8BC`.
3. The loader `43922E78` case 0xD/0xE (SA0) → `43922DB0` programs SA0:
   - reset 0x11, clock 5;
   - `+0x150` = boot table, `+0x110` = cfg + 0x38;
   - `+0x008` = 0x80000000, `+0x030` = the entry of `sa_zima_startup_zma0`;
   - the state-1 arm `43925E44` (mask 0x80);
   - then `+0x000 |= 1` and `+0x004 |= 1`.
4. The completion is source A with factor bit 0x80 (the model raises 0x80 for a mask-0x80-only arm). Handler
   `43925888` case 0, state 1:
   - it does not read the factor or the SA→host mailboxes;
   - it marks the unit ready (cfg + 0x15 = 1, `4391C0DC`);
   - it clears the mailboxes and sends the pending 0x15 reply (the "sa_comp").
5. `tsk_jpeg` `438C3598` allocates the unit's work area (`438BF1F4`). The unit struct `438BED90(unit)` holds:

   | Offset | Content |
   |---|---|
   | +0x20 | command buffer A = base |
   | +0x24 | command buffer B = base + 0x180 |
   | +0x28 | sort command = base + 0x300 |
   | +0x2C / +0x30 / +0x34 | reports at base + 0x500 / + 0x580 / + 0x600 |

---------------------------------------------------------------------------------------------------------------------

## 2. Commands: the doorbell [V]

A JPEG operation (for example `ddl_jpeg_encode`, `43AB55F8`) sends cmd 0x31 (24 bytes) to task 44:
- byte 0x12 = command type;
- word 0x14 = command-buffer address.

Task 44 (`43ACB6DC`) accepts it only on a booted unit. Dispatch is in `439262BC`; channel C is in `43926190`:

| Channel | Word 0 | Word 1 | Doorbell | Completion | State word |
|---|---|---|---|---|---|
| A | `+0x110` = seq << 24 \| type << 8 | `+0x114` = command buffer | `+0x00C` byte 0 = 1 | source A (IRQ 51 on SA0) | `0x43E10FF8` = 2 |
| B | `+0x150` | `+0x154` | `+0x00C` byte 2 = 1 | source B (IRQ 52) | `0x43E10FFC` = 2 |
| C (sort) | `+0x210` | `+0x214` | `+0x00C` byte 0 = 2 | source C (IRQ 53) | `0x43E11000` = 2 |

- seq runs from 1 to 255. Strip ready and strip encode alternate between channels A and B (run time).
- Each channel has at most one command outstanding.
- Any factor bit on the source completes the command. The state-2 handler `43925A00` builds the result:
  - b10 = factor;
  - b14..15 = the low half of `+0x120`;
  - word 16 = `+0x124`.

  Then it calls the client callback (`438C0FE8`, `438C47C8`, `438C2198` or `438C4D54`). The callback reads the
  command's report (below) and passes `(error, size)` on.
- Close sends type 0xEA (terminate) the same way.
- Cancel (cmd 0x32) sets `+0x110` byte 0 = 1 as an abort request.

### 2.1 Command types

| Type | Operation | Seen at run time |
|---|---|---|
| 0x14 / 0x16 | encode (0x16 = page or extent mode) | 0x16: 1920×1080 preview and 160×120 thumbnail of each still |
| 0x11 | decode | playback: the 1920×1080 preview (first try: the 160×120 thumbnail) |
| 0x1B | estimate (codeLength = rpt + 8 + 0x24B) | panorama canvas request 0 |
| 0x12 | rotate | Image Index portrait path |
| 0x13 | fill | playback: 1920×1080, value 0x00800080 |
| 0x18 / 0x19 | strip ("tanzaku") ready / encode | 3 pairs per still (16:9 L) |
| 0x1A | strip sort (channel C) | once per still |
| 0xEA | terminate | at close |

### 2.2 Encode command buffer (0x180 bytes, `43AB67A6`; the strip encoder `43AB69EE` uses the same layout)

| Offset | Content |
|---|---|
| +0x04 | bits 6:0 = o, the output start offset within a 128-byte line |
| +0x18 | MCU columns = (W + 15) >> 4 |
| +0x1C | lines (rounded up to 8) |
| +0x20 | pitch (pixels) |
| +0x34 | input YC address (packed 4:2:2 [H]); 0x65000000 = streamed from SPICA (strip encode, run time) |
| +0x44 | output base (128-aligned) |
| +0x48 | output capacity |
| +0x54 | strip encode only: per-strip table (0x600 bytes apart; one word per MCU row fits: 383 rows) [H] |
| +0x5C | report (rpt) address |
| +0x80 / +0xC0 | luma / chroma Q tables |
| +0x110.. | extent lists (mode 3) |

- The CPU writes the JPEG header itself (`438C1028`): 0x24B bytes **ending** at output + o for the plain encode.
  - It contains DQT (2 tables), DHT (4 tables), SOF0 (3 components, Y sampling 2×1 = 4:2:2) and SOS.
  - It starts with `FF DB`; there is no SOI, which the caller adds with its APPn.
  - For the strip encoder the header sits at output − 0x280 of the first strip (o = 0) [V, run time].
- The codec writes the entropy-coded scan from output + o.
- The report (16 bytes, read uncached):

  | Offset | Content |
  |---|---|
  | +4 | status: 1 or 2 = OK; 0x80 = buffer full; 0 or other = error |
  | +8 | bytes written from the output base, so codeLength = rpt + 8 + 0x24B − o |

- Status 0x80 is not fatal [V]. The strip callback `438C47C8` maps it to error 10. The SDF thunk (`43644B0C..`)
  turns error 10 into "re-encode" (a flag read by `43644CA0`). The SDF loop `43636750` then re-runs the encode with
  the next of 12 quality tables (`+0x1A4 + 4·i`). After 12 tries it fails with 0x6017 / 0x29C.

### 2.3 Strip ("tanzaku") encoding of the main image [V, run time]

A 16:9 L still (5456×3064) is encoded in three vertical strips:

| Strip | MCU columns (+0x18) | Width | Output (bus) | Capacity | +0x54 |
|---|---|---|---|---|---|
| 1 | 0x78 | 1920 | 0x1AC60280 | 0x7EA800 | 0x1AC00600 |
| 2 | 0x77 | 1904 | right after strip 1's output (128-aligned) | the rest | 0x1AC00C00 |
| 3 | 0x66 | 1632 | right after strip 2 | the rest | … |

- Each strip is a `tanz_ready` (0x18: 1 column, pitch 16) and a `tanz_encode` (0x19), on channels A and B.
- Between them SPICA (§5) runs one job per stripe of input.
- The CPU places strip k + 1 from strip k's report (+8).
- `dgi_jpeg_tanz_sort` (`438C5118`) then sends 0x1A on channel C. Its command buffer (0x200 bytes, `43AB6A5E`):

  | Offset | Content |
  |---|---|
  | +0x00 | u16 strip count (3) |
  | +0x04 | 0x17F = MCU rows − 1 |
  | +0x08 / +0x0C | lists of per-strip tables (bus) |
  | +0x10 | output base = header + 0x24B (the CPU wrote the 0x24B header right before it) |
  | +0x14 | capacity |
  | +0x24 | report |

- The client takes the report's +8 as the code length (`param + 0xFC`).
- The real core merges the strips' row segments into one raster-order scan. How it fixes the DC predictors and bit
  alignment across strip boundaries is not decoded.

### 2.4 Decode (playback), `438C07D0` from `ddl_jpeg_decode` `43AB56C0`

Command buffer (`43AB680E`; offsets confirmed at run time):

| Offset | Content |
|---|---|
| +0x04 | bits 6:0 = offset of the scan within the input |
| +0x18 / +0x1C / +0x20 | output MCU columns / lines / pitch (pixels) |
| +0x34 / +0x38 | input base (128-aligned, the scan starts at + o) / size counted from the base |
| +0x44 | output YC address |
| +0x5C | report address (the static reading "+0x58" was wrong) |
| +0x80 / +0xC0 | Q tables |

- The input is the scan right after the file's SOS; the file's DQT/DHT/SOF/SOS lie right before it in memory.
- The report status must be 1 or 2.
- Without a status, playback shows "Cannot display." (seen before the decoder was modelled).

Fill (0x13): +0x18 width (pixels), +0x1C lines, +0x20 pitch, +0x44 output, +0x68 32-bit value, report +0x5C.

---------------------------------------------------------------------------------------------------------------------

## 3. The HLE (`hw/misc/cxd90014_sa.c`, "ZIMA command doorbell") [H]

- A write to `+0x00C` that sets a doorbell byte starts a command on that channel. After `delay-us` (100 µs) the model
  does four things:
  1. it performs the command;
  2. it clears the doorbell byte;
  3. it raises factor 0x01 on the channel's source;
  4. it traces the command buffer (`cxd_sa_cbdump`, non-zero rows).
- Bus addresses map as PA = 0x80000000 + (bus & 0x1FFFFFFF).
- **Header lookup:**
  - The model searches the 1 KiB below the output (or input) for a DQT that parses through SOS.
  - The last header found is kept for the sort, whose output follows other data.
- **Strip (0x19):** geometry and quantisers come from the command buffer (+0x18, +0x1C, +0x80, +0xC0), so a strip needs
  no header. Before 2026-12-19 the model looked for one. The first strip of the first capture goes to the second stream,
  has no header below it, and was wrongly reported as full (status 0x80). The firmware then moved to the next quality
  level ([imaging/0016](<../imaging/0016. framing-crop-jpeg-tables-and-makernote-bytes.md>), section 2).
- **Encode (0x14 / 0x16):**
  - It writes a baseline scan with the header's own Huffman and Q tables, then `FF D9`.
  - The picture is synthetic: neutral chroma, a luma ramp from left to right, and a checker of 4×4-MCU tiles. Every
    block is DC only (AC = EOB).
  - Report: `{0, 1, o + n, 0}`, or status 0x80 if the scan does not fit.
- **Estimate (0x1B):** the panorama command from `43AB689A` supplies MCU
  columns, line count and quantization tables in the command buffer. In the
  observed request, output address and capacity were both zero, with the
  report address still present. The shared encode path previously reported
  status `0x80` on that request. The estimate path now counts the model's
  synthetic scan from the command geometry and luma quantizer using baseline
  Huffman codes. The native table packer `438C5BC8` places the first
  quantizer in bits 31:24 of the word at `+0x80`. A host replay of the
  captured command read quantizer 16 and wrote report status 1 with a
  56,287-byte scan estimate. The estimate excludes the header bytes that
  the native callback adds.
- **Strip encode (0x19):** reports the size of the strip's own scan (width = +0x18 × 16). Nothing is written.
- **Strip sort (0x1A):** encodes the whole picture (the SOF's size) at +0x10 and reports n.
- **Decode (0x11):** a baseline decoder:
  - Huffman, dequantise, separable float IDCT, with a DC-only fast path;
  - no restart markers;
  - output YC 4:2:2 in the byte order Cb Y Cr Y [H: the fill value 0x00800080 read that way is black];
  - a picture larger than the output is reduced by 2, 4 or 8 (point sampling);
  - report status 1.
- **Fill (0x13):** writes the value over the rectangle; report status 1.
- **Other types:** completion only.
- **Not modelled:**
  - the strip encoder's per-row tables;
  - extent-mode output split across pages;
  - rotate;
  - the abort request;
  - the real run time.

---------------------------------------------------------------------------------------------------------------------

## 4. Results (eng build `3602478f…` for the capture, `30fa83c0…` with the decoder)

Capture: lens kit, P mode, RAW+J, 16:9 L, Adobe RGB.

| Step | Result |
|---|---|
| SPICA | about 1100 path-A jobs and some path-B jobs per still, all completed. No 0x7053 log. |
| Strips | 3 × (0x18, 0x19): 1920×3064 → 158301 B, 1904×3064 → 157152 B, 1632×3064 → 135537 B (estimates). |
| Preview / thumbnail | 0x16: 1920×1080 → 55799 B, 160×120 → 583 B. |
| Sort | 0x1A: 5456×3064 → 414074 B at bus 0x1C00024B. |
| Card | `DCIM/100MSDCF/_DSC6486.JPG` and `_DSC6486.ARW` (20316160 B). The guest `ls` shows both; the host reads both from the SD image. |
| File structure | SOI, Exif APP1 (39752 B: ILCE-5000 v1.10, date, 160×120 thumbnail), MPF APP2, DQT/DHT/SOF0 5456×3064/SOS, scan, EOI at 0x6EFC3, MPF preview 1920×1080 at 0x6FC00. `ffmpeg -v error` decodes the main image and the preview with no error. |
| Playback | the PLAY key shows the image view ("16:9 17M RAW+J", exposure, date, 1/1). It runs 0x11 (the 1920×1080 preview) → 0x9D400000 and 0x13 fills. The decoded buffer holds the expected ramp (Y 0x18 at the left edge, 0xE8 at the right). |

---------------------------------------------------------------------------------------------------------------------

## 5. SPICA image accelerator (`hw/misc/cxd90014_spica.c`)

| Item | Content |
|---|---|
| Units | 0xF3810000 (unit 0, IRQ 81) and 0xF3910000 (unit 1, IRQ 82), 4 KiB each. Descriptor `438DC05C` [V]. |
| AIF channels | unit 0: 0x2F / 0x2D / 0x2E = group 0xF3811000; unit 1: 0x32 / 0x30 / 0x31 = group 0xF3911000 [V]. |
| Driver | `ddl_spica`, log module 0x0205. Init `438DA818`: `ena_int(81, 82)`. Path A: `438DA7A4` → `438DAFC8` → kick `43ABC4E6`. Path B: `438DA6D0` → `438DAC00` → `43ABC35E` [V]. |
| ISR | `43ABC22E` → `438DC46C`: reads `+0x10`, writes the value to `+0x14`, checks the AIF channels' error states (2 / 4). Bit 4 calls the path-A callback; bit 12 calls the path-B callback; bit 16 = error [V]. |
| Registers | `+0x00` = 0xF and `+0x08` = 0x7F at open; `+0x14` ack (open writes 0x11111); `+0x18` enable (open writes 0x11010); `+0x20` run (path A writes 1 after starting its AIF channels); path B writes `+0x100` (mode), a 12-bit coefficient table `+0x104..+0x148` and `+0x038`, then starts one AIF channel without `+0x20` [V]. |
| Model [H] | A `+0x20` write with bit 0 starts a path-A job; a `+0x038` write starts a path-B job. A job ends when the unit's AIF group completes (its "done" output), or after `fallback-us` (5 ms). The end sets bit 4 (A) or bit 12 (B); IRQ = `+0x10 & +0x18`; `+0x14` is W1C. No pixels are moved. |
| Device evidence | `/proc/interrupts`: liro-81 = 790, liro-82 = 0 [V]. |

---------------------------------------------------------------------------------------------------------------------

## 6. Open items

1. **Playback display.** Single-image playback shows the picture (§7). The pinned index view decodes the
   thumbnails and displays black cells. The sampled index canvas at `0x8CA00000` contains only fill values
   (pinned index observation below).
2. **Auto review.** With the original continuous drive and review Off, the camera stayed in shooting.
   A pinned-QEMU stock key run changed drive group 7 from raw 4 to 1 (single) and Auto Review group 51
   from raw 3 to 0 (10 s). After one shutter press the stock playback information overlay appeared
   without pressing PLAY, then returned to shooting. The central image area was entirely black in
   the sampled review frames. The before/after directory listings showed no new file at that checkpoint
   and the capture-window log contained no `cxd_sa_jpeg` event. This verifies the automatic view
   transition. Displaying captured pixels during the review remains open.

   The next pinned trial set group 7 to raw 1 and verified group 51 was Off.
   After a full press it sampled twelve frames, stayed in shooting
   funcMode 6, and still counted zero JPEGs. The trace included SA start
   events without a JPEG event, and the stopped card image had no
   `DCIM` directory. The runner failed to reopen the stock menu before
   the 10 s trial. For the next comparison, hold the drive configuration
   from the pinned flash run that successfully produced JPEG and ARW.
   A positive file count in each condition is required before judging
   whether review displays the new capture.

   In a further pinned run with the original drive value 4 and Auto Review Off,
   one shutter press produced two JPEGs from a count of zero. SA logged the main
   JPEG strips and the 1920 × 1080 preview encode. All twelve sampled frames
   showed shooting controls and the post-capture probe read funcMode 6.
   In the same VM, the stock menu changed group 51 from 3 (Off) to 0 (10 s)
   while drive stayed at 4. One further press increased JPEG count from two
   to four. Frames 1–7 showed shooting controls and frames 8–12 showed the
   automatic review overlay. The central 556 × 216 pixels were all black
   in each review frame. The post-capture probe returned to funcMode 6.
   This verifies that the black review reproduces even when the camera
   saves both JPEGs. The displayed capture remains unresolved.

   The stopped SD image contained four JPEG/ARW pairs, `_DSC6486` through
   `_DSC6489`. Each JPEG's 5456 × 3064 primary frame, 1920 × 1080 MPF preview,
   and 160 × 120 Exif thumbnail decoded offline. The preview luma and
   thumbnail luma each ranged from 24 to 232 in all four files, including
   the two saved while the panel showed a black review. The trace logged
   the preview and thumbnail encodes and contained no SA `0x11` JPEG decode
   in the sampled interval.

   A pinned repeat also captured the scanout registers and buffers while
   the review overlay was visible. Drive stayed at 4. With review Off
   the JPEG count rose from zero to two, and at 10 s it rose from two
   to four. The center of the review frame was black both before and
   after the memory dump. Panel control `0xF3440144` read
   `0x01000233`, with YUV enabled. The full 1,245,184-byte dump
   from the selected YUV address `0x8D068000` was zero. The OSD
   buffer at `0x8F7EE000` had 23,170 nonzero bytes. Three resize
   AIF channels referenced the YUV buffer's bus alias in the run.
   There were 1,370 starts on `0xF3881000` channel 3, 1,363 on
   `0xF30A1000` channel 0, and six on `0xF30B1000` channel 0.
   These starts show address programming. The trace has no
   corresponding data transfer evidence. The selected YUV buffer
   was empty at the review frame. The 1920×1080 preview and 160×120
   thumbnail from every JPEG recorded in the run decoded offline,
   with sampled luma spanning 24 to 232.

   A source-control run enabled the optional AIF live-view bars on
   pinned QEMU. It saved two JPEGs with review Off and two more with
   review set to 10 s. The visible review overlay selected YUV
   `0x8CF34000`; the first MiB contained 589,824 nonzero bytes.
   The trace window from before exposure through the review dump
   included nine bar injections into that buffer's bus alias via
   `0xF3881000` channel 3. At eight screen positions the review
   image showed the same luma levels as the preceding live view:
   191, 170, 134, 112, 79, 57, 22, and 16. The framebuffer and
   review overlay can therefore display a populated YUV plane.
   The visible pixels in this control came from the test pattern.
   The sampled capture window logged JPEG encode and fill jobs,
   with no type-`0x11` JPEG decode. The captured-image feed to
   review remains open.

   Three resize channel pairs at `0xF30B1000` appeared in that
   capture window. Channel 1 used the IIB address `0x60000000`,
   with control bit 11 set, and channel 0 referenced a DRAM alias.
   The original no-pattern run also showed this pairing. The
   pinned `aif_rot_move` handles the playback direction of
   channel 0 to channel 1 and returns early when either channel
   uses IIB. The paired review traffic is therefore outside that
   implementation. The review trace did not observe any
   `cxd_aif_rot` data movement.

   A pinned repeat with bars disabled and `-d unimp` enabled for
   capture logged a `0x3` completion at `0xF30B1000` after the
   second exposure. The model then reported that it had moved no
   pixels for the 1024×516 to 640×360 job. Channel 0 used DRAM bus
   address `0x0D19C000` with control `0x82001`, and channel 1 used
   IIB address `0x60000000` with control `0x60801`. The enabled
   YUV scanout subsequently pointed to `0x8D068000`, with all
   1,245,184 dumped bytes zero. The second scanout address held
   nonzero data. The trace locates a resize job that reports
   completion without a pixel transfer. The link between its IIB
   endpoint and the review scanout still needs to be traced.

   Within the same capture window, `0xF3881000` channel 3 was
   programmed with the bus alias `0x0D068000` nine times and
   `0x0D19C000` 24 times. The pinned model identifies this channel
   as the RC output and writes pixels there only when the optional
   live-view source is enabled. In this run the unimplemented
   IIB resize used one of the RC buffers while the display read
   another. These observations alone do not identify the transfer
   that supplies the captured image to the displayed buffer.

   A longer no-pattern capture sampled four RC buffer candidates
   before exposure and again during the review overlay. All four
   regions were zero at both checkpoints. This run selected
   `0x8CE00000` for the enabled YUV layer, and its independent
   scanout dump matched the zero-filled candidate byte for byte.
   The OSD buffer contained 22,863 nonzero bytes. The missing
   pixels were already absent from the source read by scanout.
   In the pinned trace window bracketing the first visible
   review frame and its memory dump, there were 19 CamCore
   `0xF3002000` channel-4 starts and 19 RC `0xF3881000`
   channel-0 starts. Both used IIB address `0x60000000`
   and transfer size `0xD80`. RC channel 3 also started 19
   writes, alternating between bus addresses `0x0CE00000`
   and `0x0D19C000`. No `0xF30B1000` job started in this
   window. Its earlier IIB output used size `0x500`.
   The matched CamCore and RC starts provide a candidate
   frame path to trace. The common IIB address alone cannot
   identify which internal endpoint holds the pixels.

   The userspace review path has a separate captured-image contract.
   `libObj.so+0x16AB00` receives the AutoReview Deliver message
   (`0x1002`) and checks the review layout at `+0x102E6C`.
   Layout values 1 and 2 forward the message as category `0x3900`,
   ID `0x601D`. The review execute handler at `+0xFFD78` reads the
   capture ID, image number and YC dimensions. Its YC memory
   handler at `+0xFFF30` retrieves the memory type and handle,
   then opens DMM channel `0x35`. These are observation points
   for a review-on capture to check if the captured-image handle
   reaches the layout stage. The existing FE and RC starts also
   occur in regular live view and cannot establish that delivery.

   The pinned follow-up armed all six delivery probes and verified
   group 51 at raw 0. It recorded two JPEGs with review Off and
   two further JPEGs with review enabled. The visible review
   selected `0x8CE00000`; all 1,245,184 sampled YUV bytes
   were zero. The effect receiver and layout predicate each
   ran once. The layout command, its parameter and begin
   handlers, and the YC DMM open were absent in the measured
   window. The runner exit was inconclusive because the probe
   setup overwrote its review-Off exit-status variable. The
   screenshot, file counts and entry probes were captured.
   The corrected follow-up reads the layout lookup status at
   `+0x102EBE` and the predicate return at `+0x102F0E` to
   distinguish a missing layout parameter from a valid layout
   that selects a different delivery path.

   The corrected run completed both capture conditions and
   reproduced the black review. The lookup for layout parameter
   `0x1009` returned success, and the layout predicate returned
   zero. The firmware has a valid layout outside the two values
   accepted by the Effect layout command. The renderer has its
   own Auto Review branches: `+0x2119B0` selects the layout,
   including layout 0 (Single), and `+0x21864C` reads the
   captured YC memory handle, type and dimensions. The next
   stock trace follows those renderer entry points.

   The renderer trace armed all ten probes and reached both
   the captured-YC handler and the open-mode handler once
   during a successful review-on capture. The Effect
   predicate still returned zero. The renderer reads the
   YC handle at `+0x218BD0`, stores it at context offset
   `0x63C`, and reads the memory type with input ID
   `0x100C`. `GetYcDataParam` at `+0x219848` validates
   the pair, opens DMM channel `0x29` and requests a data
   descriptor through model selector 57.

   With Auto Review enabled, a paired stock capture run
   passed handle `0xAC31` and dimensions 1152 × 576 to
   the resolver. The DMM open, model selector 57 and
   resolver all returned zero. The selector returned a
   descriptor whose first two words were `0x00010002`
   and `0x02400480`. The open-mode handler ran after
   resolution. All four sampled 1,245,184-byte scanout
   dumps remained zero. Each trial (review off and on)
   added two JPEGs. The next probe should follow the
   descriptor from the successful resolver return to
   the first intended pixel transfer.

   The AIF log from the same run shows output channel 3
   at `0xF3881000` already targeting bus address
   `0x0D068000` before the renderer's open-mode entry.
   After entry, that channel targeted the same address.
   A later channel-0 start at `0xF30B1000` used it as an
   input with control `0x42001` and 1,024 bytes per line.
   The consumer therefore had a programmed transfer from
   one of the sampled zero buffers. These addresses alone
   do not associate those jobs with handle `0xAC31`.
   The transfer must be traced alongside the descriptor
   to identify where review pixels disappear.

   The success continuation after `libObj+0x21B4A4`
   calls `MWF::ObjMsg::GetMessageId()` and compares the
   result with `0x1002`, `0x1003` and `0x1018`.
   The `0x1002` path prepares display state and evaluates
   a guard before calling either `+0x2192DC` or
   `+0x2190A0`. The follow-up stock trace captured
   message `0x1002`, guard result 0 and one hit in
   `+0x2190A0`. Open-mode selection ran between the
   message-ID check and that guard result. The
   `+0x2192DC` alternative did not run for that message.
   The run added two JPEGs with review off and three
   with review on. All four sampled video buffers were
   still zero. The active video read at the review dump
   was `0x8CF34000`, with 1,024 bytes per line and
   516 lines. The separate OSD read was `0x8F7EE000`.

   The direct helper `+0x2190A0` reads Backup byte
   `0x29005F`, sets renderer byte `+0x8E` to 2 and uses
   the Backup byte to set the resize/rotate flag at
   `+0x8C`. The descriptor copy at `+0x219270` belongs to
   the separate `+0x21914C` message parser. After the
   measured direct helper, the shared continuation copies
   28 bytes at `+0x21A912`, configures the sequence and
   selects renderer subobject `+0x2D8` or `+0x3BC` at
   `+0x21B8DA`. It invokes vtable slot `+0x60` at
   `+0x21B8E4`. These sites can distinguish a missing
   descriptor from a failed transfer downstream.

   A pinned stock repeat set Auto Review to 10 seconds through
   the menu and saved two new JPEG/ARW pairs. The review
   reached the direct helper and passed a descriptor beginning
   `00010002 02400480 02400400` to `+0x21A912`. The
   selected action pointer was renderer base `+0x3BC`.
   The virtual submit returned zero. Neither the resize helper
   nor the separate descriptor parser ran in this capture.
   Two sampled review frames showed the playback information
   overlay with a completely black central image region.
   The second of those frames used VPH input address
   `0x8CF34000`. The gap is downstream of renderer
   submission, where the chosen action should supply captured
   pixels to scanout.

   The state subobject at renderer `+0x3BC` uses the
   `State_YuvLayout<SequencePinDeliverProc>` vtable at
   `libObj+0xE332A8`. Its entry method at `+0x1B9DF8`
   invokes command 63, configures VDF channel `0x29`,
   and invokes command 26 with the layout descriptor.
   The next trace samples both layout call returns and
   the downstream read-start and update-YUV completion
   states on the same shutter input.

   The layout repeat saved two more JPEG/ARW pairs. Command
   63 returned 5, which the state treats as its fallback.
   Both VDF layout calls and command 26 returned zero.
   The state accepted a layout event and entered
   `State_ReadStartAndUpdateYuv`, then
   `State_WaitReadStartComp::OnEntry` at `+0x1B74E4`.
   The `State_WaitUpdateYuvComp::OnEntry` probe at
   `+0x1B77C0` had no hits. Three frames with the review
   overlay had a fully black central region. The next trace
   records the read-start command's return and the pending
   state's exit, which is distinct from entry into the wait.

   The second capture in that VM added another two JPEG/ARW
   pairs. Read-start commands 28 and 24 both returned zero.
   The wait state's entry command 25 also returned zero,
   and `State_WaitReadStartComp::OnExit` ran at
   `+0x1B7378`. The separate update-YUV wait exit at
   `+0x1B7650` had no hits.

   A fresh pinned stock run repeated the capture with Auto Review
   set to 10 seconds and added two more JPEG/ARW pairs. The
   renderer dispatched events `0x801B`, `0x8016`, and `0x801F`
   in that order. The read-start wait exit called command 29 at
   `libObj+0x1B7482` and returned zero at `+0x1B7484`. The
   transition table routes `0x801F` from the read-start wait to
   the state at renderer offset `+1164` with vtable
   `libObj+0xE33390`, or to cleanup if its guard fails.
   The separate update-YUV wait is a branch from the preceding
   state. The review overlay appeared in the screenshot sequence,
   with the photo area still black. Logs and frames are under
   `packages/emulator/state/recovery/auto-review-update/`.

   During review, the `0xF3881000` RC group started channel 3
   with control `0x10003` and a `0x400` line size for both
   `0x0CF34000` and `0x0CE00000`. These addresses correspond
   to the two ch51 scanout buffers seen at `0x8CF34000` and
   `0x8CE00000`. Channel 0 of the RC group used source
   `0x60000000`. The pinned AIF model is completion-only for
   RC pixel data with its default configuration. Its opt-in
   `lv-source` injector can populate channel 3 before completion,
   allowing the display path to be tested with a known pattern
   while keeping the stock renderer sequence.

   The pinned repeat with `-global cxd90014-aif.lv-source=bars`
   kept the same seeded card, 10-second setting, and shutter
   sequence. It added two JPEG/ARW pairs and reproduced the
   three renderer events and successful command 29. In review
   frame 7, samples at y=180 and x=40,120,…,600 gave RGB
   grays 191, 170, 134, 112, 79, 57, 22, and 16, matching
   the injector's levels. All eight corresponding samples
   were RGB zero with the default configuration. The test
   demonstrates that RC-supplied pixels reach the review
   display. Transfer of the captured photo into that path
   remains open. Artifacts are in
   `packages/emulator/state/recovery/auto-review-bars/`.

   A cold run on the integrated `ab6a319` binary with its
   default RC source also added two JPEG/ARW pairs with
   the 10-second setting. It repeated events `0x801B`,
   `0x8016`, and `0x801F`, and command 29 returned zero.
   The RC output channel started both review buffer writes
   with control `0x10003`. The overlay appeared, and eight
   image-area samples across each of the 15 frames all
   remained zero. The dual-resize and RC photo descriptor
   fixes in this binary are insufficient to populate the
   Auto Review image. Artifacts are in
   `packages/emulator/state/recovery/auto-review-integrated/`.

   The pinned `3327497` repeat wrote two more JPEG/ARW pairs.
   The 10-second review traversed the same renderer sequence.
   All 32 image-area samples remained black in all 15 frames.
   Two one-shot RC jobs (output control `0x10003`, IIB input
   transfer `0xAA8`) preceded the first SA JPEG encode. The
   preview and thumbnail were encoded later, so these RC
   jobs use the pre-file still path. Artifacts:
   `packages/emulator/state/recovery/auto-review-pinned-portrait/`.

   The isolated candidate now produces the synthetic still
   scene on those one-shot RC transfers. The JPEG encoder and
   RC scaler share the scene's luma function. The default
   16:9 review writes 1024 × 576 luma into both firmware-selected
   buffers. Six review frames matched all 32 samples from
   the saved 1920 × 1080 MPF preview with zero RGB difference.
   The two new JPEG image scans were byte-identical to the
   baseline scans and the original JPEG/ARW pairs were
   unchanged. This validation uses the emulator's synthetic
   still scene. Artifacts:
   `packages/emulator/state/recovery/auto-review-capture-frame/`.

   A native-menu 3:2 trial committed Backup `0x01070012=01`.
   The same RC command used 684 output rows, and the saved
   MPF preview measured 1616 × 1080. This distinguishes it
   from the 576-row 16:9 review. The revised candidate uses
   these two frame geometries to sample the corresponding
   preview. It also tracks the review destination buffers
   until the normal live-view transfer overwrites them. In
   the revised 16:9 run, the six review frames still matched
   the saved preview exactly at the 32 samples, and the
   subsequent eight shooting samples had returned to the
   baseline live-view luma. QTest checked both review layouts,
   padding preservation, live-view reuse, unknown geometry,
   and the explicit test-pattern override. Artifacts:
   `packages/emulator/state/recovery/auto-review-aspect32/`,
   `packages/emulator/state/recovery/auto-review-frame-revised/`,
   and `packages/emulator/state/recovery/auto-review-frame-qtest/`.

   After a lever-off and cold boot, the revised 3:2 run read
   Backup `0x01070012=01` and the 10-second review setting
   `0x01070007=03`. Both one-shot RC writes used
   1024 × 684 luma. Seven review frames matched all 32
   pixels from the saved 1616 × 1080 preview exactly.
   Eight subsequent shooting samples matched the default
   live-view luma. The two JPEG image scans matched the
   earlier 3:2 capture scans and the original pairs remained
   unchanged. The implementation is local commit `66ac86f`
   on `eng-auto-review-frame`. The clean binary is
   `build-linux-acc/qemu-system-arm.66ac86f`
   (MD5 `7c9958092f719bb83948e5af467094c1`). Artifacts:
   `packages/emulator/state/recovery/auto-review-frame-revised-32-verified/`.

   The rebased AIF and SA overlay uses the same synthetic
   luma in the measured one-shot RC jobs. Two 1024 × 576
   destinations received the preview and both returned to
   516-row live view after review. Six stock LCD frames
   matched all 32 sampled locations against the saved
   1920 × 1080 MPF preview with zero RGB difference. Both
   JPEG/ARW pairs decoded, native lever suspension passed,
   and the four original stills and FAT32 copies matched.
   The final QTest also checks 684-row 3:2 review, padding,
   buffer reuse, unknown geometry and the explicit scene
   source. See `auto-review-rebase-current/` in recovery.

   With the same AIF/SA code and buffer reset enabled,
   the guarded CFW handed off to stock on a physical
   shutter press. Six review LCD frames also matched
   the embedded MPF preview at all 32 locations.
   The first three review samples still contained CFW
   overlay pixels. After review the scanout returned to
   516 rows and CFW regained its shooting view. Three
   JPEG/ARW pairs decoded. Native lever suspension and
   monitor quit preserved the NAND hash taken at guard-up,
   the four original stills and both FAT32 copies.
   The clean SD overlay retained the 10-second setting.

   <a id="auto-review-explicit-still-scene"></a>

   With an explicit PGM source and `jpeg-scene=on`, the stock
   `574d554` control saved two populated MPF previews and later
   displayed their scene in PLAY. Its Auto Review output remained
   byte-identical to the default checker's 589,824 active luma
   bytes. At 32 sample positions, Auto Review differed from either
   MPF by a mean absolute luma error of 53.375 and a maximum of
   160. Default-source Auto Review and scene-on PLAY each matched
   their saved MPF at the same positions with a maximum error of 0.
   See `goal-s39-shared-scene-review/{off,on}/` in recovery.

   The revised model passes SA0's validated direct JPEG scene to
   the RC device through its existing `sweep-aif` link at realize.
   It shares the encoder's source-coordinate mapping and supplies
   luma or packed YC according to the native RC codec registers.
   The direct-scene branch remains separate from `jpeg-pipeline`
   and explicit `lv-source` overrides the Auto Review injector.
   The original checker remains the default when no scene is
   configured. The existing RC descriptor checks are retained.

   Two stock P/electronic-kit cold boots on private QEMU revision
   `5bfd1c1` used native 10-second Auto Review and 16:9 RAW+JPEG
   with the PGM and an independent RGB PPM source. Each physical
   full press produced two 1024 × 576 RC writes before SA0 made
   the two saved MPFs. The packed-color run enabled `yc-codec`
   and read back bypass 0 and 1024 bytes on the live RC plane.
   At 32 positions, the first LCD review frame matched the input
   grayscale values exactly and the color channels within 1.
   All eight 576-row frames per run matched a decoded 1920 × 1080
   MPF preview at the same positions, with maximum RGB error 0
   for grayscale and 2 for packed color. Both runs saved two
   strictly decoded 5456 × 3064 JPEGs and two 5504 × 3656 ARWs,
   preserved all four seed files and both FAT32 copies, and
   completed native factor-7 suspension.

   Both displays returned to 516-row shooting scanout. Some
   grayscale and all sampled packed-color image areas still held
   review pixels in this interval. The old scene-on control also
   intermittently retained checker pixels after the 516-row
   transition. The new review mapping leaves that pre-existing
   buffer lifecycle gap open. The traced live RC input used
   control `0x52803`, while the current review clear path expects
   `0x2803`. See `goal-s39-review-scene/{gray,color}/` in recovery.

   <a id="auto-review-rc-completion-and-vph-ownership"></a>

   A passive stock replay logged RC completion and the VPH ch51
   start and pixel read on the same virtual clock. The 516-row
   RC producer used busy mask 9, input `0x52803` at the IIB
   address `0x60000000`, and input width `0xD80`. Output control
   `3` used 1024 bytes, skip 128 and no outer loops. One bank's
   first same-bank RC completion preceded its committed 516-row
   VPH start by 9.794 seconds. The panel still read 576-row review
   on another bank in that interval. On a second bank the committed
   516-row VPH start preceded its first matching RC completion by
   15.916 ms. Both subsequent 516-row reads saw the old review
   sample words. The first bank also showed a transient 516-row
   value during setup, 0.520 ms before the first 576-row start.

   The ordinary 516-row YC pin carries a 24-bit frame number. VDF
   `4367ECD8..4367ED00` checks it against the SYSV frame count
   before committing the live frame. The review renderer has a
   separate captured-YC handle. Shared DRAM addresses therefore
   do not establish frame identity. The generic AIF driver writes
   geometry at `43896410`, `43896420`, `438964FE` and `43896502`
   before asserting the start bit at `438965A0`. The observed
   completion orders leave the 516-row buffer handback open.

   The same replay observed a distinct unhandled 576-row one-shot
   review job. Its source used input `0x52803`, width `0xAA8`,
   1242 input lines and zero input skip. Output `0x10003` selected
   1024 bytes with skip 128 for 576 lines. Native RC completion
   had mask 9 and zero outer offsets and counts. Two earlier
   `0x2803` review jobs delivered the packed PPM scene. The new
   bank stayed zero across the `0x52803` completion and the LCD
   read that followed. Its 32 sampled pixels differed from the
   saved MPF by up to 197. All three JPEG/ARW pairs decoded,
   all eight seed files and both FAT32 copies matched, and the
   camera natively suspended through factor 7. The observer build
   had SHA-256
   `4a66b5823f719d882d883f90fffb4cae250a613c5d049b18a507ffd7b0c6bc76`.
   See `goal-s39-review-timeline/color/` in recovery.

   QEMU `dd49ebb` accepts the recorded `0x52803` one-shot only
   for the verified 576-row layout. A QTest A/B replay on the
   old and new executables used the native descriptor and the
   packed-color PPM fixture. The old executable preserved the
   alternate bank's sentinel. The new executable wrote all
   589,824 active bytes equal to the ordinary `0x2803` review
   output and preserved 73,728 padding bytes. Both executables
   preserved the sentinels for the tested alternate 516-, 575-
   and 684-row layouts and for malformed input height, pitch
   and outer offsets. See `goal-s39-review-oneshot/qtest/`.

   The clean `dd49ebb` executable also passed native stock P
   regressions using two physical shutter presses. It wrote five
   valid JPEG/ARW pairs in total. All ten sampled 576-row LCD
   frames from the second press matched a saved MPF at 32 points
   with a maximum RGB error of 2. All those native requests
   used the ordinary `0x2803` input. The 516-row return path,
   both FAT32 copies, the eight original files and native
   factor-7 suspend were observed in the same run. See
   `goal-s39-oneshot-verify/color/` in recovery.

   A second observation build based on `dd49ebb` repeated the
   stock shoot with the same packed scene and two physical holds.
   All four one-shots used `0x2803`, including one to the earlier
   black bank. Four JPEG/ARW pairs decoded and six sampled review
   frames from the second hold matched the MPF within 2 at 32
   points. This run likewise preserved eight seed files and the
   FAT copies, and reached native factor-7 suspension. The fixed
   `0x52803` path was exercised by QTest. See
   `goal-s39-oneshot-observer/color/` in recovery.

   <a id="auto-review-516-row-panel-handback"></a>

   QEMU `91e8642` tracks the handback of a synthetic 576-row
   review bank after the panel has started that review descriptor.
   The exact slot-five 516-row RC completion records a same-bank
   live write. The next enabled ch51 start with coherent same-bank
   516-row geometry clears the active bytes. A staged address or
   height alone cannot retire the review surface. If the panel
   starts 516 rows before the RC completion, a subsequent genuine
   start supplies the second event. New review production, renewed
   review scanout, and panel layer disable cancel pending readiness.
   The clear preserves row padding and the old review tail, and
   leaves intersecting booked surfaces alone. The existing
   `0x2803` path retains its behavior.

   Paired QTest runs on the old and new executables exercised the
   two observed orders, the legacy path, invalid and staged
   descriptors, a never-displayed bank, generation invalidation,
   and overlapping banks. The old slot-five path retained visible
   review color. The revised path cleared exactly 528,384 active
   bytes and rendered neutral black through the actual QEMU VPH
   console. All row padding and 60 review-tail rows matched the
   old bytes. Both sets closed through QMP with unchanged test NAND.
   See `goal-s39-return-qtest/` in recovery.

   A stock P/electronic-kit capture used the same packed PPM and
   native 10-second review. All eleven captured 576-row frames
   matched the saved MPF at 32 points with maximum RGB error 2.
   The reviewed `0x8CE00000` bank received a slot-five 516-row
   completion and one clear. The last eighteen 516-row samples
   matched the black pre-capture image at the same points. The
   first 516-row register sample was paired with a colored
   screenshot. The monitor commands read geometry after requesting
   each screenshot, so that transition sample does not establish
   the image at the first coherent 516-row start. Both JPEG/ARW
   pairs decoded, all eight seed files and both FAT32 copies
   matched, and the NAND hash survived native factor-7 suspension
   and QEMU quit. See `goal-s39-review-return/color/` in recovery.

   The broader `66ac86f` three-wake regression passed boot,
   menu input, all HOT resumes, timer restoration, MTP, and
   SD removal/reinsertion. Its shutter attempt after those
   steps produced no new JPEG in the 301-second observation.
   The live shell still listed the two seed pairs, the camera
   stayed in shooting with a black live-view area beneath the
   exposure OSD. The target and actual sequencer arrays matched
   at the sample. The Backup read returned
   Auto Review byte `00` and MF byte `01` in that session.
   The sampled selector remained at startup request `0x3003`,
   state `0x02`, with no pending request. The sequence was
   inactive at its last index (`0x2A` of `0x2B` entries).
   The sample leaves open whether shutter input reached the
   capture path earlier in the run.
   The earlier pyramid capture stall retained request `0x3015`,
   state `0x3B`. The first PLAY after the timeout was ignored.
   The second opened playback of the seed card, and the final
   shell probe passed. The run ended with one failed check in
   694 seconds. Artifacts:
   `packages/emulator/state/recovery/auto-review-release-regression/`.

   The same pinned `66ac86f` binary and two-pair fixture
   passed the cold `a5k_regress.sh -n 0 -c -k` run in 210
   seconds. MTP, SD removal and reinsertion, capture, playback,
   and the final shell passed. The first JPEG appeared after
   5 seconds. Both new JPEGs decoded offline, both ARWs were
   present, and the two original pairs were byte-identical.
   This establishes capture after cold boot with that card.
   The post-wake failure remains open. Artifacts:
   `packages/emulator/state/recovery/auto-review-cold-release/`.

   A traced three-wake repeat with the same binary and
   fixture passed in 368 seconds with zero failed checks,
   including playback and the final shell. It captured two
   new JPEG/ARW pairs. After the SD
   reinsert checkpoint the selector reported request `0x3006`,
   state `0x01`. The trace then recorded `0x3003`, followed
   by shutter IRQs and requests `0x3012` and `0x3015`.
   Task 96 entered capture through `0x437C43A8` and
   `0x436F94A0`. Its worker at `0x43853B80` ran, the model
   received two S2REQ pulses, and SA0 encoded two 5456×3064
   JPEGs. Both extracted JPEGs decoded and the seed files'
   hashes matched. This trace establishes the working route
   after wake. The earlier failed run lacks equivalent probes.

   A further three-wake run used the same binary and seed
   card without a TCG plugin or runtime tracing. It passed
   all checks in 373 seconds. The first JPEG appeared after
   5 seconds of polling. The offline audit found new pairs
   `_DSC6488` and `_DSC6489`, decoded the primary JPEG
   frame of each at 5456 × 3064, and verified all four
   seed-file hashes. Stock playback selected buffer
   `0x9D400000` with a lit center line, and the final
   shell probe passed. This demonstrates a working
   untraced post-wake capture. The earlier intermittent
   failure remains unexplained. Artifacts are in
   `packages/emulator/state/recovery/auto-review-untraced-repeat/`.

   The [current-overlay physical lever replay](RE_EMULATOR_FIDELITY.md#repeated-stock-stills-after-a-factor-7-watchdog-recovery)
   observed a watchdog reset during the first factor-7 shutdown.
   After the replacement guest had suspended, three further
   HOT resumes each saved new matching still pairs. The first
   failure occurred before suspend and no post-HOT shutter
   verdict is inferred for the original boot.

   The regression runner now snapshots the card inventory
   before shutter and requires each new JPEG and ARW to
   have the same directory and stem. New pairs must
   retain their names and sizes over 20 seconds. A host
   replay with equal JPEG and ARW counts but one renamed
   ARW reported one pair and two unpaired files and
   failed the settling check. The inventory accepts DCF
   folder names in both Standard and Date Form. A host
   replay renamed the fixture folder to `10161216` and
   found both new pairs with zero unpaired entries.
   A cold run on `66ac86f`
   with the two-pair seed card reported two new pairs
   and passed playback and the final shell probe.
   It finished in 210 seconds with zero failed checks.
   Artifacts are in
   `packages/emulator/state/recovery/regress-pair-check/`.

   The new pair gate also passed on the pinned acceptance
   binary `a1c673d` after three HOT wakes, MTP and SD
   reinsertion. The Standard Form card had two new pairs
   and its four seed hashes matched. Both primary JPEGs
   decoded at 5456 × 3064. Stock playback and the final
   shell probe passed, with zero failed checks in 368 s.
   See `packages/emulator/state/recovery/pinned-pair-hot-regression/`.
   Artifacts: `packages/emulator/state/recovery/auto-review-wake-shutter-trace/`.

3. **Orientation.** Solved (inner `eng` 8756347). The sensor is ADC unit 0 ch 6/7, read by `43989958`. Each
   channel sets a state bit with hysteresis around the band 465..528; the bits index {0,1,3,2} → quadrant
   (0x43E75216) → Exif {1,6,3,8} (0x43C0345F) [V: run]. The ADC returned 1023 on every channel (both bits set →
   quadrant 2 → 3). Ch 6/7 now idle at 384, below the band = quadrant 0 = Exif 1 [H: the real level for a level
   camera is not known]. New stills carry orientation 1, and playback shows them unrotated (no resize/rotate job;
   the picture shown is the decode, dark left / bright right).
4. **File length.** The JPG is 524288 B; the content ends at 514278 B, followed by zeros. This matches the camera
   family: 29 of 29 real ILCE-6000 JPGs have a length that is a multiple of 32 KiB, with zeros after EOI.
5. **Strip semantics.** The real per-row tables (+0x54) and the sort's merge rule are not modelled. The model writes
   the whole scan in the sort.
6. **SA0 boot hang.** One of about 70 boots in this work hung in the stage-1 loader (`RE_ENGINE_START.md` §4).

---------------------------------------------------------------------------------------------------------------------

## 7. Playback display: the resize/rotate unit 0xF30B0000 (2026-12-14, inner `eng` ec36bf0..528f542)

Before: PLAY showed the info overlay on a black layer. After: the picture is shown, rotated as its Exif orientation
asks (3 = 180°).

### 7.1 The path [V: run]

1. SA0 decode 0x11: the 1920×1080 MPF preview → 0x9D400000 (packed Cb Y Cr Y, 3840 B per line).
2. SA0 fill 0x13: the display buffer 0x9D800000 (or 0x9DC00000, the second buffer) → black.
3. The resize/rotate unit 0xF30B0000 copies the decode into the display buffer. Its AIF group is 0xF30B1000 (GIC 47):
   - ch0 reads 964 pixels per line (0x788 B, skip 0x778);
   - ch1 writes 960 pixels per line with ctrl bit 3 = the address decrements; it starts at the buffer's last pixel
     and the skip is negative (0xFFFFF880), which gives the 180° rotation.
4. VPH ch51 (panel YUV) reads the display buffer, 0xF00 B per line, 1080 lines. VPH +0x420 = input height << 16 |
   width (playback 0x04380780; live view 0x02040400). +0x144 bits 31:24 = 2 in playback, 1 in live view.

The unit's object (av-cam): `{0x00100119, 0xF30B0000, 0xF30B2000, 0xF30B0044, 0xF30B2050, 0xF30B1000, 0xF30B4000,
0xF30B5000, 0xF30B7000, 0xF30B8000, 0xF30B9000, 0xF30BD000, ...}`. The AIF group is at +0x14, the input channel
index at +0x3C, the output channel index at +0x40, and the mdma channel at +0x4C (12 = unit 1 ch 4).

### 7.2 Registers used by the model

| Register | Meaning | Tag |
|---|---|---|
| unit +0x2018 / +0x201C | horizontal / vertical input step per output pixel, 1/4096 px (0x1000) | [H] |
| unit +0x2020 / +0x2024 | horizontal / vertical input start, same units (strip 1: 0x4000 = skip the 4 overlap pixels) | [H] |
| unit +0x2028 / +0x202C | input / output width << 16 \| height | [V] |
| unit +0x200C / +0x2010 | 0x01000100 in every job seen; not used | — |
| ch +0x00 bit 3 | the address decrements | [V] |
| ch +0x20 / +0x24 / +0x28 / +0x2C | bus address / bytes per line / signed skip / lines − 1 | [V] |

The step and start meanings fit every job seen. Both strips give the rotated image with no seam. The index
thumbnails use 160×94 → 134×96 with a non-unit step.

### 7.3 Two strips: the strip loader (+0x9000)

av-cam keeps one 30-word block per strip (0x78 B; strip n at +0x1A80 + n·0x78 of its job memory). It programs
strip 0 through the registers. The later blocks go on an **mdma linked list** (unit 1 ch 4; items `{src, dst, next,
cfg}`, `43917798` loads item 0 and puts "next" in ch +0x08): one word to unit +0x044, then the 30 words to unit
+0x9000.

The completion handler `438D3420` (vtable at 0x43E8E388) is called through `43AB9F50`. In job mode 1 (+0x114 = 1,
seen here) it returns "finished" on the **first** channel 1 interrupt. Mode 2 counts strips itself (+0x104 strip
index, +0x108 strip count = 2 here). So the unit must run the queued strip before it interrupts.

Block layout (dump compared with strip 0's register writes) [V]:

| Words | Content |
|---|---|
| w0..4 | ch0 ctrl, bus address, bytes per line, skip, lines − 1 |
| w5..9 | ch1 the same |
| w10..12 | unit +0x2004 (0x20C80000 / 0x20C00000), +0x200C, +0x2010 |
| w13..18 | unit +0x2018 .. +0x202C |
| w24..28 | 0xF30BD024..D034 (1, 0x3C4, 0x438, 0, 0) |

Strip 1's ctrl words carry bit 0 (start): ch0 0x2003, ch1 0x000B. Strip 0's ch1 ctrl has bit 13 set (0x2009) and
strip 1's does not. Whether bit 13 holds the interrupt is not known.

Model [H] (`hw/dma/cxd90014_aif.c` `aif_ld_next`, `hw/dma/cxd90014_mdma.c`):
- mdma walks the list at start (no flow control).
- The unit holds one block in the window. When a strip ends with a whole block waiting, it applies w0..9 and
  w13..18 and starts the channels whose ctrl has bit 0. The finished strip sets no status and raises no interrupt.

### 7.4 Results (binary `a0fc601d…`, capture card with three 16:9 JPG+ARW)

| Check | Result |
|---|---|
| PLAY | two strips. The display buffer equals the decode rotated by 180° in all 691200 luma samples compared. The screen shows the whole picture with the info overlay. |
| left / left / right | 2/3, 1/3, 2/3, each with a new decode and two strips. |
| W (index) | the index screen with the frame cursor; right moves the cursor; OK returns to the single image. |
| T (zoom) | zoomed view with the navigator. Up scrolls. |
| DELETE | the "Delete / Cancel" dialog. MENU closes it. |
| half press | back to shooting. |

YC is decoded in VPH (`cxd90014_vph.c`): a YUV layer with 2 B per +0x420 pixel is shown as packed 4:2:2 with
full-range BT.601 [H: range and matrix]. Live view (1 B per pixel) is unchanged.

### 7.5 Open

- **Index thumbnails, earlier build.** For each image: decode 0x11 160×120 (the Exif thumbnail) → 0x92000000, fill 136×120 at
  0x8CA00000 + n·0x110, and a unit job 160×94 → 134×96 into that canvas. The canvas holds the thumbnails. The
  screen's YUV layer still reads 0x9D800000 and the OSD 0x9FD91000. The step that puts the canvas on the screen
  (GPU texture or OSD blit) is not found, so the tiles are black.
  The later pinned build stopped earlier in this path. See the pinned index observation below.
- The unit's other registers (+0x2004, +0x200C/+0x2010, 0xF30BD0xx) and the filter are not decoded. The model is
  nearest-neighbour.

### 7.6 Capture → file → playback, measured (binary `a0fc601d…`, `A5K_DET=1`, `A5K_LENS=ekit`)

| Run | Result |
|---|---|
| `a5k_regress.sh -c -s <cc card> -n 10` | APO 10/10 HOT, USB, card in/out, capture pass. Playback failed. This was first put down to PLAY during the burst write. Causes (found 2026-12-15): the 10 s power-save time from check 4 powered the camera down around the PLAY press (`RE_EMULATOR_FIDELITY.md` §11), and the face-detection DMM leak stalled the capture after several sessions (§19). |
| `a5k_regress.sh -c -s <cc card>` (with the "settled" wait) | **0 failed checks**. `_DSC6489.JPG` came 5 s after the press. The card settled at 5 JPG / 5 ARW. PLAY: ch51 reads 0x9D800000, middle line 100 % lit. |
| `a5k_regress.sh -c -s <blank mksd card>` | **0 failed checks**. The DB dialog was confirmed, `_DSC6486.JPG` came 5 s after the press, the card settled at 2 / 2, and PLAY showed the picture. |
| Capture loop: card at boot, M mode, 10 presses of 800 ms | 10/10 presses wrote files within 3–6 s; 3 → 27 JPG + 27 ARW. Every JPG is 524288 B and starts with FFD8. The shell is alive. |

Findings from these runs:
- **Drive mode.** The clean NAND's drive mode is "Speed Priority Continuous". An 800 ms press writes 2–3 RAW+JPEG
  pairs. The LEFT key opened the drive-mode menu, which shows this.
- **PLAY while writing.** PLAY is not taken while the camera is still writing. Pressed 15 s after a single press
  (the burst done), it enters playback.
- **Exposure in the auto modes.** The NAND's default mode (SCN/auto) and P settle on 30″ F1.0. A press there gives
  no file in 240 s. The cause is that AE metering (OPD statistics) is not modelled. The check therefore uses M.
- **Short presses.** A 300 ms full press writes nothing: the press ends before the release.

After the orientation fix (`eng` 8756347, binary `58248166…`):

| Run | Result |
|---|---|
| `orcap` (cc card, M mode, 1 press) | The tilt quadrant byte (0x43E75216) is 0. Two new JPGs have Exif orientation 1 (the three older ones on the card have 3). PLAY shows the picture unrotated; no resize/rotate job ran. |
| `a5k_regress.sh -c -s <blank card>` | Capture (5 s), card settled 2 / 2, playback pass (ch51 reads 0x9D400000 = the decode buffer itself, 100 % lit). `jiffies/real 1.205` failed on that run (host load; 0.995–1.000 on the runs before and after). |
| `a5k_regress.sh -c -s <cc card>` (final script) | **0 failed checks**. Capture 5 s, settled 5 / 5, PLAY: ch51 0x9D400000, 100 % lit. |
| `a5k_regress.sh -n 5` (no card, lens kit) | **0 failed checks**, APO 5/5 HOT. |
| `a5k_regress.sh -c -s <cc card> -n 10` and `-n 3` (×3) | APO, USB, card in/out pass; capture passes in 2 of the 3 `-n 3` runs and in the `-n 10` run. The run where it failed had no wake guard; whether the camera was suspended then was not recorded. PLAY failed after the APO cycles: partly the 10 s power-save window (fixed in the script), and a real stall: the capture after about four live-view sessions never left selector state 0x3B (face-detection DMM leak, `RE_EMULATOR_FIDELITY.md` §19). |


### Pinned index observation (2026-12-15)

Stock Image Index reached funcMode 22 on pinned QEMU `a1c673d`.
The cursor, page control, and image count rendered, and the visible
thumbnail cells stayed black. The trace recorded 20 SA JPEG events,
673 DMP compositor jobs, zero AIF rotation events and zero MDMA
copy events across entry and the following key. The scanout address at
`F3441220` changed from `8ce00000` to `8d068000`, and `F3441320`
changed from `8f758000` to `9fd91000`. The fixed memory sample at
`8ca00000` also changed. The trace establishes successful index
entry and activity in the JPEG and composition paths. Identifying
the destination of each thumbnail and its route into the active
scanout buffers remains open.

The next pinned run dumped the decoder buffer, fixed index canvas and
both active display buffers during funcMode 22. The 160 × 120
decoder sample at `0x92000000` changed from entirely zero to 19
distinct luma byte values. The first 256 KiB of `0x8CA00000` contained
only zero and the byte pairs `80 00`, consistent with the recorded SA
fill rectangles. The sampled YUV scanout at `0x8CE00000` was zero
throughout its first MiB. The OSD buffer contained drawn elements.
The trace captured 128 AIF starts but none in the resize/rotate group
`0xF30B1000`; there were also zero rotate or MDMA copy events. For
this pinned path the missing pixels can already be seen in the index
canvas before display composition. The next question is why the
decoded thumbnail never reached the resize/rotate job observed in
the earlier build.

A pinned control changed only the Exif Orientation tags (1 versus 3)
in identical index fixtures. Both runs reached funcMode 22 and showed
black cells. Each traced eight 160 × 120 thumbnail decodes and eight
136 × 120 tile fills. The sampled decoder bytes matched between runs
and contained 19 distinct luma values. The first 256 KiB of the tile
canvas contained only zero and fill pairs in both runs. Neither trace
recorded a resize/rotate AIF start at `0xF30B1000`.

Orientation 3 had 399,614 nonzero bytes in the first MiB of the YUV
buffer pointed to by `0xF3441220`, while Orientation 1 had zero.
Both index runs cleared the YUV panel enable bit at `0xF3440144`
when entering the grid. The emulator compositor checks that bit before
reading the YUV layer, so the nonzero sample cannot establish a visible
thumbnail. The missing tile transfer was reproduced for both
orientations.

An isolated rebuild of `8756347` used the same Orientation 1 card
image, clean NAND, lens configuration and key sequence as the pinned
test. It reached funcMode 22 and produced the same eight thumbnail
decodes and eight fills. Unlike the pinned run, it recorded 20 starts
in the resize/rotate AIF group and 10 rotation jobs. The sampled
decoder bytes matched the pinned run, and 81,982 pairs in the first
256 KiB of the index canvas were neither zero nor fill. The grid
still showed black cells. This reproduces the downstream display
failure in the older revision. The intermediate `096f4d9` build
reproduced all 20 AIF starts and 10 rotation jobs. Both older builds
produced byte-identical 512 KiB canvas dumps and grid screenshots.
With the same fixture, tile transfer is present at `096f4d9` and
absent at `a1c673d`, the revision that adds pyramid-unit MMIO and
IRQ handling. The trace comparison establishes where the observed
behavior changes. It does not identify the runtime dependency between
pyramid activity and the index request. A pinned repeat also captures
the pyramid start and completion events. It recorded 13 starts and
12 completions during the sampled menu and index interval, with eight
JPEG thumbnail decodes and no index resize/rotate requests. The
selected canvas again contained only zero and fill. An isolated
comparison keeps the pyramid registers and completion timer mapped
while disconnecting IRQ 73 to distinguish interrupt delivery from
the other effects of the device model.

With IRQ 73 disconnected in the isolated build, the same fixture
again produced 20 resize/rotate AIF starts and 10 rotation jobs.
The 512 KiB canvas was byte-identical to the two pre-pyramid builds.
The grid still showed black cells. The pinned build's tile-transfer
loss thus depends on the connected pyramid interrupt path in this
comparison. Disconnecting it was only a diagnostic control. Another
build keeps IRQ 73 connected and varies the modeled completion delay
from 1 to 16 ms to test whether timing matters.

An instrumented `8756347` run retained the populated tile canvas.
The DMP trace logged 276 P3D texture bindings at the canvas base
`0x8CA00000`. No PPF source address started at that base. This
identifies the P3D texture path as a candidate for displaying the
tiles. The trace reports bound state, so the next run records actual
canvas texel reads and their raw values.

The texel probe recorded 64 actual reads from the populated canvas.
The packed two-byte samples were `0x0080` (16 reads) and `0xFF80`
(48 reads). The screenshot was byte-identical to the earlier black
grid. The canvas therefore reached the texture sampler in this
revision, and the sampler saw both fill bytes and nonzero image
data. This probe grouped several format codes under one label, so
it cannot determine conversion semantics. A narrower probe records
the exact format, storage flags and fragment program entry.

The firmware's texture format setup at `libObj+0x62E380` maps
format `0x8A1F` with types `0x85BA` or `0x85BB` to hardware
format 24 and 16 bits per pixel. The texture upload path at
`+0x63C810` uses the `0x8A1F` and `0x85BA` pair. The emulator's
texture sampler has no format-24 conversion. An isolated packed-YC
sampling experiment is queued conditional on observing format 24
on an actual index canvas read.

The exact-format run verified format 24 at the sampler on all eight
observed canvas draws. Each read used storage word `0x1018` and
fragment entry `0x44`. Bit 12 passes through the firmware's texture
object flag, and the current sampler treats it as linear storage.
The fixture still decoded eight thumbnails and populated the canvas.
The isolated packed-YC conversion run is now using the same fixture.

The packed-YC experiment recorded eight sampled reads through the
format-24 conversion and the expected populated canvas. Its final
grid screenshot was byte-identical to the black reference, with
zero nonblack pixels in all eight measured tile interiors. Adding
the conversion alone did not make the thumbnails visible.

The fragment probe restored the original sampler and retained the
populated canvas. Fragment entry `0x44` ran successfully in all
96 sampled fragments across eight render targets. Each sampled
fragment produced RGBA `(0, 0, 255, 0)`, and each corresponding
target pixel changed from `(0, 0, 0, 0)` to that value. The final
grid PNG was byte-identical to the black reference. The probe
establishes that the original sampler path writes zero-alpha
pixels to the intermediate targets. In the separate binding trace,
all eight intermediate targets were subsequently bound as textures
in draws targeting `0x8D9C7600`. The PPF then copied 1,228,800 bytes
from `0x8D9C7600` to the active OSD buffer at `0x9FD91000` on
four observed transfers.

Combining the packed-YC conversion and fragment tracer produced the
same RGBA `(0, 0, 255, 0)` in all 96 sampled fragments and target
writes. The saved grid PNG again matched the black reference
byte for byte. The PPF copied the same composition target into the
OSD buffer selected in this run, `0x9FC65000`, in five traced
transfers.

The composition trace sampled 256 converted texels before fragment
entry `0x44`. The converter returned 240 opaque white and 16
opaque black texels. All 96 sampled fragment writes were still
transparent blue. In the second pass, fragment entry `0x63` read
1,608 format-0 texels across the eight intermediate targets. The
sampled reads contained transparent black or transparent blue. The
second-pass shader also produced one of those two values, and every
sampled composition target pixel stayed zero after fragment
operations. The final grid PNG matched the black reference again.
The next trace targets entry `0x44` to locate the
loss of alpha before the intermediate writes.

The first four live instruction traces at entry `0x44` preserve
alpha 1 through TEX and MAX. At `0x48` an add restores 1 after
the first multiply. The multiply at `0x49` produces alpha 0, and
the interpreter then reads that same temporary for both operands
at `0x4A`. The multiply at `0x4B` also produces alpha 0. The final
add at `0x4C` takes the same post-multiply temporary twice, writing
RGBA `(0, -0.3908, 3.87126, 0)` for the white samples. A standalone
replay of the captured instructions also showed that changing
uniform 5's alpha can change output alpha in this interpreter.

A standalone diagnostic replay rerouted the intermediate writes
at `0x49` and `0x4B` to preserve the previous accumulator.
The adds at `0x4A` and `0x4C` then read one value from each
of the interpreter's X and Y files. Across four synthetic
Cr/Y/Cb inputs the modified sequence matched the independent
sum of the offset, Cr, Y and Cb terms to within `0.00002`
per component. Neutral `(0.5, 0.5, 0.5)` produced
`(0.4633, 0.4678, 0.4627, 1)` with the diagnostic routing,
and `(0, -0.1954, 1.9356, 0)` with the original interpreter.
This tests an accumulator hypothesis with synthetic texels.
The native instruction semantics and texture component mapping
still need confirmation before changing the shader interpreter.

In the live fixture, the diagnostic routing matched the recorded
shader in all eight thumbnail draws. It replaced the eight
black tiles with visible imagery, but the tiles were bright
magenta and green. The active scanout still had YUV disabled
and composited the thumbnails through the OSD buffer. The
sampler was converting format 24 from packed YC to RGB before
the shader applied its Cr/Y/Cb matrix. The next isolated trial
feeds the original packed components into that shader to test
the color error. Full color fidelity and general instruction
semantics remain open.

The follow-up kept the experimental accumulator routing and
fed the packed format-24 samples to the shader as Cr/Y/Cb.
All eight grid tiles changed from magenta and bright green to
white and dark green bands. The trace included neutral-chroma
samples at both luma 0 and 255. The first card JPEG's embedded
160×120 thumbnail decoded offline to white at both sampled
vertical quarters. The diagnostic screenshot therefore still
fails the source-image comparison. The next useful check is to
follow texel coordinates and canvas rows for the green region
through the conversion and compositing draws.

The geometry trace recorded a 2,560-byte row stride at both
ends. The resize unit wrote 118 image rows into the filled
120-row tile. The format-24 sampler treated the atlas as
1,280×1,560 pixels and sampled rows 0 through 239 for the first
tile. At row 120 the sampled Cr/Y/Cb tuple was `(0,0,0)`,
outside the prepared tile. The observed green pixels were
`(0,88,0)`. Feeding a zero tuple through the measured shader's
luma floor and color matrix predicts that result. The next
isolated run halves the sampled coordinate extent for this
exact shader and records the logical and allocated dimensions.

The diagnostic coordinate change removed the horizontal color
bands and the interior vertical lines. All 11,500 sampled
interior pixels in each of the eight tiles were white, matching
the central samples from the embedded JPEGs. The source was
mostly white and cannot test color accuracy or cropping. A
separate SD clone now holds eight baseline JPEG thumbnails with
distinct colored quadrants. Only the embedded thumbnail bytes
were replaced within their existing slots. The surrounding
JPEG bytes were checked before running the same emulator probe.

The first colored fixture displayed empty tiles. The trace
contained no SA thumbnail decode requests, so it provided no
color-renderer verdict. Offline comparison found that the
replacement thumbnails used JFIF 4:2:0 with separate table
markers, while the stock thumbnails used 4:2:2 with combined
DQT and DHT markers ahead of SOF. The revised fixture uses
the stock sampling and marker structure. All eight replacement
thumbnails decoded offline and fit in their original slots.

With the revised fixture, SA0 decoded all eight 160×120
thumbnails and the resize work addressed eight distinct offsets
in the canvas at `0x8CA00000`. The final canvas dump contained
different sample hashes in six of the eight slot interiors. Two
interiors held the same neutral fill over the sampled region.
At the output, however, all eight screen tiles reproduced the
same four color samples from tile 1. The first tile's samples
differed from the authored colors by at most 24 channel values,
while the eight-tile comparison reached a maximum error of
205 and a mean absolute error of 82.75. This rules out eight
identical source tiles as the explanation for the repeated
screen output. The next trace needs per-draw texture base and
horizontal coordinate origin for each slot, and a check of the
two fill-only regions before compositing. The AIF trace shows
an intermediate 120×62 resize followed by a 62×120 pass into
the fourth slot. Its destination is 72 bytes into the filled
slot. That geometry needs a separate portrait check. A
follow-up isolated build records the unscaled coordinate range
and all eleven texture registers for each conversion draw,
keeping the same temporary color and sample-extent probes.
The trace then showed that all eight draws bound the same texture
and sampled the same unscaled coordinate range, x≈1–267 and
y≈1–239. The guest's eight captured P3D lists only differed in
their destination address and the Z component of float uniform 1.
Multiplying that component by the 1,280-pixel atlas width gives
origins 0, 136, 272, 408, 544, 680, 816 and 952. These match the
resize destinations at 272-byte intervals for two bytes per pixel.
The next diagnostic adds that offset after halving the local
X extent. It tests whether honoring the supplied coordinate
restores per-image rendering. The intended GPU register-bank
behavior is still unverified.

The matching stock program is embedded in `libObj.so` at file
offset `0xBCDE20` (VS entry `0x38`, FS entry `0x44`).
A host replay using the existing shader tests traced the
vertex program. At instruction `0x3B` the interpreter computes
the atlas origin in register 1. At `0x3C` it writes the scaled
local UV to both X1 and Y1, overwriting that origin. At `0x3E`
it adds the scaled value to itself. This accounts for both the
missing origin and doubled extent. In the isolated replay,
making only the `0x3C` write X-only preserves Y1. Two offset
cases then matched the expected X and Y coordinates, and
the 22 original shader checks still passed. The next emulator
run uses the exact vertex-program probe without modifying the
sampler coordinates. The general shader write rule remains open.

The sampler-offset diagnostic completed the live grid run.
Tiles 1, 2, 3, 6, 7 and 8 matched their own references in the
expected quadrant order. Their maximum per-channel sample
error was 27. Tiles 4 and 5 were black at all four sample
points, which kept the all-eight comparison failing. Both
black tiles took the two-pass portrait route. Its first resize
wrote near `0x94800000`; the second read near `0x95800000`,
following a fill of that second buffer. The trace now enables
SA command and SPICA events to look for the transfer between
those steps.

The next live trace captured SA0 command `0x12` between the
resizes for both portrait tiles, with identical command buffers.
It takes a 128×80 rectangle at bus `0x14800000` and hands off
an 80×128 rectangle at `0x15800000`. Word `+0x20` is
`0x00500080`, giving destination and source pitches of 80 and
128 pixels. The first resize starts at source row 6 or 14
under that pitch. For clockwise rotation, each 62-row extent
maps to destination columns 12–73 or 4–65. The following
AIF reads start at byte offsets 24 and 8 respectively,
matching those columns. The existing SA0 model acknowledged
the command without moving pixels.

An isolated build now performs the measured clockwise transfer
for that command layout, including chroma pairing for packed
4:2:2. The screen check samples the centered 62-pixel strip
and expects rotated quadrants for these two tiles. Against
the earlier run it correctly passed the six landscape tiles
and rejected both black portrait tiles. A host test compiled
the exact transfer function with address and undefined-behavior
sanitizers. Its 4×2 packed fixture verified clockwise luma
placement, chroma averaging, unequal row pitches, and untouched
output for an odd width or an unsupported mode word. The SA
implementation is saved on the local QEMU branch
`eng-index-sa-rotate` at `2f22a33`, based on pinned
`a1c673d`. The diagnostic VM also contains the separate shader
probes. Both live SA commands then wrote 128 rows to
`0x95800000`. All eight tiles passed the screen comparison,
including the two clockwise-rotated portrait interiors.
Across four samples per tile the worst channel error was
27 and the greatest mean error for any tile was 11.25 on
the 0–255 scale.

A second interpreter candidate retains the pre-multiply Y
value for the paired-register add and keeps the ordinary
post-multiply register for other reads. The host run with
both stock program libraries passed all 26 prior checks,
two atlas coordinate checks and four RGB/alpha checks.
The expected fragment output was independently computed
from the actual matrix coefficients and offset. This
candidate has no shader address check. Its emulator run
drops the shader instruction edits and retains the
format-24 texture diagnostic and SA rotation implementation.
That build reached funcMode 22 and rendered all eight
tiles, including the two rotated interiors. All four samples
per tile again passed, with maximum channel error 27 across
the grid. The clean build removes the format-24 address
check as well. Its live result and general hardware
semantics remain open.

The clean QEMU candidate is on local branch
`eng-index-textures`, commit `441300b` above the SA rotation
commit. It unpacks format 24 in the texture sampler using the
texture descriptor and pixel-pair position. It supplies the
observed Cr/Y/Cb components to the shader. The clean version
uses no guest RAM address or shader fingerprint for that
format. The interpreter candidate takes the previous Y value
only for the paired add and passed the same 32 host checks
with the two stock program libraries. A clean build and an
eight-tile key-driven run are queued separately from the
diagnostic run.

The synthetic P3D test now waits for the draw-complete status
before reusing the command and vertex buffers. On pinned
`a1c673d` the original fifteen checks all pass with that
ordering. Its optional `--packed-yc` checks read the even
and odd luma values of a shared chroma pair in both linear
and tiled layouts. Pinned QEMU returns its magenta fallback
on all four added checks. The same checks and a three-wake
capture/playback regression run against the clean candidate.
The clean `441300b` build passed all nineteen P3D checks,
including both luma positions in both texture layouts.
The capture/playback regression is pending. The standalone shader tool now exposes the six Image Index
checks through `--index`. It covers a nonzero atlas offset,
preservation of alpha through the three matrix terms, and
the luma floor. Pinned QEMU's interpreter still passes all
26 legacy cases and fails the six Index cases. The clean
candidate passes all 32.

A host-only trial generalized the shader changes to classes of
multiply and add instructions. It passed the six new atlas
coordinate and fragment cases but regressed the existing GLES1
vertex color test. That broader rule is unfit for the shared
interpreter. The live run uses the isolated stock program replay.

The separate pyramid timing build kept IRQ 73 connected and increased
completion delay to 16 ms. It recorded 11 pyramid starts and 11
completions but no resize/rotate requests. The index canvas still
contained only zero and fill. This delay did not restore tile transfer.

The key-driven clean `441300b` run reached the stock Image Index
but displayed black thumbnails. Eight type-0x11 decodes succeeded.
The grid canvas held 19,584 zero words and 111,488 fill words.
The diagnostic run with the same fixture recorded 20 channel starts
and ten rotations in AIF group `0xf30b1000`. The clean run recorded zero
starts in that group. All 300 SA command, descriptor and decoder
trace lines matched byte for byte. From the first SA command onward,
all 20 resize channel starts matched in order, control, address, and
line size after normalizing the AIF base. The clean run used
`0xF30A1000` for all ten pairs and the diagnostic run used
`0xF30B1000`. The clean run also used `0xF30A1000` for fourteen
IIB pairs before the first SA command. Those pairs have different
control, target, and line-size values from the thumbnail jobs.

Pinned QEMU already connected IRQ 46 for `0xF30A1000` but assigned
the resize engine and strip loader only to `0xF30B1000`. Candidate
`426f8e9` connects both instances to the same model, with independent
registers and load windows at each unit's offsets. It keeps the
pyramid and IRQ 73 enabled.

The clean candidate completed all ten `0xF30A1000` resize jobs
and rendered all eight thumbnails. The 512 KiB canvas and the
grid PNG match the earlier diagnostic run byte for byte. The
grid SHA-256 is
`9000ca61e1fb681c5ca5eb1ec9331275788080b780729106ddb3529333910d4e`.
Four RGB samples per tile checked content and order, including
both clockwise portrait thumbnails. Maximum per-channel error
was 27, with maximum per-tile mean error 11.25. The candidate also
passed all 19 P3D checks. Still capture and wake regression
coverage is tracked separately.

The first three-wake regression of this binary completed all three
hot resumes, restored the five-minute timeout, and passed MTP, SD
removal and reinsertion, and the final shell check. It failed the
jiffies/real-time bound (1.270), recorded no JPEG after the shutter
for 304 seconds on the newly initialized card, and never selected
a playback buffer in three PLAY attempts. It finished with three
failed checks. A separate cold-start paired capture run uses the
same seeded card under the pinned and dual-resize binaries.
Both stored two new JPEG/ARW pairs and opened playback with
funcMode 21 and ch51 at `0x9D400000`. All four new JPEGs
decoded to identical 5456 × 3064 RGB pixels. The playback
screenshot differences were confined to the lower metadata
strip. The dual-resize run missed its pre-capture screenshot,
although the capture and playback checks passed. The cold
comparison uses a different card state from the three-wake
trial, so that capture failure remains open.

The clean combined display branch `7b4bd4d` includes the
Image Index and RC photo fixes. Its fresh ARM emulator build
passed the RC 27/28-word qtest and all 19 P3D checks with
packed YC tests enabled. The key-driven stock grid also passed all eight
reference comparisons with ten rotations on the combined binary. The
combined HDMI run reached 3840 × 2160 through the stock keys and
matched the reference to one RGB level in both sampled frames.
The settled DMA image and complete HDMI frame match the
`377e6c5` stock run byte for byte.

The pinned combined build `ab6a319` repeated the stock
Image Index test from the same seeded card. It entered
funcMode 22, completed ten `0xF30A1000` resize jobs and
passed all eight reference comparisons, including both
portrait orientations. The same binary also passed the
30-wake capture and playback regression with zero failed
checks (RE_EMULATOR_FIDELITY §19.3).

The direct HDMI repeat on `ab6a319` entered 1920 × 1080
confirmation and then reached 3840 × 2160 through the stock
keys. The early and settled 1080p source, 4K DMA output and
HDMI image all matched the eight saturated reference samples
within one RGB level. The full settled HDMI frame and DMA
buffer were byte-identical to `7b4bd4d`.

### RC photo strip staging at the job boundary

The RC photo model previously retained its strip-loader word mask after
a completed channel-0 and channel-3 job with an incomplete descriptor.
In QEMU MMIO, a completed job that loaded words 0–26 produced no pixels.
A second completed job that loaded only word 27 then wrote the output
using the preceding job's words. The model now consumes the staging
mask at every such completion. The regression verifies that both partial
jobs leave the destination empty and that a complete 28-word job still
renders both strips and the final row. The packed YC P3D suite passed all
19 checks.

The control and fixed builds ran the stock 4K Still Image Playback action
with the emulated camera keys and HDMI connected. Both used copies of the
same card and NAND, loaded exactly 0x70 bytes into `0xF3889000`, and selected
3840 × 2160 output. The 1080p confirmation and settled 4K screenshots
matched byte for byte between the two builds. Evidence is in
`packages/emulator/state/recovery/goal-rc-photo-job-boundary/`.

## 8. Guarded CFW RAW-only and smaller JPEG captures

A guarded `qemu.vc1` session (SHA-256 `9ee015c4…`) ran the release UI
`0d1742b3…`. Physical keys selected P, Single drive and these quality and
size options through the CFW UI. The aspect setting was 16:9 for all three
releases.

| Quality and size | Files added by one release | Decoded dimensions |
|---|---|---|
| RAW | One 20,316,160-byte ARW | LibRaw unpack status 0, raster 5504×3656. Embedded previews decoded at 1920×1080 and 160×120 |
| Fine M | One 327,680-byte JPEG | FFmpeg decoded 3872×2176 with zero errors |
| Fine S | One 229,376-byte JPEG | FFmpeg decoded 2736×1536 with zero errors |

The two JPEG dimensions match the camera's measured 16:9 size list.
[Device-measured still image sizes](<../sdcom/0006. device-measured-parameter-enums.md>)

The CFW gallery went from 21 to 24 entries. Both FAT copies matched, the
original media kept the same bytes, and the base NAND SHA-256 was identical
at guard-up, lever suspend and quit.

## 9. RGB scene thumbnail capacity in Fine S

With the opt-in RGB scene source on `8928368`, stock Fine S reached
the 2736×1536 strips and encoded its 1920×1080 preview. The 160×120
thumbnail returned status `0x80` and zero scan bytes. The stock JPEG
task stopped before the main image sort and saved no file.

The stock command supplied a capacity of `0x4800` with output offset
`0x4D`, leaving 18,355 bytes for the scan. A host replay parsed the
same thumbnail header and encoded the scene to 20,311 bytes with open
capacity. The bounded replay returned zero. Limiting the scan to the
first 32 coefficients per block reduced it to 14,738 bytes with the
same stock header and color sampling.

The QEMU encoder now retries an overflowing scene-enabled thumbnail
with progressively fewer high-frequency coefficients. It reports the
size of the successful scan and keeps the original path for thumbnails
that fit. A fresh stock capture with the same fixture wrote a 14,738-byte
thumbnail, completed the native main-image sort and saved a JPEG that
FFmpeg decoded at 2736×1536. Evidence is under
`gallery-focus-integration/picture-effect/` in local emulator recovery.

Stock Effect Off and High Contrast Mono both saved on this candidate.
The guarded release also selected High Contrast Mono through S22 and
saved a Fine S JPEG on the same scene. Both High Contrast Mono JPEGs
carry MakerNote `0x200E = 13`, while the stock Off JPEG carries zero.
All three compressed scans and decoded RGB frames match. The opt-in
`jpeg-scene` source supplies RGB directly to the HLE encoder, so this
fixture leaves the rendered Picture Effect response open. The guarded
JPEG and its embedded thumbnail decoded successfully. Its original
media, FAT mirrors and guarded NAND hash matched through suspension
and quit.

The alternate `jpeg-pipeline` source also lacks a verified native
effect plane. Its APL/VFX path transports a modeled grayscale atlas,
and `ccnr_still_collect()` exports luma before SPICA. SPICA models job
completion and interrupts. Its image output is unmodeled. Native
strip encode uses `+0x34 = 0x65000000` for the SPICA stream, so that
value cannot be read as a DDR frame pointer. The sort HLE supplies
its own scan pixels. A rendering test must first identify a capture
plane with a measured Off versus High Contrast Mono difference
before JPEG, with a color reference in the Off capture.

### S22 upstream transport in a stock replay

A second stock session on the same `225ab747…` binary captured
Fine S, 16:9, Single drive under both Effect Off and High
Contrast Mono. Physical menu input selected Mono and its
Backup selector `0x010706F1` read `07`, versus `00` for Off.
This time tracing included the native requests before SA0.
Each shutter release generated one SPICA path-B start and 59
path-A starts at `0xF3810000`. The companion AIF group
`0xF3811000` had the same 119-start sequence after normalizing
ordinary memory addresses and retaining the `0x60000000` IIB
selector. Both included 55 repeats of ch1 with control
`0x20803` and size `0x24000`, paired with ch0 at control
`0x10803` and size `0x30000`.

All 59 path-A starts logged the same tuple for offsets
`+0x24`, `+0x100`, and `+0x38` (`0x300`, `0x3`, `0`).
The first path-B start logged `+0x24=0` in the cold Off
capture and `0x300` in the later Mono capture. The latter is
also the last value observed across Off's path-A starts.
The reverse-order replay below ties the observed value to capture
order across the two sessions. The SA0 JPEG operation types,
dimensions and scan sizes matched in both capture windows.

The lever reached native suspend before quit. The offline
FAT32 mirrors agreed and all four seeded media files matched
their source bytes. Both new JPEGs decoded strictly at
2736 × 1536. Their entire decoded RGB frames matched, and
the Sony MakerNote field `0x200E` read 0 for Off and 13 for
Mono. The original scene supplied to the encoder remained
fixed across the pair.

Trace and card audits are under `state/recovery/goal-s22-upstream-effects/`.

The patched binary (`225ab747…`) also completed the stock default-scene
regression with zero failures in 345 seconds. The run covered a HOT
wake, MTP, SD removal and reinsertion, two JPEG/ARW pairs and playback.
The log is under `goal-scene-thumbnail-stock-regression/`.

### S22 selector reaches the native per-shot settings

A fresh stock `225ab747…` guest captured High Contrast Mono first,
then Effect Off, at Fine S, 16:9, Single drive. Both selectors were
chosen with physical menu input. Read-only instruction probes traced
selection to the LIRO receiver and then to the native capture settings.

- `libObj+0x3d7528` prepares ObjCamera category `0x3100`, message
  `0x75f6`. The dispatch path maps parameter `0x2b3` to model ordinals
  `640` for Mono and `633` for Off through `libObj+0x3b6390`, then
  sends Obj command `0x9754` through `libObj+0x3f0fa4`.
- `libObj+0x878cb4` serializes a 20-byte LIRO category 5, command
  `0x409a` packet. The post-send probe at `libObj+0x9a6a18`
  recorded header bytes `05 00 9a 40` and selector byte `07` or
  `00` at payload offset `+0x08`.
- LIRO dispatch descriptor `0x43eb0410` points to the Thumb receiver
  at `0x437618c8`. It writes the selector to template
  `0x43d800b4 + 0xa4` and passes the template to `0x437c26cc`.
  The applied-state store at `0x43753818` writes the same selector
  to `0x43d7ebcc + 0x1c`. Both chains appeared in the probes.
- The shutter copy at `0x437c2866` copied `0x53c` bytes from
  `0x43d800b4` to `0x43dbdbc4` for both exposures. Post-shot guest
  reads of the template field `0x43d80158`, applied field
  `0x43d7ebe8`, and per-shot field `0x43dbdc68` yielded `07` at all
  three locations for Mono and `00` at all three for Off.

The first SPICA path-B start read `+0x24=0` for Mono, first in this
session, and `0x300` for Off, second in this session. The earlier
Off-first session gave the same sequence with the effect order reversed.
The 119 ordered SPICA AIF transfers matched after address normalization,
and both exposures used the same SA0 JPEG operation sequence. Probes at
the Original filter entry points `0x43a1373e`, `0x43a1341e`,
`0x43a137ce`, shared job `0x43a066d2`, Quick entry points
`0x43a13d7a`, `0x43a13a1a`, and VEF entry points `0x4368ae7c`,
`0x4368aea0`, `0x4368b5a0`, `0x4368b4d4`, `0x4368c51c` produced
no hits in this replay.

After native lever suspend, both FAT32 mirrors agreed and all four
seed files matched their sources. `_DSC6488.JPG` (Mono) and
`_DSC6489.JPG` (Off) were each 2,719,744 bytes. Both decoded strictly
at 2736 × 1536, with identical RGB and MakerNote `0x200E` values 13
and 0 respectively. The supplied RGB fixture still feeds the JPEG
encoder, so this replay establishes selection through capture settings.
The rendering consumer of the per-shot selector and its output plane remain
unidentified. Traces, field reads and the offline audit are under
`state/recovery/goal-s22-native-effect-route/`.

#### Per-shot selector read

One further stock Mono capture on the same `225ab747…` build
watched ARM reads of the three selector fields. The observer
recorded menu values through `07` in the template and applied
state. During a physical shutter release, CPU 2 at `0x4384b9e0`
read `07` from per-shot field `0x43dbdc68`. In the native
helper at `0x4384b984`, that load reads input offset `+0xa4`
and the next instruction copies the word to output `+0x50`.
The same helper also copies adjacent variant fields into that
record. This was the only observed read of the per-shot selector
address in the pass. The copies into that record give a consumer
boundary; the plane used to render the effect remains open.

The resulting Fine S JPEG decoded strictly at 2736 × 1536 and
contained MakerNote `0x200E = 13`. The physical lever reached
factor-7 suspend with DDR retained. The four seeded files matched
and both FAT32 copies agreed after quit. Local probe, JPEG and
settings traces are under `state/recovery/goal-emure-s22-artfilter/`.

#### Native imaging consumers of the per-shot selector

A stock `225ab747…` replay put a read-only memory observer on the
selector store at `0x4384b9e4` to discover its destination. For both
the Off and High Contrast Mono shots, the store used `0x9caafe70` in
the runtime develop context. The same 20 firmware instruction
addresses read that location with value `00` for Off and `07` for
Mono. This included the NR setup in `0x4383a060` at `0x4383a0be` and
`0x4383a176`, and the YAP routines at `0x43848ee8`, `0x43849546` and
`0x438499e2`. These develop jobs run before the separate MakerNote
read at `0x4384c11a`. The latter dispatches on selector and variant,
then writes tag `0x200E` at `0x4384c232` through `0x4376eb4c`.

The two sampled YAP effect branches select special tuning for
ordinals 1, 4, 5 and 9. Branches `0x43848f96` and `0x43849608`
handled both Off and Mono in this replay. Toy Camera Normal was a
positive control. Selector `01` reached effect-specific table loads
at `0x43848f20` and `0x438495c2`. The probe captured these records
at both tracked develop passes per shot.

| Native effect | First YAP record at `0x43849268` | Second YAP record at `0x43849b0e` |
|---|---|---|
| Off and High Contrast Mono | `2, 16, 24, 0, 2, 16, 24, 0` | `64, 6, 6` |
| Toy Camera Normal | `2, 16, 24, 0, 2, 16, 24, 0` | `4, 6, 6` |

The callees at those two sites also persist the records in MakerNote
`0x9405`. The same routines pass their records to serializers
`0x43ad1b58` and `0x43ad1ac8`, which have setters for words
`+0x15c30` through `+0x15c4c` and `+0x15c10` through `+0x15c18`
in the parameter bank respectively. The second serializer call at
`0x43849ab8` received `64, 6, 6` for Off and `4, 6, 6` for Toy
Camera Normal.

The apply helper copies its 0x44-byte state to `0x43d7ec10`, so the
copy includes the selector at `0x43d7ec2c`. A monitor read after
Toy Camera Normal confirmed `01` there. The observer found no ARM
reads of that field in the av-cam instruction range during effect
picker navigation, confirmation, live view or still capture. In both
archived Off/Mono orders, the ordered CamCore unit 1 (10 starts),
VFX (178) and still RC (120) AIF sequences agreed after normalizing
ordinary memory addresses. The live stream selectors appeared under
both effect values across the two sessions.

The lever reached factor-7 suspend with DDR retained. All five
2,719,744-byte JPEGs decoded strictly at 2736 × 1536 and had the
same RGB hash. The Picture Effect MakerNote values were `0, 13,
13, 0, 16` in capture order. Both FAT copies and all four seeded
files passed the offline audit. These results put an effect-specific
coefficient before the stock JPEG metadata path while the supplied
RGB fixture still feeds the encoder. The render-specific command
and pixel plane for High Contrast Mono remain open. Local traces
and audits are under `state/recovery/goal-s22-render-consumer/`.

#### Toy Camera Normal programs the still CamCore APC registers

A fresh stock `225ab747…` replay used physical shutter presses with
Single drive, Fine S JPEG and 16:9. The menu selected Off for the
first shot and Toy Camera Normal for the second. ARM instruction and
effective-address probes followed both still YAP passes from
`0x43849AB8` through serializer `0x43AD1AC8`. Its handle `0x9CAB06B4`
points to the unit-1 CamCore register bank at `0xF3100000`.
Live-view calls to the same serializer used handle `0x43D877D8` and
the bank at `0xF3000000`.

The three format references at `0x43849AEA`, `0x43849AF6` and
`0x43849B02` name the values for `job_apc_main_stl`. The format
references starting at `0x4384920A` name `job_apc_coring_stl`'s
vertical and horizontal coring values. The following 32-bit stores
were observed in each of the two still passes per effect.

| Firmware field | ARM store PC | Unit-1 register | Off | Toy Camera Normal |
|---|---|---|---|---|
| `apc_gain.apgain` | `0x43AD18EA` | `0xF3115C10` | `0x40` | `0x04` |
| `apc_gain.vapgain` | `0x43AD18F2` | `0xF3115C14` | `0x06` | `0x06` |
| `apc_gain.hapgain` | `0x43AD18FA` | `0xF3115C18` | `0x06` | `0x06` |
| `apc_coring.vcoring_{p0,p1,p2,aplk}` | `0x43AD1936` through `0x43AD194E` | `0xF3115C30` through `0xF3115C3C` | `2, 16, 24, 0` | `2, 16, 24, 0` |
| `apc_coring.hcoring_{p0,p1,p2,aplk}` | `0x43AD1956` through `0x43AD196E` | `0xF3115C40` through `0xF3115C4C` | `2, 16, 24, 0` | `2, 16, 24, 0` |

The unit-1 AIF group at `0xF3102000` issued ten channel starts between
the effect enrollment at `0x4384B9E4` and the first SPICA path-1
start. The first start was before the APC writes and the next nine
were after them. Their channel, control and byte counts agreed
between Off and Toy Camera Normal after excluding buffer addresses.
The passive av-cam probe saw no ARM reads of the still APC registers.

In this QEMU model the unit-1 device maps `0x400` bytes at
`0xF3100000`. The APC addresses fall in the generic `io-f0` register
file. The model stores the configuration there and the scene JPEG
encoder still takes its pixels from the supplied fixture. This leaves
the APC arithmetic, its output samples and the complete Toy Camera
transform unresolved.

After physical lever-off, the emulator reached factor-7 suspension
with DDR retained. Both 2,719,744-byte JPEGs decoded strictly at
2736 × 1536 and had the same RGB hash. MakerNote `0x200E` was 0 for
`_DSC6488.JPG` and 16 for `_DSC6489.JPG`. All four seeded files
matched byte for byte and both FAT32 copies agreed. The local
`TOYCP` store trace and offline audit are under
`state/recovery/goal-s22-toy-body/`.

## 10. Auto HDR exposure and RAW transport

The paired S20 trial in boot/0029 dispatched shutter codes `19E4`,
`1AE4` and `18E4` in CA category 3 command 1 at payload offset
`+0x02`. Between each command and its IIF frame end, both sides
recorded identical visible P2S payload prefixes and identical SGC
exposure/readout intervals of 4,997 and 194,660 µs. The P2S trace
shows the first 16 bytes of each transfer. The board stores the CA
command but drives the exposure-end notification after a fixed
`10 * SCALE_MS` from the exposure-start transition.

A stock-only follow-up on `225ab747…` booted in native shutter-priority
mode with the existing grayscale PGM RAW source and unchanged default
JPEG encoding. The physical wheel changed the displayed speed from
1/640 to 1/800, confirmed by both JPEG and ARW Exif. The command code
moved from `1955` to `19AA` (+0x55, consistent with a third stop).
The AIF DMA completed for both settings. The two 20,122,624-byte ARW
sensor strips had equal SHA-256 (`9332891f…`), with 10,614,416 nonzero
bytes each. `aif_raw_still_frame()` builds its samples from the scene
file at fixed scale and has no input from the CA shutter or sensor
exposure control. This is the first confirmed loss of exposure
variation when the optional RAW producer is enabled.

The same stock session then switched to Fine S and selected Auto
HDR 2.0 EV physically. One shutter requested CA codes `19AA`,
`1AAA` and `18AA`. Full guest DRAM reads from the three capture
destinations `0x92000000`, `0x99800000` and `0x93400000` after
capture had the same RAW hash as the manual control. The stock side
reached lever suspend and the FAT32 copies agreed. Both JPEGs
decoded at 2736 × 1536, with the original and `HDR image (fail 2)`
MakerNote roles and the same decoded raster hash as the prior pair.

The HDR trace pinpoints an additional gap before encoding. After
the first RAW DMA and before the second readout, firmware programmed
CamCore AIF group `0xF3102000` channel 0 to read physical
`0x92000000` and channel 4 to write `0x94800000`. Both channels
had control `0x3` and width `0x1580` bytes. The model raised
completion for mask `0x11`. Its AIF completion handler has no
pixel producer for this memory-to-memory CamCore job. Firmware then
programmed readback from `0x94800000`, including three CCNR strips
that the model delivered to the grayscale atlas at bus `0x17000000`.
This is distinct from the sensor AIF DMA that supplied the three
capture buffers. The intermediate addresses are reused by later
jobs, so after-capture memory establishes the captured source
payloads but cannot identify what that prepass generated on hardware.

Matching row widths identify neither the CamCore operation nor
its output sample format. A faithful producer needs the full
channel geometry (including stride and row count), the CamCore
mode and processing registers for the job, and a matching input
and output plane or independently verified transform. The nearby
multi-frame capture path also uses unfilled 128-byte tiles
([RE_SCENE_MODE_STILLS §2](RE_SCENE_MODE_STILLS.md#2-what-the-firmware-does)).
The HDR replay subsequently reached SPICA completion and two SA0
JPEG sorts. SPICA does not model processed pixels, and the default
JPEG sort regenerates a synthetic image. These boundaries explain
why the current data cannot verify successful blending. The HDR
classifier and the MakerNote result mapping are described below.
Evidence is under `gallery-focus-integration/part2c-s20-hdr-sensor/`
in emulator recovery.

### Relative exposure for the synthetic RAW source

The optional machine setting `raw-exposure-reference=0x1955` applies
shutter integration to the synthetic PGM or PPM Bayer input enabled
with `-global cxd90014-aif.raw-source=PATH`. The setting defaults to
zero, which retains the fixed scene scale. For measured non-flash CA
command-1 records, shutter code at payload offset `+2` is a
little-endian value with `0x100` per exposure stop. Values outside
the observed interval `0x1855` to `0x1ae4` retain the fixed scale.
The model binds the shutter code at exposure end, consumes it at the
matching RAW DMA start and holds it through completion. It scales the
scene signal above black level 128 and clips the packed sample at 2047.
The synthetic fixture uses the existing shutter and sensor event timings.

In stock Auto HDR 2.0 EV, both the fixed control and the opt-in replay
used native CA codes `0x1955`, `0x1a55` and `0x1855` and wrote
20,122,624 bytes per frame through IIF AIF channel 3. The opt-in
trace paired each code with its own start and completion at
`0x92000000`, `0x99800000` and `0x93400000`. An ARW2 decoder
read eight PGM bands at three retained rows of each destination on
both Bayer parities. The control returned 992 for input level 144
at all three exposures. With reference `0x1955`, the same band
returned 992, 560 and 1856, corresponding to 1, 0.5 and 2 times
the signal above black. The black band was 128 in all three frames.
The second and third control buffers matched across their full
length. The first destination was partly reused during subsequent
HDR work, so the comparison uses retained samples there.

Both native sessions reached factor-7 suspension with DDR retained.
Two 2736 × 1536 JPEGs per card decoded strictly, with four seeded
media files and matching FAT copies. Each session still produced an
uncorrected JPEG and a result tagged `HDR image (fail 2)`. All four
had the same decoded raster. The input correction reaches the RAW
acquisition boundary. The separate classifier trace below records
the statistics present when stock rejects the HDR result.

The fixed control used inner `5b4f153` (QEMU SHA-256 `af00938a…`).
The exact native opt-in build was inner `552061e` (QEMU SHA-256
`06063654…`). The published overlay includes the existing panorama
classification fix in inner `574d554` (combined binary SHA-256
`892cc0ad…`). The combined build passed its property smoke and
arithmetic tests. The native HDR trial used the default disabled CCNR
path, outside the separate panorama predicate. Local captures,
plane audits and trace logs are under `goal-s20-raw-exposure-model/`.

### CamCore prepass descriptor comparison

On the same pinned build, the stock RAW+JPEG Single-drive control
saved an ARW/JPEG pair. A cold restart of its disposable card then
ran the stock Fine S HDR 2.0 EV path. QEMU's built-in MMIO write
trace captured the CamCore unit-1 programming without modifying
the device model. Both sessions reached lever suspend, and the
final card had matching FAT32 copies. Both HDR JPEGs decoded and
the second retained the native `HDR image (fail 2)` marker. Channel values were reconstructed at the start
write, keyed to the independent AIF start and completion events.

The normal still developed three RAW windows with widths
`0x8A0`, `0x8E0` and `0x500` bytes. The programmed row skips
were `0xCE0`, `0xCA0` and `0x1080`, making all three source
pitches `0x1580` over 3,656 rows. Ch4 emitted 3,632 rows into
IIB `0x60000000` under control `0x10803` with line widths
`0x10A0`, `0x10A0` and `0x980`. The RC then delivered the
three strips to the full-resolution grayscale DDR atlas.

The HDR prepass ch0 and ch4 both started with control `0x3`,
`0x1580` bytes per line, zero skip, row count `0xE47` (3,656
rows) and zero higher offset/count pairs and alternate addresses.
The programmed payload for each channel was therefore 20,122,624
bytes. Ch0 read `0x92000000` and ch4 wrote `0x94800000`. The
prepass set `0xF3100118` and `0xF3100178` to `0x200` and
`0xF3110008` to zero. After both channels armed, the guest wrote
`0x11000` to `0xF310001C` and toggled `0xF3110004` from
zero to one before the AIF `0x11` completion. The full-frame
IIB pass immediately afterward set `0xF3100118/0xF3100178`
to `1` and `0xF3110008` to `1`. Its ch4 used control
`0x803`, twice the byte width (`0x2B00`) and 3,656 rows.
The normal RAW atlas route also used the `1` setting for
`0xF3100118/0xF3100178`.

The generic AIF layout identifies addressing and counts. Its ctrl
bit 0 requests a start, while bit 11 and bits 16–19 distinguish an
IIB transfer and its slot. The RAW source packing and the RC's
packed luma transport are established at their respective endpoints.
The CamPig and catch-all `io-f0` implementations only store the
prepass mode words. These mappings leave the prepass sample format
and pixel operator unknown. Equal geometry leaves identity and
same-size transforms possible. A hardware oracle would
capture the `0x200` job's input before start and its output at ch4
completion before buffer reuse, with a spatially varying RAW frame
and repeat exposure. Those samples would distinguish a byte copy
from repacking or a filter and could be checked against the known
ARW2 representation. Evidence is under `gallery-focus-integration/part2c-s20-hdr-geometry/`
in emulator recovery.

### Native HDR classifier and MakerNote result

The stock `av-cam.bin` function at `0x43871450` evaluates the
statistics block passed in `r2`. It records an eight-bit diagnostic
mask in the record returned by `0x438184F4`, at offset `+5`. Pass 1
stores its decision for the later pass. If either pass produces
decision 2, the paired response is `[2, 2]`. This decision can follow
a nonzero word at statistics `+0x04` (mask `0x02`), a value at `+0x30`
below the lower threshold (`0x04`), a nonnegative signed word at
`+0x6C` or `+0x9C` (`0x10`), or a value transformed from `+0x68` or
`+0x98` exceeding its threshold (`0x20`). The first two conditions
short-circuit the later comparisons. Bits `0x08`, `0x40` and `0x80`
can indicate a less severe decision 3.

The pairs at `+0x68/+0x6C` and `+0x98/+0x9C` hold signed
mantissas and exponents. The decision-2 check rejects a nonnegative
exponent before the `0x43A80AC4` converter is called. The converter
calculates mantissa times two to the exponent. An exponent of zero,
as used by the panorama motion model, would take this rejection path
in Auto HDR. The recorded diagnostic word `0x0049` is for the later
comparison with statistics `+0x104`. The `+0x30` comparison uses a
different interpolated threshold from the capture tuning table.

The callback at `0x438514C4` calls `0x438512DC` and reads the first
response word after the call succeeds. The instructions at
`0x43851592`–`0x438515A6` store HDR state 0 for response 1, state 2
for response 3, and state 1 for other responses, including response 2.
The native MakerNote writer at `0x4384C048` loads that state from
`[[capture+0x4960]+0x1BCC]`. Its branch at `0x4384C0CA` preserves
state 2 as role 2. State 0 becomes role 1, and state 1 becomes role
3. The writer also uses role 3 after logging a missing HDR context
or an unrecognized state. The call at `0x4384C104` writes the role
into entry 1 of Sony tag `0x200A`. A separate call writes the signed
strength into entry 0.

ExifTool displays role 3 as `HDR image (fail 2)`. The file field alone
cannot distinguish the inputs to the native decision or establish an
error in the CamCore `0x200` pass. The classifier mask and the paired
response expose those inputs separately from the JPEG encoder.

In a stock-only replay on `225ab747…`, the kit lens and the existing
PGM RAW fixture were used at 1/640 in S, Fine S. The physical Auto HDR
2.0 EV selection read `05` from Backup items `01070105` and `01070773`.
One full press dispatched CA shutter codes `1955`, `1A55` and `1855`.
Passive instruction probes recorded both classifier calls on CPU2.

| Pass | Statistics VA | Statistics `+0x30` | Decision | Mask | Response |
| --- | --- | --- | --- | --- | --- |
| 1 | `0x90A99800` | 0 | 2 | `0x04` | `[0, 0]` |
| 2 | `0x90A99800` | 0 | 2 | `0x04` | `[2, 2]` |

Both passes also read zero at `+0x04`, `+0x24`, `+0x68`, `+0x6C`,
`+0x98`, `+0x9C` and `+0x104`. The unsigned comparison at `0x4387160A`
took the lower-threshold branch before the signed comparisons. The
second capture callback had transport return 0 and payload result 2.
The role-0 write was observed at `0x4384C104`. The offline result
JPEG supplied the independent observation of role 3.

The two files, `_DSC6488.JPG` and `_DSC6489.JPG`, decoded at
2736 × 1536 with the same raster. ExifTool read `0 0` from tag
`0x200A` in the original and `18 3` in the HDR result. Both carried
HDR 2 EV at tag `0x022C`. A physical lever-off reached factor 7
suspend with `sus_error=0`. The NAND hash agreed across suspend
and quit, both FAT32 tables matched, and all four seeded files
were byte-identical. The passive probe and card audit are under
`goal-s20-hdr-classifier/` in emulator recovery.

The statistics producer can be traced upstream through the native
SA start request. `0x43954244` resolves descriptor ID `+0x12` of
its request via `0x43AD65C8` and supplies the resulting buffer to
`0x43AD67D8`. `0x43AD6648` translates this parameter buffer into word
`+0x10` of SA command `0x41`, which the SA manager programs into
host-to-SA mailbox A word 0. At descriptor `+0x288`, `0x43954244`
stores the translated address of a separate result buffer, resolved
from request resource ID `+0x10`. `0x4381A314` returns the parameter
and result through `r1` and `r2`, respectively. The caller loads its
result local at `sp+0x54` into `r7` at `0x43818AAA` and passes it in
`r2` to the HDR classifier. The two HME input buffer addresses are
in descriptor `+0x274` and `+0x27C`. The firmware identifies these
as `HME_BaseTar_Addr` and `HME_BaseRef_Addr`.
[SA command format](RE_SA_DSP.md#22-message-layouts-observed-in-r1-le-words)

### Apollo statistics request and completion

A focused stock replay on the same `225ab747…` emulator captured
both HDR passes with instruction probes and the SA and AIF device
traces. The native backup settings and bracket CA codes matched the
classifier replay above. Both HME requests used SA command `0x41`
with function byte `+9 = 1`. Request bytes `+8` were `0x10` and
`0x13`. The corresponding SA0 starts, numbers 12 and 13, used entry
`0x11FA0200`, program base `0x80000000` and mailbox words
`[0x11A4E180, 0x10A1B000, 0, 0]`. A 237,572-byte physical memory
read at `0x91FA0000` matched `sabin/sa_apollo.bin` byte for byte
(SHA-256 `1a4b4d42…`). Later SA starts reused the mailboxes with
different program entries and function byte `0x10`.

| Pass | Parameter VA | Result VA | Target bus address | Reference bus address |
| --- | --- | --- | --- | --- |
| 1 | `0x91A4E180` | `0x90A99800` | `0x17000000` | `0x14874000` |
| 2 | `0x91A4E180` | `0x90A99800` | `0x12000000` | `0x14874000` |

Both parameter blocks had pitch `0x2B80` at `+0x278` and value 4 at
`+0x324`. Before each HME start, RC AIF group `0xF3891000` channel 1
programmed the matching target address and width `0x1098`. Channel 0
received IIB lines of width `0x10A0`, and the pair raised completion
mask `0x03`. The front end read `0x97000040` and `0x92000040` for
these two transfers, respectively. The second HME target reuses the
physical address `0x92000000` after the original sensor RAW transfer.
The reference address had its own RC channel 1 writes of width `0x80`
at bus `0x14874000`, inside the earlier CamCore prepass destination
allocation. These observations trace buffer ownership and transfer
geometry. The replay did not sample the target and reference pixels
at the HME start, so the exposure-to-HME signal and pixel layout
remain open.

For each HME request, the observer read accessible zero words at
result offsets `+0x04`, `+0x30`, `+0x6C` and `+0x9C` both before
the SA start and after SA0 raised factor A `0x01` with mask `0xFF`.
The request returned zero, and the CPU resolved the same result VA
before the classifier reproduced mask `0x04` and paired result
`[2, 2]`. The existing opt-in Apollo panorama implementation also
uses the `0x11FA0200` entry. Its pitch and fixed panorama input
addresses exclude these HDR jobs, and its motion result uses an
exponent of zero. The missing HDR behavior is the Apollo statistics
calculation on both processed HME inputs before completion. The
observed descriptor and result fields define the handoff, while
a positive native result or independent program execution is still
needed to establish the calculation.

The card saved the uncorrected JPEG and an HDR role-3 JPEG. Both
decoded at 2736 × 1536 with identical rasters. The physical lever
reached factor-7 suspend with `sus_error=0`, the NAND hash agreed
across suspend and quit, and the offline card audit preserved the
four seeded files and both FAT32 tables. Evidence is under
`goal-s20-hdr-apollo/` in emulator recovery.

#### HME input samples at native dispatch

A stock replay on inner `35297fc` sampled the inputs at
`0x439544C2` before each native HME dispatch. Both requests retained
the parameter and result addresses above. For each target, the
observer read the first 4,096 bytes of rows 0, 1, 24, 128 and 256
at pitch `0x2B80`. The first target's rows 0 and 1 were entirely
`0x80`. The later rows had 128, 32 and 2,720 nonzero bytes,
respectively, all `0x80`. The second target had 2,113–2,157
nonzero bytes in each sampled row, with a maximum of `0xFE` and
different row hashes.

At the reference bus address `0x14874000`, the same five offsets
were accessible and all ten samples were zero. Row 0 starts at the
known reference base. The four later offsets use the target pitch
as a sampling interval; the reference pitch is still unknown.
Both statistics blocks again took classifier mask `0x04`, and the
second pass returned `[2, 2]`. This localizes a missing input to
the measured reference surface before the SA statistics completion.
The prepass sample operator and the SA result calculation remain
open.

Both JPEGs decoded at 2736 × 1536 to the same raster and
retained the separate native roles `0 0` and `18 3` in tag
`0x200A`. The four original files were byte-identical, the
FAT32 copies agreed, and the NAND hash matched across native
factor-7 suspend and quit. Evidence is under
`hdr-apollo-hme-surfaces.c2hNDA/` in emulator recovery.

An isolated CamCore control copied the 20,122,624 bytes from the
measured source to the destination during completion of the
`0x200` prepass. The identity transfer was enabled only for
the measured address, mode and channel geometry. The five
reference samples now contained 2,137–2,204 nonzero bytes per
4,096-byte read. The two target sample sets matched the previous
run. The four traced statistics fields were still zero in both
passes, and the native classifier again reported mask `0x04`
and paired result `[2, 2]`. Populating the reference is
insufficient to produce the statistics, and the prepass format
remains unverified. The identity copy was a diagnostic in a
disposable QEMU build.

The two JPEGs decoded strictly to the same raster and retained
their native HDR roles `0 0` and `18 3`. The four seed payloads,
FAT32 mirrors and suspend-to-quit NAND hash passed. Evidence is
under `hdr-prepass-identity-control.r7Piln/` in emulator recovery.

## 11. Orientation ADC stimulus

The machine option `orientation-inputs` sets the two inputs of
ADC unit 0 channels 6 and 7. The monitor accepts the same
two-letter value at runtime. It codes the two loads independently
as `l` for 384 and `h` for 1023. Those values are on opposite
sides of the native 465–528 hysteresis band from §6. The option
uses the ADC model's idle setter, so the next ADC reset restores
the same externally selected levels. The default remains
`ll`, the previous level stimulus.

The clean QEMU build from `d7b1d19` (SHA-256 `1f825363…`)
reached both stock loader stages with a copied NAND and SD.
The actual ADC result words `0xF240602C` and `0xF2406030`
read `384/384`, `1023/384`, `384/1023`, and `1023/1023`
after selecting `ll`, `hl`, `lh`, and `hh` respectively.
An invalid `lg` request left both channels at 1023. Selecting
`ll` restored both to 384. A matching relink on the known
`8928368` reference also reached native shooting and exposed
the SD filesystem.

In the full-build replay, the stock firmware accepted five
separate shutter presses in M with the electronic kit-lens
fixture. From the same running camera, the monitor drove
`ll → hl → hh → lh → ll` with each selection confirmed at the
ADC. The camera saved 2, 2, 2, 3, and 2 JPEG/ARW pairs
respectively. All JPEGs decoded strictly, and LibRaw unpacked all
ARWs at 5504 × 3656. The JPEG Exif Orientation sequence was
`1 → 6 → 3 → 8 → 1` in the same groups. At the final low/low
selection the native quadrant byte at physical `0x83E75216`
returned to zero.

The stock power lever reached native suspension with factor 7
and retained DDR. After quit, both FAT32 copies agreed and
all four seeded media files remained byte-identical. The test
establishes the firmware's digital orientation response. The
stimulus magnitudes specify model inputs instead of a measured
transfer curve for the physical sensor.

Artifacts are in local `goal-emure-orientation/`.

## 12. Native-path colour: still develop registers and an opt-in colour atlas

On the native still path (`-M ccnr-gray=on`, `jpeg-pipeline=on`), the
CamCore-to-RC atlas is written by the model from the scene RAW. Before this
change it carried luma only, with neutral chroma, so every native-path JPEG
was grayscale ([menu/0012](<../menu/0012. menu-fix-phase-and-acceptance.md#s28-single-jpeg-repeatability-on-the-current-overlay-2026-12-22>),
§9 above). The atlas is packed `Cb Y Cr Y`. The colour is therefore already
present when the frame leaves the CamCore develop stage. RC and the APL/SPICA
strips copy it on to the encoder. The chroma for the JPEG comes from the
unit-1 CamCore develop, not from a later SPICA stage [V: atlas format; H: no
further colour stage after the atlas]. SPICA still models job completion
only (§5).

### 12.1 Develop registers programmed for a still [V]

The method was a stock capture with the colour chart below as the RAW
scene. The Daylight and Fluorescent traces ran on QEMU `6080f78`. The
saturation and B/W traces ran on `3504a3a`, which changes only the atlas
model. HMP `log unimp` was on from the full press until
the file was saved, and the log kept every 32-bit write to
`0xF30xxxxx`/`0xF31xxxxx`. All captures used P, Fine, 16:9 and Single
drive, with the kit lens. The White Balance (Backup `0x01070019`) and
Creative Style (`0x01070175`, saturation `0x01070187`) values were
written with `bk.elf` in an earlier boot. The JPEG MakerNote confirmed
each setting (tag `0x0115` for White Balance, `0xB020` for Creative
Style, Exif `0xA409` for saturation). Backup White Balance values 01, 02, 03, 04 and 05 gave
Auto, Daylight, Cloudy, Shade and Fluorescent. The value for
Incandescent was not found. The develop words below were written once
per still. Each write came after the RAW DMA and before the first
atlas strip.

| Unit-1 address | Content | Standard, Daylight | Fluorescent | Standard, saturation +3 | B/W |
|---|---|---|---|---|---|
| `0xF3111900/04/08` | White balance gain R, G, B, unsigned Q8 | `0x2CF/0x100/0x195` | `0x284/0x100/0x24C` | as Daylight | as Daylight |
| `0xF3111400/0C` | `0x4000`/gain for R and B (Q14) | `0x16C9/0x2874` | `0x1970/0x1BDD` | as Daylight | as Daylight |
| `0xF311550C…+0x2C` | 3 × 3 colour matrix, signed Q10, rows sum to `0x400` | `911 253 −140 / −44 1340 −272 / −25 −48 1097` | same | same | `732 292 0 / 0 1024 0 / 0 42 982` |
| `0xF31156AC/B0/BC/C0` | four positive words | `84 99 83 86` | `88 102 71 77` | `116 136 114 118` | `0 0 0 0` |
| `0xF31156A4/A8/B4/B8` | four negative words | `−64 −96 −44 −48` | `−80 −92 −34 −54` | unchanged | `−74` at `+0xA4`, others unchanged |
| `0xF3115300…0x547C` | 96-entry 10-bit tone curve | Standard curve | same | same | different curve |

* The same gain words are also copied into `0xF3114200/04` (packed),
  `0xF3114400…` and `0xF3114900…`. Live view writes them to the unit-0
  bank (`0xF3011900`, `0xF3011400`) on every develop pass.
* Cloudy wrote `0x30F/0x100/0x172` and Shade `0x367/0x100/0x14C`. These
  were read from the model's develop log line, not traced. Auto wrote
  the Daylight gains. The live-view fixture is gray, so the AWB
  result is neutral here.
* Saturation +3 scales only the four positive words, by 1.37. B/W sets
  them to zero and also sets `0xF31156D0` to 1. These words act as a
  chroma gain. Which word applies to which hue is not decoded.
* Tone curve: the step between entries roughly doubles at entries 32,
  48, 64 and 80. This fits input segments of `s, 2s, 4s, 8s, 16s` and a
  full scale of 512 `s`. The curve reaches 1023 at entry 87. Its input
  scale relative to the RAW samples is not decoded [H].
* The ARM-side WB formula in [imaging/0011 §9](<../imaging/0011. avcam-3a-spica-recovered-formulas.md>)
  produces these gains. The table gives the hardware words that it
  lands in.

### 12.2 Model (`cxd90014-aif.ccnr-atlas-colour`, opt-in) [H]

`-global cxd90014-aif.ccnr-atlas-colour=on` with `-M ccnr-gray=on` and an
RGB PPM `raw-source` replaces the grayscale atlas in
`aif_ccnr_gray_atlas()`:

1. For each output pixel pair, read the RGGB quad under it from the
   ARW2-packed RAW in DDR. `v = (sample − 128) / 6` reverses the fixture
   mapping. The quad gives R, the mean of the two greens, and B. No
   interpolation is done across quads.
2. White balance: multiply each channel by `(g_c / g_G) / (d_c / d_G)`,
   where `g` is read from `0xF3111900` and `d` is the Daylight
   preset. The fixture convention is that a scene PPM is balanced for
   Daylight. The develop output then equals the scene for Daylight.
3. Apply the matrix read from `0xF311550C` and clamp to 0…255. If a row
   does not sum to `0x200…0x800`, for example in an unprogrammed bank,
   the identity matrix is used.
4. Convert to studio-range BT.601 `Cb Y Cr Y`. Scale chroma by the sum of
   the four positive `0xF31156A4` words divided by the Standard/Daylight
   sum (352).
5. `ccnr_still_collect()` converts the strips back to R, G, B, so the SA
   HLE encodes a 3-component scene.

The tone curve and the four negative chroma words are not applied.
The B/W curve and contrast are therefore not rendered. Luma has the
resolution of one Bayer quad (2 × 2). The ARW still holds the
unbalanced fixture values, so an external RAW converter that applies
the camera's Daylight gains does not reproduce the JPEG. With the
option off, the code path and the pixels are unchanged.

### 12.3 Results (QEMU `eng-spica-colour` `27c3e35`, binary `8021d36b…`)

The scene was a 640 × 480 PPM with twelve 120 × 70 patches on gray 96.
Live view used its gray conversion. The table gives the mean decoded RGB
over the inner 60 % of each patch. Each JPEG was decoded strictly at
5456 × 3064. Each patch maps to the JPEG through RAW column `8 + x` and
row `296 + y`.

| Patch | Scene | Auto | Daylight | Cloudy | Shade | Fluorescent | Daylight, saturation +3 | Daylight, B/W |
|---|---|---|---|---|---|---|---|---|
| red | 200, 40, 40 | 182, 33, 35 | 182, 33, 35 | 198, 34, 32 | 219, 34, 29 | 158, 32, 56 | 222, 16, 20 | 75, 75, 75 |
| green | 40, 180, 40 | 74, 223, 35 | 74, 223, 35 | 79, 224, 31 | 83, 223, 26 | 72, 216, 56 | 44, 249, 0 | 135, 135, 135 |
| blue | 40, 40, 200 | 18, 0, 210 | 18, 0, 210 | 23, 2, 191 | 31, 6, 172 | 1, 1, 245 | 13, 0, 255 | 57, 57, 57 |
| gray | 128, 128, 128 | 128, 128, 128 | 128, 128, 128 | 140, 131, 114 | 154, 133, 104 | 109, 113, 187 | 128, 128, 128 | 128, 128, 128 |
| cyan | 40, 180, 200 | 52, 180, 205 | 52, 180, 205 | 60, 186, 185 | 66, 190, 166 | 40, 155, 248 | 18, 195, 228 | 153, 153, 153 |
| magenta | 200, 40, 200 | 162, 0, 207 | 162, 0, 207 | 177, 1, 187 | 203, 2, 168 | 127, 3, 247 | 196, 0, 255 | 92, 92, 92 |
| yellow | 200, 190, 40 | 221, 230, 29 | 221, 230, 29 | 237, 230, 26 | 255, 229, 22 | 198, 224, 53 | 226, 236, 0 | 176, 176, 176 |
| white | 220, 220, 220 | 220, 220, 220 | 220, 220, 220 | 240, 224, 199 | 255, 230, 176 | 186, 195, 254 | 220, 220, 220 | 220, 220, 220 |
| orange | 220, 120, 30 | 221, 140, 22 | 221, 140, 22 | 238, 139, 19 | 255, 139, 16 | 197, 139, 42 | 249, 135, 2 | 132, 132, 132 |
| skin | 200, 150, 120 | 199, 155, 116 | 199, 155, 116 | 215, 157, 107 | 238, 161, 93 | 172, 143, 174 | 212, 152, 100 | 157, 157, 157 |
| sky | 90, 130, 210 | 83, 110, 217 | 83, 110, 217 | 94, 115, 196 | 105, 120, 175 | 63, 87, 249 | 71, 109, 254 | 130, 130, 130 |
| dark | 40, 40, 40 | 40, 40, 40 | 40, 40, 40 | 44, 40, 37 | 49, 42, 32 | 34, 35, 56 | 40, 40, 40 | 40, 40, 40 |
| WB words R/G/B | | `0x2CF/0x100/0x195` | `0x2CF/0x100/0x195` | `0x30F/0x100/0x172` | `0x367/0x100/0x14C` | `0x284/0x100/0x24C` | `0x2CF/0x100/0x195` | `0x2CF/0x100/0x195` |
| chroma gain | | 1.000 | 1.000 | 0.991 | 0.991 | 0.960 | 1.375 | 0 |
| decoded RGB hash | | `3460999c…` | `3460999c…` | `1588aa50…` | `4f9d0cdc…` | `4a286c1f…` | `184c3e00…` | `573efab5…` |

* Daylight and Auto decode identically (RGB hash `3460999c…`). Every
  neutral patch is exact. The saturated patches follow the scene and
  show the effect of the matrix, for example red `200, 40, 40` →
  `182, 33, 35`.
* The presets move the image in the expected directions. Cloudy and
  Shade warm it (gray 128 → `140, 131, 114` and `154, 133, 104`).
  Fluorescent cools it (gray → `109, 113, 187`). Saturation +3 increases
  chroma at unchanged neutrals. B/W gives R = G = B in every patch.
* Every patch matched the formula in 12.2, computed from the logged
  register words, within 3.1 levels (Fluorescent 2.6, B/W 0.8).
* The default path (option off) on the same binary saved a main scan
  byte-identical to the pre-change build (3,350,279 bytes). It decoded to
  the same grayscale RGB hash (`83bc440d…`).
* Guarded Card CFW: the launcher returned 0 with the guard UP. The
  card launcher was pinned to the outer `ad94009` version. A press
  under the CFW UI saved a Daylight JPEG with the same main scan
  (458,783 bytes) and the same decoded RGB (`3460999c…`) as stock.
  The NAND SHA-256 (`eff15748…`) was the same at guard-up, at lever
  suspension and after quit. Both FAT copies agreed, the emuNAND and
  overlay headers were intact, and the four seeded media files kept
  their hashes.

Evidence is in local `state/recovery/spica-colour.*/`. It holds the
filtered write traces, the scripts and the decoded tables. The NAND
and card images were deleted.

### 12.4 References and open items

The option is off by default, so no existing pixel reference changes.
Making it the default would change every `jpeg-pipeline` reference. This
includes the S28 wide and crop references of imaging/0017 §11–§12 and
menu/0012 (`18d2427c…`), because a PGM fixture would then also be
developed at quad resolution. Open items:

* the input scale of the tone curve;
* the per-hue meaning of the `0xF31156A4` words, including the four
  that do not follow saturation;
* Creative Style contrast and the B/W curve;
* a full demosaic;
* the Backup White Balance value for Incandescent;
* AWB with a colour live-view fixture;
* a balanced ARW for the same scene.

## 13. Native-path colour, continued: tone curve, Creative Style and the Incandescent preset

This section continues §12. It decodes the tone-curve input and applies the
curve as a second opt-in, `cxd90014-aif.ccnr-atlas-tone`. It also traces
Creative Style contrast and the other styles, finds the Incandescent
White Balance value and maps where the `0xF31156A4` words come from.
Method as in §12.1: stock captures of the same chart, `bk.elf` settings
in an earlier boot, and HMP `log unimp` during the capture. The new
register traces (Incandescent, contrast ±3, Vivid, Portrait, Landscape,
Sunset) ran on the integ build, source `aaf3906`. The Daylight,
Fluorescent, saturation +3 and B/W traces are those of §12.1. The
results ran on `eng-spica-tone` `5a6054f`.

### 13.1 Incandescent is Backup White Balance `0x09` [V]

`libcamera.so` maps each HAL `whitebalance` value to an SDCom `s_wbMode`
value (the `D=` column of
[`settings_sdcom_map.tsv`](<../../../packages/android-app/docs/settings_sdcom_map.tsv>)).
These `D` values equal the Backup `0x01070019` values already known from
§12.1 and menu/0011 (auto 1, daylight 2, cloudy 3, shade 4, flash 10,
colour temperature 14, underwater 18). By the same table, incandescent is 9,
and the four fluorescent presets are cool white 5, day white 6,
daylight 7 and warm white 8. A disposable NAND seeded with `09` gave
MakerNote `0x0115` = Tungsten. The firmware wrote these gains:

| Preset | `0xF3111900/04/08` (Q8) | `0xF3111400/0C` (Q14) | R, B relative to Daylight |
|---|---|---|---|
| Daylight (`02`) | `0x2CF/0x100/0x195` | `0x16C9/0x2874` | 1, 1 |
| Incandescent (`09`) | `0x1AD/0x100/0x2EE` | `0x2630/0x15D8` | 0.60, 1.85 |

The R gain drops and the B gain nearly doubles. This compensates warm
light, so a Daylight-balanced scene renders blue (13.5). The preset also
rewrote the `0xF31156A4` words (13.4).

### 13.2 Tone curve input [V: structure and anchor; H: fixture scale]

The curve at `0xF3115300…0x547C` has 96 unsigned 10-bit entries. The
traces show:

* Its input is the 12-bit linear signal above black. The unit-1 black
  words (`0xF311118C…0xF31111A8`, `0xF3114100…0C`) all read `0x80`.
  This equals the fixture's RAW pedestal of 128, so the develop works in
  the same 12-bit domain as the RAW samples.
* The entries form six segments of 16, with steps of 8, 8, 16, 32, 64
  and 128 counts. Segment ends are 128, 256, 512, 1024, 2048 and 4096.
  Above 256 each segment is one octave. Entry `k` is the output at the
  end of its step, and the curve starts at 0. For example, Standard
  entry 0 is 15 and the next steps are 15, 17 and 20.
* Evidence for the steps: with this spacing, the slope per input count
  changes by a factor of 0.82–1.04 across the boundaries at entries 32, 48
  and 64. This holds for all eleven traced curves. With equal spacing
  the factor would be 1.65–2.09, a kink at every boundary.
* Anchor: contrast +3 and −3, B/W, Portrait, Vivid and Landscape all cross
  the Standard curve at input 299–315. The output there is 469–483/1023,
  or 117–120 in 8 bits, which is the sRGB value of 18 % grey (118). This
  places middle grey about 3.7 EV below the 12-bit signal full scale
  (300 of ~3968).
* The curve reaches 1023 at entry 87 (input 3072) in every style.

`ccnr-atlas-tone=on` (with `ccnr-atlas-colour=on`) applies it. The
matrix output stays in 12-bit counts, `(sample − 128) × gain_rel`,
clamped to 0…4096. The curve is interpolated linearly between entries
and scaled to 8 bits. The rest is as in §12.2. A table that is not
monotonic, exceeds `0x3FF` or ends below `0x200` leaves the linear §12
model in place. The fixture's scale of 6 counts per 8-bit step is a
convention [H]. Scene value 255 is 1530 counts (≈ 2.4 EV above middle grey
at scene 50), so the chart renders bright. Its grey 128 decodes as 189.

### 13.3 Creative Style and contrast [V]

All styles used Daylight. Each was confirmed by MakerNote `0xB020`
(Standard, Vivid, Portrait, Landscape, Sunset, BW) and, for contrast,
Exif `0xA408` (2 hard, 1 soft). The Backup `0x01070175` values follow
the SDCom `s_colorModeType2` column: Standard 1, Vivid 2, Portrait 4,
Landscape 5, B/W 6 and Sunset 10. Contrast is `0x01070178` (signed,
`03`/`FD`). Relative to Standard:

| Setting | Tone curve | Matrix `0xF311550C` | `0xF31156A4` words | Other |
|---|---|---|---|---|
| Contrast +3 | steeper S, entries 0–3: `8 15 23 32` | same | same | – |
| Contrast −3 | flatter, entries 0–3: `33 61 85 109` | same | same | – |
| Vivid | own curve, entries 0–3: `11 21 31 46` | `911 270 −157 / −44 1400 −332 / −25 −46 1095` | changed | `0xF3115900` block enabled |
| Portrait | own curve, entries 0–3: `23 46 67 93` | same as Standard | changed | `0xF3115900` block enabled |
| Landscape | as Vivid | `911 230 −117 / −44 1360 −292 / −25 −47 1096` | changed | `0xF3115900` block enabled; `0xF3115AC4` `0x9CAB`, `0xF3115C10` `0x4C` |
| Sunset | as Landscape | as Landscape | as Landscape | `0xF3115900` block off; `0xF3115C10` `0x4C` |
| B/W | own curve, entries 0–3: `11 23 34 48` | `732 292 0 / 0 1024 0 / 0 42 982` | unsigned four 0, `+0x00` `−74`, `0xF31156D0` 1 | – |

* Contrast changes only the curve. With the Daylight preset, Sunset
  programs the same develop words as Landscape except for the
  `0xF3115900` block and `0xF3115AC4`. Its warmer rendering is not
  visible in these words.
* The `0xF3115900` block is identical for Vivid, Portrait and Landscape:
  `+0x04` 1, `+0x18/+0x28/+0x30/+0x48` 1 → 0, and the signed words
  `−18 8 −9 23 −24 7 −8 10` at `+0x1C…+0x38` [H: role].
* 8-bit outputs of the curves for scene values 16, 32, 64, 96, 128, 192
  and 255 (inputs 96…1530): Standard `48 84 135 167 188 214 229`,
  contrast +3 `31 77 141 179 202 225 238`, contrast −3
  `58 89 131 156 174 200 215`, Vivid/Landscape/Sunset
  `41 80 136 170 191 217 232`, Portrait `55 87 133 162 183 209 225`,
  B/W `39 82 136 170 192 218 233`.

### 13.4 The `0xF31156A4` words [V: source and layout; H: per-hue role]

A temporary, uncommitted QEMU build logged the guest PC of selected
unit-1 writes. Each writer is in av-cam:

| Register | Writer PC | Caller (LR) |
|---|---|---|
| `0xF3111900` (WB) | `0x43ACF348` | `0x43ACF411` |
| `0xF311550C` (matrix) | `0x43AD0356` | `0x43AD0461` |
| `0xF31156A4` | `0x43AD1F26` | `0x43AD2165` |
| `0xF3115BB0` | `0x43AD1440` | `0x43AD186F` |
| `0xF3115300`, `0xF3115B18` | `0x4394AA04`/`0C` (word copy) | – |

The tone curve and the `0xF3115B18` table are block copies of a runtime
table, so their source is not visible at the write. Live view copies the
unit-0 curve on every frame. `FUN_43AD2152` programs the eight words
from one parameter block. It takes four signed bytes `s0…s3` (block
`+0x66…+0x69`) and four unsigned bytes `u0…u3` (`+0x6A…+0x6D`), and
writes them as follows:

| Register | `+0xA4` | `+0xA8` | `+0xAC` | `+0xB0` | `+0xB4` | `+0xB8` | `+0xBC` | `+0xC0` |
|---|---|---|---|---|---|---|---|---|
| Field | s0 | s2 | u0 | u2 | s3 | s1 | u3 | u1 |
| Standard, Daylight | −64 | −96 | 84 | 99 | −44 | −48 | 83 | 86 |
| Standard, Fluorescent | −80 | −92 | 88 | 102 | −34 | −54 | 71 | 77 |
| Standard, Incandescent | −67 | −56 | 82 | 99 | −58 | −60 | 85 | 91 |
| Saturation +3 | −64 | −96 | 116 | 136 | −44 | −48 | 114 | 118 |
| Vivid | −68 | −80 | 92 | 112 | −38 | −58 | 87 | 90 |
| Portrait | −88 | −64 | 96 | 112 | −32 | −56 | 96 | 96 |
| Landscape, Sunset | −68 | −80 | 88 | 116 | −32 | −52 | 95 | 90 |
| B/W | −74 | −96 | 0 | 0 | −44 | −48 | 0 | 0 |

* The unsigned bytes are gains. Saturation scales all four by the same
  factor and B/W zeroes them. The signed bytes do not follow saturation.
  Both sets change with the WB preset and the style. The hardware groups
  them as two quadruples `{s0, s2, u0, u2}` and `{s3, s1, u3, u1}`.
  `0xF3115680` is `0x40` in every trace, which suggests a Q6 unit
  (64 = 1.0).
* A per-hue reading fits the data: four colour-difference sectors, each
  with a gain `u` and a signed `s` [H]. Landscape raises `u2` (+17 %) and
  `u3` (+14 %) most, and Portrait raises all four by 12–16 % and moves
  `s0` and `s2` the most. Which sector each pair covers, and what the
  signed value does, cannot be decided from the register values alone.
  Two things would settle it: the code that fills the block (a global
  parameter block read by `FUN_437E4354` and its siblings, filled
  elsewhere) or a reference photo from a real camera. The model keeps the
  single chroma gain of §12.2. It now also includes the Vivid, Portrait
  and Landscape gains (sum of `u`/352 = 1.08, 1.14, 1.11).

### 13.5 Results (QEMU `eng-spica-tone` `5a6054f`)

Same chart and patch method as §12.3, with `ccnr-atlas-colour=on` and
`ccnr-atlas-tone=on`. The "worst prediction error" is the largest
difference over all patches and channels, in 8-bit levels, between the
decoded mean and the 13.2 model. The model was computed in Python from
the register words and the 96 curve entries logged by the run. White
Balance, Standard style:

| Patch | Scene | Daylight | Auto | Incandescent | Fluorescent |
|---|---|---|---|---|---|
| red | 200, 40, 40 | 212, 87, 93 | 212, 87, 93 | 175, 75, 147 | 200, 80, 126 |
| green | 40, 180, 40 | 146, 222, 87 | 146, 222, 87 | 124, 221, 140 | 140, 220, 123 |
| blue | 40, 40, 200 | 54, 0, 220 | 54, 0, 220 | 0, 0, 250 | 7, 2, 229 |
| gray | 128, 128, 128 | 189, 189, 189 | 189, 189, 189 | 136, 171, 227 | 175, 180, 212 |
| cyan | 40, 180, 200 | 120, 210, 218 | 120, 210, 218 | 44, 194, 247 | 96, 201, 233 |
| magenta | 200, 40, 200 | 201, 0, 218 | 201, 0, 218 | 136, 0, 248 | 184, 5, 231 |
| yellow | 200, 190, 40 | 222, 224, 78 | 222, 224, 78 | 195, 223, 136 | 215, 222, 119 |
| white | 220, 220, 220 | 222, 222, 222 | 222, 222, 222 | 180, 208, 248 | 213, 215, 240 |
| orange | 220, 120, 30 | 223, 195, 60 | 223, 195, 60 | 194, 192, 117 | 216, 193, 97 |
| skin | 200, 150, 120 | 217, 202, 181 | 217, 202, 181 | 178, 191, 225 | 207, 195, 207 |
| sky | 90, 130, 210 | 154, 177, 221 | 154, 177, 221 | 72, 135, 248 | 135, 158, 236 |
| dark | 40, 40, 40 | 100, 100, 100 | 100, 100, 100 | 59, 83, 147 | 87, 91, 129 |
| chroma gain | | 1.000 | 1.000 | 1.014 | 0.960 |
| worst prediction error | | 1.8 | 1.8 | 2.3 | 1.7 |
| decoded RGB hash | | `8bbd223e…` | `8bbd223e…` | `443beb9e…` | `e7b9cde5…` |

Creative Style and contrast, Daylight:

| Patch | Scene | Contrast +3 | Contrast −3 | Vivid | Portrait | Landscape | Sunset | B/W | Saturation +3 |
|---|---|---|---|---|---|---|---|---|---|
| red | 200, 40, 40 | 222, 81, 89 | 198, 91, 97 | 222, 81, 89 | 218, 84, 91 | 225, 79, 89 | 225, 79, 89 | 130, 130, 130 | 243, 74, 81 |
| green | 40, 180, 40 | 156, 232, 80 | 140, 209, 92 | 150, 231, 76 | 137, 222, 77 | 140, 230, 72 | 140, 230, 72 | 185, 185, 185 | 131, 237, 51 |
| blue | 40, 40, 200 | 37, 0, 228 | 63, 0, 205 | 39, 0, 237 | 60, 0, 238 | 58, 0, 242 | 58, 0, 242 | 113, 113, 113 | 57, 0, 255 |
| gray | 128, 128, 128 | 201, 201, 201 | 175, 175, 175 | 191, 191, 191 | 183, 183, 183 | 191, 191, 191 | 191, 191, 191 | 192, 192, 192 | 189, 189, 189 |
| cyan | 40, 180, 200 | 120, 222, 227 | 118, 195, 203 | 114, 215, 225 | 111, 208, 217 | 114, 215, 225 | 114, 215, 225 | 197, 197, 197 | 96, 220, 230 |
| magenta | 200, 40, 200 | 216, 0, 231 | 188, 1, 204 | 214, 1, 233 | 213, 0, 232 | 221, 0, 238 | 221, 0, 238 | 144, 144, 144 | 246, 1, 255 |
| yellow | 200, 190, 40 | 233, 234, 70 | 209, 211, 86 | 227, 230, 63 | 220, 221, 65 | 223, 229, 59 | 223, 229, 59 | 206, 206, 206 | 228, 231, 30 |
| white | 220, 220, 220 | 232, 232, 232 | 208, 208, 208 | 225, 225, 225 | 217, 217, 217 | 225, 225, 225 | 225, 225, 225 | 226, 226, 226 | 222, 222, 222 |
| orange | 220, 120, 30 | 232, 208, 48 | 208, 180, 70 | 227, 201, 44 | 221, 190, 50 | 228, 200, 41 | 228, 200, 41 | 185, 185, 185 | 236, 197, 14 |
| skin | 200, 150, 120 | 227, 214, 195 | 203, 187, 171 | 220, 205, 182 | 212, 195, 175 | 222, 206, 183 | 222, 206, 183 | 205, 205, 205 | 221, 201, 174 |
| sky | 90, 130, 210 | 165, 190, 231 | 147, 164, 207 | 155, 177, 226 | 149, 172, 222 | 157, 179, 229 | 157, 179, 229 | 191, 191, 191 | 147, 177, 237 |
| dark | 40, 40, 40 | 95, 95, 95 | 104, 104, 104 | 99, 99, 99 | 102, 102, 102 | 99, 99, 99 | 99, 99, 99 | 99, 99, 99 | 100, 100, 100 |
| chroma gain | | 1.000 | 1.000 | 1.082 | 1.136 | 1.105 | 1.105 | 0 | 1.375 |
| worst prediction error | | 2.5 | 2.7 | 2.2 | 2.2 | 2.5 | 2.5 | 0.7 | 1.8 |
| decoded RGB hash | | `58849c69…` | `ceac6a73…` | `0fb5239f…` | `8b0101d9…` | `ff0e50f9…` | `ff0e50f9…` | `691fb0fe…` | `1e6ecbe4…` |

* Neutrals follow the curve: grey 128 → 189 for Standard, 201 for contrast
  +3, 175 for contrast −3. Dark 40 → 100, 95 and 104, so contrast
  pivots between the two. Auto still equals Daylight, because the
  live-view fixture is grey (§12.1).
* Incandescent turns the chart blue (grey → `136, 171, 227`, white →
  `180, 208, 248`), the expected result of tungsten compensation on a
  Daylight-balanced scene. Fluorescent shifts it less (grey →
  `175, 180, 212`).
* Vivid, Portrait and Landscape raise chroma through their matrix and
  gain words (red `212, 87, 93` → `222, 81, 89`, `218, 84, 91`,
  `225, 79, 89`). B/W gives R = G = B through its own curve (grey 192).
  Sunset decodes identically to Landscape, because the only develop
  difference, the `0xF3115900` block, is not modelled.
* Every run matched the model within 2.7 levels.
* Unchanged paths, same binary: `ccnr-atlas-colour=on` alone (Daylight)
  decoded to `3460999c…` with the same main scan (SHA-256 `548b9ae1…`) as
  the §12.3 run. The default path (both options off) decoded to
  `83bc440d…`, again with the same main scan (`210cdef0…`) as §12.3.
* Guarded Card CFW (Daylight, both options on; launcher pinned to the
  outer `ad94009` version as in §12.3): the launcher returned 0 with the
  guard UP, and the guard was still UP before the lever. The CFW JPEG
  has the same main scan (445,771 bytes, `337a3d0c…`) and decoded RGB
  (`8bbd223e…`) as stock. The NAND SHA-256 (`5841db35…`) was the same at
  guard-up, at lever suspension and after quit. Both FAT copies agreed,
  and the four seeded media files kept their hashes.

The QEMU binary was built from `aaf3906` plus the working tree that
became `5a6054f`. The two differ only in one comment and the embedded
version string. Evidence is in local `state/recovery/spica-tone.*/`.
It holds the register traces, the PC trace, the debug patch, the
scripts and the tables. The NAND and card images were deleted.

### 13.6 AWB with a colour live-view fixture (not done)

This was not cheap. The live-view fixture (`lv-source`) is written after
develop, as the RC output. AWB reads the OPD result block instead. Per
zone, the firmware derives two colour ratios from `+0x78C` (`a·0x2000/n`,
`b·0x2000/n`; `hw/misc/cxd90014_opd.c`). The OPD model always writes
unity ratios, so AWB returns the Daylight gains. Modelling it needs
three things: per-zone ratios computed from a colour fixture, a decoded
meaning of `a` and `b`, and live metering on.

### 13.7 References and open items

Both options are off by default, so no existing reference changes.
`ccnr-atlas-colour=on` alone is byte-identical to §12. Turning on
`ccnr-atlas-tone` changes every colour-path pixel. The chart renders
brighter (grey 128 → 189), because the fixture scale puts scene 128 at
768 counts, about 1.4 EV above the curve's middle grey (~300). A default-on decision would need the jpeg-pipeline references
refreshed (§12.4), and probably a fixture exposure convention, for
example `raw-exposure-reference`. Open items:

* the per-sector role of the `0xF31156A4` words and the code that fills
  their parameter block;
* the `0xF3115900` block (Vivid, Portrait and Landscape) and the
  `0xF3115B18`/`0xF3115BB0` tables;
* Sunset rendering under Daylight;
* AWB from colour OPD zone ratios (13.6);
* a full demosaic;
* a balanced ARW for the same scene;
* a camera-calibrated fixture scale.

### 12.5 / 13.8 note: calibration against three real ILCE-5000 ARWs (2026-12-23)

Three real ILCE-5000 ARWs supplied with the project were parsed (LibRaw/ExifTool)
and the §12/§13 develop constants reconciled against them; full detail in
`RE_RAW_DEVELOP.md` ("User-supplied ILCE-5000 RAW calibration"). Findings:

* The develop white-balance registers (`0xF3111900`) and colour matrix
  (`0xF311550C`) read by the model are the camera's own values, so they need no
  change: the real ARWs' embedded matrix is neutral-preserving (rows sum 1024)
  and shares its green row with the register matrix, and the model's neutral
  patches already decode exactly neutral (§12.3). The embedded SR2 `ColorMatrix`
  (`1292 -180 -88 / -44 1340 -272 / -24 -108 1156`, the DNG-path matrix) is more
  saturated than the register (JPEG-path) matrix, as expected for a path that
  also applies the tone curve and the separate chroma gain.
* The fixture pedestal of 128 (ARW2 packed) was found to decode to ~256, half
  the real BlackLevel of 512. A new opt-in `cxd90014-aif.raw-black-reference`
  (default 0 = legacy 128, byte-identical) sets it to the camera black (256
  packed = 512 after LibRaw). It changes only the saved ARW's dark floor, not
  the developed JPEG (the develop subtracts the same pedestal), so §12/§13 JPEG
  references are unchanged with the option off.

## 14. Native-path colour: per-pixel demosaic of the develop atlas (2026-12-23)

The opt-in colour develop of §12/§13 sampled one RGGB quad per 2 × 2 block
(`aif_develop_pair`: one R, the mean of the two greens, one B) and gave both
pixels of an output pair the same luma, so developed luma was per quad — the
`[H]` note of §12.2 and the "a full demosaic" open item of §12.4/§13.7. This
section replaces that with a per-pixel bilinear demosaic of the RGGB Bayer
field, under the same opt-in options (`ccnr-atlas-colour` / `-tone`); the
default output is unchanged.

### 14.1 What changed

`cxd90014_aif.c`, colour branch of `aif_ccnr_gray_atlas()`:

* **`aif_demosaic()`** — per output pixel (row, column) takes its own Bayer
  sample and interpolates the two missing colours from the 3 × 3 neighbourhood
  (standard bilinear demosaic: at an R or B site the opposite-colour value is
  the mean of the four diagonal neighbours and green the mean of the four
  orthogonal ones; at a green site the two chroma values are the means of the
  horizontal and vertical pairs). Absolute column/row parity selects the site
  (even row/even column = R), matching the fixture encoder `aif_raw_still_frame()`
  ("even Bayer rows are R/G, odd rows are G/B"). Borders are mirrored.
* **`aif_develop_rgb()`** — the WB gain → 3 × 3 matrix → tone-curve chain of
  §12/§13, factored out unchanged.
* **`aif_pack_ycbcr()`** — studio-range BT.601 with **per-pixel luma** (`y0`,
  `y1` from the two developed pixels) and 4:2:2 shared chroma (from their mean,
  scaled by the chroma gain). The atlas format `Cb Y Cr Y` already carries two
  luma samples per pair; the old code wrote the same value to both.

A per-output-row 3-row sliding window (above / mid / below) feeds the demosaic.
`ccnr_still_collect()` already reconstructs RGB from the atlas with per-pixel
luma (`in[2*i+1]`), so no change was needed there. The method is bilinear; a
flat neighbourhood reproduces the per-quad bytes exactly, so neutral regions
and flat patch interiors are bit-for-bit identical to the §12/§13 output — only
pixels within ~1 px of an edge move.

### 14.2 Verification (QEMU `eng-demosaic` on `3e400f9`, build `v10.1.0-26-gf1f0a04e-dirty`, SHA-256 `b0c1ad4d…`)

Reused the chart scene, the seeded Daylight NAND (Fine, 16:9, Standard) and the
`patches.py`/`jdec` harness of §12.3/§13.5 (shell 48371 / HMP 56371).

* **Default byte-identical.** Options off: decoded JPEG RGB hash
  `83bc440d5f1a01ae`, the established §12.3/§13.5 default reference. The
  grayscale path is untouched.
* **Patch table matches §13.5 exactly.** Daylight, `ccnr-atlas-colour=on`
  `ccnr-atlas-tone=on`: the inner-60 % mean of all twelve patches equals the
  §13.5 Daylight/Standard column to the printed level (0.0 difference over all
  36 channels) — red 212/87/93, green 146/222/87, blue 54/0/220, gray
  189/189/189, white 222/222/222, dark 100/100/100, … The flat patch interiors
  are invariant, as predicted. The full-frame RGB hash moves to `af33060b…`
  (from the §13.5 `8bbd223e…`): the only pixels that change are the patch
  edges and the gray-96 background boundaries, which now demosaic per-pixel.
  Neutral patches stay exactly neutral.
* **Luma is now per-pixel.** A RAW-resolution (5504 × 3656, 1:1 with the Bayer
  field) neutral fixture with a vertical sawtooth ramp of 3 counts/row was
  developed on both the new binary and the per-quad baseline (the integ build
  `f1f0a04`). Measuring the row-to-row luma step on a central band by RAW-row
  parity (`respair.py`):

  | build | within-quad step (even row→next) | across-quad step (odd row→next) | ratio |
  |---|---|---|---|
  | per-quad baseline | 0.500 | 6.077 | **0.082** |
  | new per-pixel | 2.905 | 3.041 | **0.955** |

  The baseline pairs output rows on even RAW rows (within-step ≈ 0, across-step
  ≈ 2 × the ramp), i.e. luma at quad resolution; the new build gives every row
  its own luma ≈ the scene's 3 counts/row (within ≈ across). The developed JPEG
  is correspondingly larger (3.28 MB vs 2.16 MB) because the per-row detail
  survives.
* **Agrees with a real ARW through LibRaw.** One of the three supplied
  ILCE-5000 ARWs (`_DSC4895`, a reference file on disk, developed with LibRaw
  0.22 / rawpy 0.28, camera WB, linear) gives the same row-parity ratio ≈ 1
  (central near-flat band 1.09; full frame, edges included, 1.03): a real
  sensor developed by a bilinear demosaic carries per-pixel luma, which the new
  model now reproduces and the per-quad model did not. (Derived numbers only;
  the ARWs are Sony data kept in place.)

### 14.3 Guarded Card CFW (brick-safety)

A guarded Card CFW session (boot/0029) was built with the canonical
`mkcard.py` after rebuilding `a5kresync.so`, `a5k_emunand.ko` and
`a5k_bkreload.ko` with the g++ 4.6 SDK (`~/.cache/a5k-cross-precise`), carrying
the new binary with both colour options on (Daylight). The launcher came up
with the guard UP (`state=UP sub=-`), the guard was still UP before the lever,
lever OFF reached suspended, and the emuNAND SHA-256
(`a1759376…`) was **byte-identical at guard-up, at lever suspension and after
quit**. The capture did not finish saving within the 240 s window under host
load — the known host-load engine race (`RE_ENGINE_OOPS.md`), the same outcome
as the §12.5/§13.8 companion colour/tone guarded run; the non-CFW Daylight
capture on the same binary (§14.2) saved and decoded correctly. The per-pixel
demosaic is host-side develop math and never touches the guarded NAND.

### 14.4 References and open items

Both colour options stay off by default (the default JPEG is byte-identical),
so no existing reference changes. Turning on `ccnr-atlas-colour` now develops
per-pixel; the patch table of §12.3/§13.5 is unchanged (flat interiors are
invariant) but the full-frame colour-path hashes move at edges (§13.5 Daylight
`8bbd223e…` → `af33060b…`). The "a full demosaic" open item of §12.4 and §13.7
is now **done** (bilinear). Remaining open items are unchanged: a
gradient-corrected (Malvar) demosaic if edge colour fidelity is ever needed,
the per-sector `0xF31156A4` roles, the `0xF3115900` block, AWB from colour OPD
zone ratios, and a camera-calibrated fixture scale.

## 15. Native-path colour: opt-in Malvar gradient-corrected demosaic (2026-12-23)

§14 replaced the per-quad colour sampler with a per-pixel **bilinear** demosaic
of the RGGB Bayer field.  Bilinear interpolation of a missing colour ignores the
high-frequency content of the channel that *is* known at that site, so at a
luminance edge the interpolated colours drift apart and the develop chain turns
that drift into visible chroma fringing (false colour).  This section adds, as a
new opt-in, the **Malvar-He-Cutler (2004)** gradient-corrected linear demosaic
("High-Quality Linear Interpolation for Demosaicing of Bayer-Patterned Color
Images"), which corrects each interpolated colour by a fraction of the discrete
Laplacian of the known channel.  The WB → matrix → tone chain (§12/§13) is
unchanged; only the demosaic step changes.  The default stays bilinear, so every
existing reference is unchanged.

### 15.1 What changed

`cxd90014_aif.c`, colour branch of `aif_ccnr_gray_atlas()`:

* **New property `demosaic`** (`-global cxd90014-aif.demosaic=…`): `bilinear`
  (default, = §14) or `malvar`.  Any other value is rejected at realize.  It is
  read only on the colour-develop path; the grayscale path and the default
  colour path are untouched.
* **`aif_demosaic_malvar()`** — the paper's four 5×5 filters, each normalised by
  1/8: green at an R/B site (plus-shaped Laplacian of the site colour); the
  opposite colour at an R/B site (diagonal, distance-2 Laplacian); and the two
  chroma values at a green site (one filter for the horizontal-neighbour colour,
  one for the vertical-neighbour colour).  Absolute row/column parity selects the
  site exactly as `aif_demosaic()` does; columns are mirrored reflect-101.  A
  rolling **5-row** window (rr-2 … rr+2, rows replicated at the frame edges)
  feeds it, versus the 3-row window bilinear uses.
* Because every filter sums to 8, a flat neighbourhood gives each colour the
  known value and every Laplacian term is zero, so **flat interiors and neutral
  regions reproduce the per-quad bytes exactly** — the same invariant bilinear
  has.  A correction term can drive an estimate below zero; the value domain is
  non-negative, so the result is clamped to 0 (bilinear never went negative).
* `aif_develop_rgb()` / `aif_pack_ycbcr()` and `ccnr_still_collect()` are reused
  unchanged.

### 15.2 Verification (QEMU `eng-malvar` on `96c6f93`, build `v10.1.0-30-g96c6f934`, SHA-256 `39952409aebfe6c1…`)

Daylight seeded NAND (WB 02, Standard, Fine, 16:9), the §12.3/§13.5/§14 chart
scene and `patches.py`/`jdec` harness, plus a new sensor-resolution slant
fixture (below).  Guest shell 48381 / HMP 56381.

* **Default byte-identical.**  Options off → decoded JPEG RGB hash
  `83bc440d5f1a01ae`, the established default reference.  The `demosaic`
  property does nothing when colour is off.
* **Bilinear colour path unchanged.**  `ccnr-atlas-colour=on ccnr-atlas-tone=on`
  with the default (bilinear) demosaic reproduced the §14 Daylight full-frame
  hash `af33060b98143d5d` and the §13.5 Daylight/Standard patch table exactly
  (red 212/87/93, green 146/222/87, blue 54/0/220, gray 189/189/189, white
  222/222/222, dark 100/100/100, …).
* **Malvar patch table = §13.5, neutrals exact.**  With `demosaic=malvar` the
  inner-60 % mean of all twelve patches is **identical to the bilinear column to
  the printed level (0.0 difference over all 36 channels)**: flat patch
  interiors are invariant, as predicted, so the §13.5 patch table is unchanged
  and neutral patches stay exactly neutral (gray 189/189/189, white 222/222/222,
  dark 100/100/100, R=G=B).  The full-frame hash moves to `ab7da45d74c3cb35`
  (from the bilinear `af33060b…`): the only pixels that change are within ~2 px
  of a patch/background edge.  Because Malvar leaves the patch table within
  tolerance (exactly 0 here), the default could in principle stay bilinear or
  move to Malvar without touching §13.5; per the task the **default remains
  bilinear**.
* **Less chroma fringing at a slanted edge.**  A **5504 × 3656 (1:1 with the
  Bayer field)** neutral slant fixture — two neutral levels (scene 60/210) split
  by a shallow diagonal boundary (x = 2300 + 0.25·y) so the edge crosses the
  RGGB grid at a fine angle.  Every scene pixel is neutral, so the colour matrix
  (rows sum 1024) develops it to neutral and the **ideal decoded chroma is zero
  everywhere**; any residual chroma is demosaic false colour.  Per pixel,
  `sat = max(R,G,B) − min(R,G,B)` over the whole 5456 × 3064 decoded JPEG:

  | demosaic | mean sat | total sat | max sat | frac sat>8 | coloured px |
  |---|---|---|---|---|---|
  | bilinear | 0.03060 | 511 547 | 59 | 0.0957 % | 56 362 |
  | **Malvar** | **0.02880** | **481 525** | **48** | **0.0902 %** | **53 146** |
  | change | −5.9 % | −5.9 % | **−18.6 %** | −5.7 % | −5.7 % |

  Malvar lowers the mean and total false colour by ~6 %, the **peak edge fringe
  by ~19 % (max sat 59 → 48)**, and colours ~6 % fewer pixels.  Both modes
  develop the two neutral plateaus to exactly R=G=B (130 and 219), confirming the
  fixture developed (not a grayscale fallback) and that neutral stays neutral.
  (A coarse 640 × 480 fixture, nearest-neighbour upscaled ~8.6× to the sensor,
  is *not* a representative edge: it yields hard 1-column steps with flat 8-px
  treads, the worst case for any Laplacian-based correction, where Malvar rings
  slightly worse than bilinear.  The 1:1 fixture is the correct test.)

### 15.3 Guarded Card CFW (brick-safety)


The guarded Card CFW session (boot/0029) was built with the canonical
`mkcard.py` after rebuilding `a5kresync.so` and `a5kinproc.so` with the g++ 4.6
precise SDK (`~/.cache/a5k-cross-precise`) and the emunand modules
(`a5k_emunand.ko`, `a5k_bkreload.ko`), carrying the `eng-malvar` binary with
both colour options on and `demosaic=malvar` (Daylight).  The launcher came up
with the guard UP (`state=UP sub=-`, `dirty=0`), the guard was still UP before
the lever, lever OFF reached suspended, and the emuNAND SHA-256
(`eb8e41f7…`) was **byte-identical at guard-up, at lever suspension and after
quit**.  The CFW capture saved within the window and decoded to the same RGB
hash `ab7da45d…` as the non-CFW Malvar capture (§15.2), with neutrals exact.
The Malvar demosaic is host-side develop math and never touches the guarded
NAND.

### 15.4 References and open items

The default demosaic stays bilinear, so no existing reference changes;
`demosaic=malvar` is opt-in and, on the colour path, changes only pixels within
~2 px of an edge (full-frame Daylight hash `af33060b…` → `ab7da45d…`), leaving
the §12.3/§13.5 patch table invariant.  The "optionally a gradient-corrected
(Malvar) demosaic for edge colour" open item of §14.4 is now **done** (opt-in).
Remaining open items are unchanged: the per-sector `0xF31156A4` roles, the
`0xF3115900` block, AWB from colour OPD zone ratios, a camera-calibrated fixture
scale, a balanced colour ARW for the chart scene, and promotion of the opt-in
colour/tone path (and a demosaic choice) to default.
