# RE_SCENE_MODE_STILLS — why a still in Portrait never finished, and every shooting mode after the fix

Date: 2026-12-20. Stock firmware 1.10, QEMU `sony-a5000`, deterministic mode (`A5K_DET=1`), kit lens, no camera.
Marks: **[O]** observed, **[D]** derived from the firmware's register values or from model code, **[I]** inferred, **[H]** guess in the model.

> **Status: merged on 2026-12-20**, on by default. The three open points that held it back are settled in section 6. Two of them were real
> faults in the model, and both are fixed. "Final build" below is the tree with this change (`qemu.st2`, sha256 `e9ad987a…`). Build `s4` is the
> patch as it was before the review.

## 0. Answer

The cause is the **single drive**, not the scene, the 30 s shutter speed or the face path.

1. In continuous drive the RC group streams the developed picture straight into the VFX and SPICA groups. In single drive the firmware
   sends it through one more unit, the CCNR filter ("APL", `0xF3850000`), in about 113 narrow strips. Each strip ends with IRQ 74. [O]
2. In the default machine nothing answered the APL start, so IRQ 74 never came and the firmware waited at the first strip. The existing
   model of this path was an option (`-M ccnr-gray=on`), off by default, and it needed a scene file. [O, D]
3. Switching the option on did not help either. The model compared the stream slots and the preview address with fixed numbers from
   earlier runs, and the firmware takes both from allocators. In this fixture they were different. [O]
4. The two multi-frame scenes (Hand-held Twilight, Anti Motion Blur) use a frame of another size and address, which the model refused. [O]

Portrait always uses single drive, so it always hit this. P hits it as soon as the drive is set to Single. Sports uses continuous
drive and worked. After the change stills are saved in all 15 modes tried (section 4).

## 1. Separating the suspects

Fixture of the lead's stock walk (RAW+JPEG, 16:9, 17M, two files on the card), binary `qemu.mg11` = commit `57dd575`. Guest time is
counted from the key press. All rows [O].

| Run | Changed against the row above | Saved? |
|---|---|---|
| P, continuous drive, 1" shown | — | Yes, two pairs, 2.7–2.8 s |
| P, **single drive**, same shutter and ISO | drive only | **No**, 61 s. Second run of the same, with `ccnr-gray=on` and a scene: no, 120 s |
| Portrait, single drive, 30" shown | mode | No, 60 s |
| Hand-held Twilight | mode | No, 61 s |
| Landscape, Portrait, Macro with 30" shown, **patched** | binary | Yes, 2.2–2.3 s |

- The last row rules out the shutter speed: with 30" shown the still is on the card after 2.3 s. The model ends an exposure at the next
  frames and does not wait for the programmed time. [O]
- No detector was active and the scene was blank, so the face path did not run in these tests. [D]

## 2. What the firmware does

Bus trace of the AIF groups (`cxd_aif_start`, `cxd_aif_done`). Control bits 19:16 are the stream slot, bus address `0x60000000` is the
on-chip stream buffer.

| Step | Continuous | Single |
|---|---|---|
| CamCore `0xF3102000` ch4 to RC `0xF3891000` ch0 | 4 strips, up to 1932 pixels wide | 3 strips, up to 2128 pixels wide |
| RC output | ch3, a stream slot that VFX ch0 reads | ch1, a whole frame in DRAM |
| Then | — | RC ch2 → ch3 copies 144-byte columns to on-chip RAM `0xC01D8000` |
| APL `0xF3850500` = 1 | not used | reads on-chip RAM, writes a slot that VFX ch0 reads |
| VFX `0xF3800000` | ch3 to SPICA, ch4 to the preview resize | same, 24 to 72 pixels per strip |
| End of a strip | AIF interrupts | AIF interrupts and IRQ 74 (`0xF3850610`) |

Values that the old model had fixed and that change from shot to shot [O]:

| Value | Fixed in the model | Seen here |
|---|---|---|
| Slots VFX ch0 / ch3 / ch4, SPICA ch0 / ch1 | (0 or 1) / 2 / 4, 2 / 3 | 0 / 1 / 3, 1 / 2 |
| Preview buffer | `0x1DC00000` | `0x1D400000` |
| Frame in DRAM | `0x14800000`, 10,912 bytes per row | also `0x17000000`, 11,136 bytes per row (multi-frame scenes) |

Continuous drive shows the same allocator: its first picture used slots 1 to 5 and the second one 0 to 4. [O] So a slot number has no
meaning of its own. Only "writer and reader name the same slot" links two channels. [D]

The multi-frame scenes save one JPEG and no ARW. The panel shows FINE instead of RAW+J in both. Each still runs the strip path twice: once over
3632 rows back into the DRAM frame, and once over 3064 rows to SPICA and the preview. Between them CamCore reads further half-size RAW frames
and the RC writes them as 128-byte tiles. [O] The tiles are not filled by the model.

## 3. The change

Files: `hw/dma/cxd90014_aif.c` and `hw/arm/sony_a5000.c` in the QEMU overlay, about 240 lines shorter than before. The lens fix of section 6.1
is in `hw/misc/cxd90014_lens.c`.

- **The path is on by default.** `-M ccnr-gray=off` brings the old behaviour back. A scene file is no longer needed: the frame is made from
  whatever the RAW buffer holds. Without a scene that is blank, and the JPEG is the usual synthetic test picture.
- **One transport instead of three.** The APL, the VFX outputs and their readers are joined by slot number, strip width and row count. The readers are
  SPICA and the two resize units. RAW+JPEG, RAW only, framing capture and multi-frame scenes all go through the same code.
- **Geometry from the registers.** The frame address and pitch, the resize steps and the preview address are read from the programmed jobs.
- **All parts of a strip end together**, 50 µs after the last part was armed [H]. Before, each group ended on its own 2 ms timer, with a
  special case for the strip at x = 5336.
- **Any part may come last.** The strip starts when the last of its parts is armed: RC copy, VFX, its readers or the APL itself. In `s4` the two
  resize units did not trigger the check (section 6.1).
- **Continuous drive is left alone.** Its first strip has the size of an APL strip. The model tells them apart by the RC stream that feeds the same slot.

Still guesses, as before: the completion bit (bit 0 of `0xF3850610`), neutral chroma, no filtering in APL and VFX, centred crops. [H]

## 4. Every shooting mode

Patched binary, stock firmware, fixture as in section 1. "Time" is guest time from the press until the first new file was listed. The card was
polled every 2 to 3 s of guest time, so it is an upper bound. Every file was copied from the card image after `sync` and decoded: JPEG with FFmpeg,
ARW with LibRaw including its two embedded previews. All decoded without an error.

| Mode | Drive | Stills | Saved | Time | Files per still |
|---|---|---|---|---|---|
| P | continuous | 1 | 1 | 2.7 s | 2 JPEG + 2 ARW |
| P | single | 40 | 39 (section 5) | 2.0–2.3 s | JPEG + ARW |
| A | single / continuous | 1 / 1 | 2 | 2.2 / 2.8 s | 1 / 2 pairs |
| S | single / continuous | 1 / 1 | 2 | 2.0 / 2.7 s | 1 / 2 pairs |
| M | single / continuous | 1 / 1 | 2 | 2.0 / 2.8 s | 1 / 2 pairs |
| Intelligent Auto | single / continuous | 1 / 3 | 4 | 2.3 / 2.7–2.9 s | 1 / 2 pairs |
| Superior Auto | single / continuous | 1 / 1 | 2 | 2.3 / 2.8 s | 1 / 2 pairs |
| Portrait | single (scene) | 3 | 3 | 2.2–2.3 s | JPEG + ARW |
| Sports | continuous (scene) | 2 | 2 | 2.8 s | 2 pairs |
| Macro | single (scene) | 3 | 3 | 2.2–2.3 s | JPEG + ARW |
| Landscape | single (scene) | 3 | 3 | 2.3 s | JPEG + ARW |
| Sunset | single (scene) | 2 | 2 | 2.2–2.3 s | JPEG + ARW |
| Night View | single (scene) | 4 | 4 | 2.3 s | JPEG + ARW |
| Hand-held Twilight | multi-frame | 5 | 5 | 5.5–6.6 s | 1 JPEG |
| Night Portrait | single (scene) | 3 | 3 | 2.2–2.3 s | JPEG + ARW |
| Anti Motion Blur | multi-frame | 5 | 5 | 5.5–6.6 s | 1 JPEG |

Counts are for build `s3`. The lost still is explained in section 6.1. `s4` saved every ordinary still in all 15 modes. The final build was tried in 14 of them (not Sunset: the
mode selection missed it) and saved all, section 5.

Failures on the way [O]:

| Build | Run | Result |
|---|---|---|
| slots only (`s1`) | P single | Not saved. The first strip ended, the second did not: fixed preview address |
| one transport (`s2`) | Hand-held Twilight as the first still after a boot | Not saved ("Processing…" stays). It saved once when ordinary stills came before it |
| one transport (`s2`) | Anti Motion Blur after Hand-held Twilight | Not saved, stopped after the first strip pass |
| `s3` | see the table, and the long series in section 5 | One still of 40 not saved |

## 5. Nothing else changed

| Check | Result |
|---|---|
| P continuous, unpatched against patched | Same JPEG pixels, same RAW data, same two previews, same time (2.7 s). Four files each [O] |
| P single against P continuous | Same pixels [O] |
| Framing capture with the face detector (`RE` imaging/0017, menu item S28) | `s3`, 4 releases with the detector: each saved two JPEGs, and none of the waits expired [O]. Not repeated on the final build |
| RAW only and other picture sizes | `s4`: RAW only, Fine only, 3:2 and a small size all saved and decoded [O]. Not repeated on the final build |
| Stock regression (`a5k_regress.sh -n 1 -c`) | Final build, one run: 0 failed checks, 331 s, host load 5 to 10. `mg12` and `s4` the same day: 0 failed checks, 328 and 325 s [O] |
| Repeated stills | Final build: P single 40 of 40 saved, 80 files decoded. One still in each of 14 modes, all saved, 42 files decoded. Night Portrait and Anti Motion Blur in turn, 17 of 17 saved (stopped after 8 of 15 planned rounds), 28 files decoded. No decode error and no strip time-out in any of them [O] |

## 6. The three open points

### 6.1 Lost stills: two faults

**A strip that nobody started (in the patch, fixed).** The parts of a strip are armed by two guest tasks. Nearly always the APL start comes last. Sometimes
the resize unit comes last, and then the strip never started, although every part was ready [O]:

| | Normal | Failing shot |
|---|---|---|
| Order | VFX, resize unit, APL | VFX, APL, resize unit |
| Result | Strip runs 50 µs later | Nothing for 100 ms, then "still strip never came" |
| Seen | 1,276 strips in that run | 1 |

The board code links each group to the SPICA group, which runs the strips. QEMU stores a link to a device that is not realized yet as NULL, without
an error, and the resize units are set up before SPICA. So their arming did not trigger the check. Now SPICA sets it.

A test without a guest arms one strip in all 24 orders through `qtest`. `s4` lost the strip in 6 of 24, always with the resize unit last. The final
build ran it in 24 of 24. [O]

In a multi-frame scene the firmware repeated the pass after about 20 s and saved late (24 s instead of 6 s). [O]

**An exposure that the engine cancelled (older fault in the lens model, fixed).** A release that met the lens's periodic answer broke the lens link, and the
engine dropped the picture. See `RE_LENS_EMOUNT.md` section 16. In five series on the patched builds, about one Anti Motion Blur still in four after a Night Portrait still was lost. The engine log shows this cause for
two of them [O]; for the others it is [I].

**Still 14 of the old series.** Its strips never started, and later the panel showed the "check the lens" dialog. That fits the lens fault and not the strip
fault. The engine log of that run was not kept, so this is [I].

### 6.2 Two failed checks in one regression run

Host load, not the patch. In that run the load went from 3.2 to 20.8 and every step was slow. Builds without the patch had failed the same two checks before. With a
load of 3 to 10, `mg12`, `s4` and the final build passed all checks (section 5). A run with artificial load was prepared but not done, so the link to the load
is [I].

### 6.3 White block in the live view

Not the patch. The block is the test picture `centre.pgm`, which the arguments of the stock walk load with `lv-source`. With that argument both `mg12` and `s4` show
it, without it neither does. [O]

### 6.4 Not tested

- Sweep Panorama and Movie stills.
- A real scene on the final build. The stills above are the blank or synthetic test picture. Portrait with a detected face, and the soft skin step it may
  start, was not run.
- The flash.
- The combined picture of the multi-frame scenes is not computed, so only "one valid file is saved" is shown.
- The real exposure time is not modelled. A 30" still ends as fast as a short one.
- The time of a real strip and the real completion bit are unknown. The real camera was not used.

## 7. Repeat it

Scripts and logs are in `packages/emulator/state/recovery/emu-track/still2/` (not in git), older ones in `scnstill/`.

| Script | Use |
|---|---|
| `battery.sh QEMU TAG` | regression, 40 stills in P single, 15 modes, 15 rounds Night Portrait + Anti Motion Blur; decodes every file |
| `striporder.py QEMU` | one strip in all 24 arming orders, without a guest (`K` = kernel image) |
| `late2.sh QEMU LOG` | the Anti Motion Blur series with the AIF and lens trace |
| `order.py QLOG` | counts the arming orders and the lens overlaps in such a trace |

`nav.py` selects a mode by comparing the dial picture with a reference. A fixed number of key presses sometimes missed.

## 8. Guarded CFW on the final still build

The single-drive fix was checked from the release CFW with the `qemu.st2` emulator.
The camera's center-key mode grid selected all 15 ordinary still modes, and the
dial Backup value was read after each change. The CFW drive picker selected
Single in P and the mode carried it through P/A/S/M and both autos. The
mode-specific drive defaults applied in the scenes. The test used the synthetic
picture and the card fixture's RAW+JPEG configuration.

| Modes | New files reported by guest |
|---|---|
| P, A, S, M, Intelligent Auto, Superior Auto | One JPEG and one ARW each |
| Portrait, Landscape, Macro, Night Portrait, Night View, Sunset | One JPEG and one ARW each |
| Sports Action | Two JPEG/ARW pairs from one held press |
| Anti Motion Blur, Hand-held Twilight | One JPEG each |

The CFW gallery showed 19 entries (16 new stills, two seeded stills and one
seeded clip). The selected newest entry, `100-6504`, matched the Sunset shot.
The launcher reported guard UP and re-sync complete before capture. The base
NAND SHA-256 matched at guard-up, suspension and after QEMU quit. The offline
FAT32 audit found 16 new JPEGs and 14 new ARWs. All JPEGs decoded without
errors at 5456 × 3064, and all ARWs unpacked successfully at 5504 × 3656 with
both embedded JPEG previews decoding without errors. These final file sizes
and counts came from the offline card, after the guest flushed it.

The stock and CFW fixtures were on separate monitor and shell ports. On the
CFW fixture the initial image-database dialogs reported ready flag 6, which
the local walk's readiness script does not recognize. The two visible dialogs
were confirmed, after which the flag changed to 2 and the launcher continued.

### Movie standby

All four Movie exposure modes (P, A, S and M) showed the stock warning that
stills cannot be taken in Movie mode. This was observed on both the CFW and
stock with the same 900 ms full shutter press. No new JPG or ARW appeared
during 20 seconds of polling per mode. The offline stock filesystem also
contained only its original two JPEG/ARW pairs. On the CFW, the Shoot Mode
row in the menu was used to reopen the grid in Movie standby. Each warning
had to be acknowledged before returning to the menu.

### Wide upward Sweep Panorama

A separate run used the same release payload and `qemu.st2`, with the
existing vertical motion fixture (a −22 step). The CFW mode grid and menu
selected Sweep Panorama, Wide and Up. Backup values confirmed dial
`0x0F`, size `0x01` and direction `0x02`. The sweep advanced through
58 Apollo frames and the vertical stitch produced its intermediate buffer.
Over approximately three minutes of observation, the JPEG model kept
encoding strip type `0x19` at the same output address without issuing the
final `0x1A` JPEG. No new still was found in the offline card audit.

The VM remained running after the power-off lever and 40 polls at 1.5-second
intervals. It was then stopped through the QEMU monitor. The guard-up,
pre-quit and post-quit base NAND SHA-256 values matched. The pre-quit hash
was taken after the suspend timeout.

A stock twin used the same `qemu.st2` binary, identical emulator arguments,
the same NAND seed and an independently provisioned card with matching seed
media. Stock selected the same size and direction and accepted the same
shutter input. It also stitched 58 Apollo frames, then repeatedly encoded one
64 × 2160 strip at the same output address. The final JPEG command did not
appear within the 180-second observation window. The stall therefore
reproduces without the CFW in this configuration. Stock also stayed running
through the power-off timeout and was stopped through the monitor. Both
offline card audits contained only the two seeded JPEG/ARW pairs, with
matching content hashes. Its register-level cause was not investigated here.

Local evidence is under `packages/emulator/state/recovery/cfw-stills-validation/`
with the `CFWST1` and `CFWST-PANO` prefixes. Screen captures and the still-mode
driver are in the sibling `part2c-menu-walk/` directory.

On pinned `567fceb`, the same Wide/Up fixture saved a 5536 × 2160 JPEG on
both stock and guarded CFW and reached native suspension. The decoded RGB
matched and the guarded NAND hash stayed constant. [Cause and fixed trial](RE_INTERMITTENT_FAULTS.md#wideup-follow-up-on-pinned-qemu-893ee48)
