# shooting — Shooting control (drive/release · quality/look/WB)

> **End-to-end mapping of the a5000's shooting features**: how they work, and what the route-b injected UI can set.
> The scope of this category extends through capture (file writing). Playback/gallery/RAW thumbnail decode belong to the **playback category** (handled separately).

## Reports

| # | Title | Status | Gist |
|---|---|---|---|
| 0001 | [drive-and-release](<0001. drive-and-release.md>) | derived+observed | Control ids and release sequence for single / burst (rate, buffer) / self-timer / bracketing (continuous, WB, DRO) |
| 0002 | [looks-quality-wb](<0002. looks-quality-wb.md>) | derived+observed | RAW/JPEG/size/aspect, Creative Style, Picture Effect, DRO/Auto HDR, color space and white balance. Stock and Card CFW All Info hide saturation for Black & White and Sepia. Stock QEMU traces Long Exposure NR Off and On through the native SNR phase. |
| 0003 | [engine-side-apply-issueevent-chain](<0003. engine-side-apply-issueevent-chain.md>) | **D3 mechanism** | Receiver side: every issuer → `SysParamList` → `issueEvent` → `Event` → `s_postEventFunc` into `model/SCALAR_CAMERA`(2) / `SCALAR_STILL_REC`(3); per-setting model+event table; all shooting params volatile → brick-0 |
| 0004 | [shots-remaining-and-flash-mark](<0004. shots-remaining-and-flash-mark.md>) | **verified in the emulator** | Shots left and the flash mark come from `model/STILL_REC` selectors 7 and 40 to 43; the CFW shows both |
| 0005 | [sweep-panorama-screen](<0005. sweep-panorama-screen.md>) | **screen verified in the emulator** | Where the stock panorama screen gets its direction, size and sweep progress; the CFW draws the same and the wheel turns the direction. All eight size and direction pairs gave matching stock and guarded CFW pixels across the grayscale and RGB fixtures. Card CFW and the guarded replacement also hand genuine panoramas into native Scroll. |
| 0006 | [shutter-step-and-notify-path](<0006. shutter-step-and-notify-path.md>) | **static and live checks** | Wheel steps in M, batching and the shutter notice (`0x2014` → `0x31008531`). The slot-A strobe restores timely notices in the stock emulator trace. |

The current Card CFW and stock both retained Wide and Left after a cold boot. The guarded replay verified the visible pickers and retained its NAND digest. [Paired S05/S06 recall](<0005. sweep-panorama-screen.md#current-release-panorama-size-and-direction-cold-recall>)

## Key conclusions (route-b perspective)

- **Most shooting control is settable via SDCom `CameraSetParameters` (0x1003) parameters** (ids 256~388) — a volatile RAM path, so brick-safe.
- **The few without a value table (enum)** (aperture, shutter) can only be driven by Shift commands. Custom WB, self-timer, and bracket release use dedicated CameraEx messages.
- **All engine mechanisms are Sony-proprietary**: av-cam owns RAW development/demosaic/JPEG encoding, the MPR subsystem owns DCF file objects/burst groups, and OBJEFFECT owns the picture-effect ("Artfilter") pipeline. We **only select enums/parameters and cannot reproduce the looks themselves**.
- **The Picture Effect / Creative Look look tables cannot be reproduced** (same as the ZV-E10 Astra limit) — however, the a5000's Creative **Style** (Vivid/Portrait etc.) and DRO/HDR/color space are **stock engine param selections**, so "instruct stock" works 100%. This means we cannot create our own looks, not that we cannot turn on the stock looks.

Related: [../sdcom/](../sdcom/README.md), [../imaging/](../imaging/README.md), [../backup/](../backup/README.md)
