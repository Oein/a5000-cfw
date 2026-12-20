# RE_SCENE_MODE_STILLS — why a still in Portrait never finished, and every shooting mode after the fix

Date: 2026-12-20. Stock firmware 1.10, QEMU `sony-a5000`, deterministic mode (`A5K_DET=1`), kit lens, no camera.
Marks: **[O]** observed, **[D]** derived from the firmware's register values or from model code, **[I]** inferred, **[H]** guess in the model.

> **Status: not merged.** The work was stopped before its last checks. The patch applies to `c072f42`, but it is not in the overlay. Two
> things must be settled first: one regression run ended with two failed checks, and one of 40 stills in the long series was not saved
> (section 5). Numbers come from the builds `s3` and `s4` as named.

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
drive and worked. After the change one still is saved in all 15 modes tried (section 4).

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

Patch: `packages/emulator/state/recovery/emu-track/scene-stills.patch` (`cxd90014_aif.c`, `sony_a5000.c`; about 240 lines shorter than before).

- **The path is on by default.** `-M ccnr-gray=off` brings the old behaviour back. A scene file is no longer needed: the frame is made from
  whatever the RAW buffer holds. Without a scene that is blank, and the JPEG is the usual synthetic test picture.
- **One transport instead of three.** The APL, the VFX outputs and their readers are joined by slot number, strip width and row count. The readers are
  SPICA and the two resize units. RAW+JPEG, RAW only, framing capture and multi-frame scenes all go through the same code.
- **Geometry from the registers.** The frame address and pitch, the resize steps and the preview address are read from the programmed jobs.
- **All parts of a strip end together**, 50 µs after the last part was armed [H]. Before, each group ended on its own 2 ms timer, with a
  special case for the strip at x = 5336.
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

Counts are for build `s3`, the final model at that time. A later build `s4` was checked with P, Portrait, both multi-frame scenes and P continuous: all saved.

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
| Framing capture with the face detector (`RE` imaging/0017, menu item S28) | `s3`, 4 releases with the detector: each saved two JPEGs, and none of the waits expired [O] |
| RAW only and other picture sizes | `s4`: RAW only, Fine only, 3:2 and a small size all saved and decoded [O] |
| Stock regression (`a5k_regress.sh -n 1 -c`) | `s4`, one run: boot, keys, wake, USB, SD, capture and playback passed. **Two checks failed:** the power-save time could not be read from Backup (238 s), and the shell was dead at the end (568 s). Not analysed. It is open whether the patch is the cause [O] |
| Repeated stills in one session | `s3`, P single: 25 of 25 in one session. In another session 13 of 14: number 14 was not on the card after 60 s of guest time. Not analysed [O] |

## 6. Not tested, and open points

- Sweep Panorama and Movie stills were out of scope.
- The scene was blank or synthetic. Portrait with a detected face, and the soft skin step it may start, was not run.
- The flash was not raised in Night Portrait or the auto modes.
- The combined picture of the multi-frame scenes is not computed. The saved JPEG is the model's test picture, so only "one valid file is saved"
  is shown, not the combining.
- The real exposure time is not modelled. A 30" still ends as fast as a short one.
- The time of a real strip and the real completion bit are unknown.
- The lost still and the two failed regression checks of section 5.
- A white block was seen in the live view of `s4` that older captures do not have. Whether the unpatched build shows it too was not checked.

## 7. Repeat it

Scripts and logs are in `packages/emulator/state/recovery/emu-track/scnstill/` (not in git): `up.sh` boots the fixture on ports 58020/58021,
`st.py` sends keys and takes a still (`shot=NAME`), `modes.sh` lists the keys for all modes, `job.sh` runs them and decodes the files, `ev/*.log`
holds the results. A key press of 350 ms is sometimes missed in the dial, so check the mode icon in the screenshot before counting a run.
