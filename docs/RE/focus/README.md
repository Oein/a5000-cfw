# focus — Focus System RE

Maps the a5000 (ILCE-5000) **entire focus system** (AF mode switching, AF area, AF trigger/completion, focus magnification, MF assist/distance, peaking) end-to-end from sensor through engine and OSD to the external control surface, and determines **what route-b (`a5kinproc.so` injected into im.elf) can read/change/trigger**.

Premise: live view/exposure/capture in general are in [sdcom](../sdcom/README.md) and [imaging](../imaging/README.md), the model read gate is in [camera/0002](../camera/0002.%20model-camera-read-gate.md), and the MF focus distance value is already in memory `mf-focus-distance`. This category covers only the **focus-specific mechanisms** (no duplication). The Wi-Fi drop side effect is outside the focus topic → [network/0001](../network/README.md).

## Documents
- [0001. focus-system.md](0001.%20focus-system.md) — Complete map of the focus system (per-feature control ids + engine mechanism + OSD path + route-b verdict).
- [0002. af-data-plane-result-round-trip.md](<0002. af-data-plane-result-round-trip.md>) — **D3.** The AF **data plane**: S1/0x1006→`SystemEventIssuerCamera`→CDAF→engine 0x1301/0x2001→`CameraEventFocusDoneEventCb`→SDCom **0x200E**→`handleFocusDoneEvent`→dataCallback(11); box rects via **0x202E**/sync **0x1029**. Resolves 0001 §4's round trip statically; **corrects the sdcom/0004 dispatch table** (0x200E=FocusDone, 0x200D=Start, 0x2002=STD, 0x202E=AreaInfo). The focus box may be app-rendered (PAS_FocusWindow in viewUnified2).
- [0005. stock-af-illuminator-state.md](<0005. stock-af-illuminator-state.md>) traces the native S15 setting command and the typed lamp-display gate during four stock half-press trials.

## Status Summary (per feature)

| Feature | Control id | Engine mechanism | OSD rendering | route-b verdict |
|---|---|---|---|---|
| AF mode (AF-S/AF-C/DMF/MF) | menu node FocusMode / CVPDM eventId **13** / SDCom param 265 / ChangeAfMf 0x1025 | Contrast AF drive vs manual MF | ACT_IconFocus (engine OSD) | ✅ read+set (W1 group13, real-device PROVEN) |
| AF area (Wide/Zone/Center/FlexSpot) | menu node FocusArea / CVPDM eventId **187** / SDCom param 271·370 | AF window selection | ACT_IconAfWindow_C + ACT_IconAfArea; our OSD draws the same frames | ✅ type read+set (group187), emulator twin incl. Flexible Spot (focus/0004 §13) |
| Flexible spot coordinates | eventId **188** / PARAMID_AF_AREA_POINT_CTRL / SDCom param 317 focusPoint | Coordinates to AF window | Stock positioning screen, opened from our menu | ✅ emulator, same position and Backup as stock (focus/0004 §13.1) |
| Lock-on AF | CVPDM group **29** / Backup `010708B6` (`01` Off, `00` On, `02` Shooting Start) | SA2 tracker | Stock picker and Target screen, opened from our menu | ✅ emulator, settings and Target screen as stock; target start matches after a half press, tracked frame not verified (focus/0004 §14) |
| AF trigger + "focus achieved" | Half-press S1 (0x1F1) / SDCom AutoFocus 0x1006·Cancel 0x1007 / completion events 0x200A·0x200C~F·0x2001 | Contrast AF→lens motor | Green frames and the dot / waves mark; our OSD draws both | ✅ trigger=stock passthrough (by design), state read from `@M00F` group 6 (focus/0004 §13) |
| Focus magnification (focus zoom) | SDCom 0x1032/0x1033/0x1036 / PARAMID_CAM_EXPAND_FOCUS_* | Live YUV digital magnification | **Engine video plane + engine OSD box** | ⚠️ commandable via SDCom, video/box rendered by engine (not our ch53) |
| MF assist | menu node MFAssist / PARAMID_MF_ASSIST_MODE / MSGID_SET_MF_ASSIST_MODE_CMD (non-SDCom) | Automatic focus magnification on ring rotation | Engine | ✅ automatic magnified view matches stock in the emulator; Off checked on the CFW only (focus/0004 §11) |
| MF focus distance value | `model/CAMERA` group 4 `0x10A` (mm), group 88 `0x295` / `0x296` (bar position / state); also im.elf memory +148 | Reported by lens communicator | ACT_BarFocus_MF; our OSD draws the same bar | ✅ emulator, focus/0004 §11 |
| Peaking | **Non-SDCom**. PARAMID_PEAKING_* / Backup level 0x01070352 · color 0x01070360 / menu nodes 54·55 | ObjRenderer→OSAL VDF service (isomorphic to zebra) | **Engine VDF renders edges onto the video plane** | ⚠️ Not possible via SDCom. Backup (persistent) or in-proc OSAL injection (unverified) |
| AF assist light | `PARAMID_AF_LIGHT_AUTO` / Backup `0x0107005C` / menu node 16 | S15 Auto and Off reach LIRO `0x4007`. Positive lamp status is pending. | Typed Ready and On gates read false in stock QEMU trials. | W1 group 16 and guarded cold persistence verified |

Legend: ✅ confirmed/wired on real device/emulator · 🔶 delegated to stock by design · ⚠️ possible but not wired/unverified.

## AF-S search in the engine (2026-12-19, static)

[0003](<0003. af-search-start-and-evaluation-inputs.md>) lists the four gates between a half press and the focus search: the lens AF class, the capability bitmap of block `0x01` (the opening command is block `0x1F`), the lens reply and drive status, and 27 contrast windows read from registers at `0xF3021000`. It ends with a model specification. In the emulator the stock AF-S search now completes and drives the lens to the modelled peak ([fidelity report](../emulator/RE_EMULATOR_FIDELITY.md) 20.13).

## AF-C, focus areas, DMF and AE lock (2026-12-19, static)

[0004](<0004. af-c-focus-areas-dmf-and-ae-lock.md>) gives what the emulator must supply: lens block `0x22` for AF-C, the 27 window rectangles at `0xF3020850..0xF3020914`, the ring byte in block `0x05` `+0x3D`, and the two words that prove an AE lock. AF-C and the focus areas run on stock in the emulator since 2026-12-19 (section 9); The AE lock is proven (section 10), and DMF, direct MF and MF assist match stock (section 11). AEL hold and spot AEL are in section 12.

Stock and guarded CFW showed the same AF-S lock masks on
both 1080p HDMI and LCD in the [paired focus replay](<0004. af-c-focus-areas-dmf-and-ae-lock.md#135-af-s-focus-marks-on-hdmi>).

## Device-only Unconfirmed (key points)

- Real-device confirmation of group187 AF area raw↔label (Wide vs Multi, etc.).
- Flexible spot coordinates (group188) round trip, SDCom param 317 focusPoint coordinate system/range.
- Real-device capture of the FocusDone internal number↔received msgId round trip (0x1301→0x200?).
- Enum/coordinate values for focus magnification/MF assist/peaking, peaking color mapping (beyond yellow↔white=2↔0) via real-device toggle-dump.
- Pre-AF/AF fine-tuning support flag (uc_PreAF_Support) of the E 35mm F1.8.

> Original TSVs and evidence (decompilation excerpts) are in `packages/data/re/` (gitignored). This document contains only behavior, offsets, and ids.
