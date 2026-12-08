# imaging — Live View / Video Pipeline RE

A category that traces the entire path along which one live view (monitoring) frame flows **sensor → capture front end (AIF) → ISP/RC resize → VDF YC pin → VPH ch51 → panel**, from sensor to panel. As input to the long-term "lean stack" (minimize Sony cruft) direction, it judges "how much of imaging can we drive ourselves."

**Key verdict**: video generation (sensor P2S sequence, SA DSP firmware, ISP, RC resize) is tied to Sony proprietary tech and factory calibration, so **reimplementation is unrealistic → preserve**. Display plane composition (VPH), OSD, input, and the control plane (SDCom/Backup) have all their registers/interfaces exposed and are **ours to dominate**. Therefore the lean stack upper bound = "keep the Sony imaging core + remove Sony UI/Android", and the route-b model, which leaves the video plane (ch51) as a read-only spectator and puts only the OSD on top of it, is the only safe one.

Most of the investigation confirmed the path through static RE (av-cam.bin, libObj, vdf_vph_driver.c/vdf_aif.c) + dynamic emulator execution, and **there is no real-hardware verification yet.**

| No. | Title | One-line verdict |
|---|---|---|
| 0001 | [liveview-pipeline-overview](<0001. liveview-pipeline-overview.md>) | Sensor→panel A-to-Z. Driver=av-cam, no sensor ID read-back, two timing clocks (engine 33367µs / panel 60Hz) |
| 0002 | [aif-isp-vdf-path](<0002. aif-isp-vdf-path.md>) | Register details of P2S (sensor), CamCore Pig, RC (ch23→ch26), AIF channels, VDF→VPH. ch51=Y8 1024×516 pitch1152 |
| 0003 | [sdcom-imaging-control](<0003. sdcom-imaging-control.md>) | Control plane: SDCom commands for live view/exposure/AF/capture. YC output is a mode state sequence, not a command |
| 0004 | [lean-stack-feasibility](<0004. lean-stack-feasibility.md>) | Video generation=Sony magic (preserve), display/OSD/input/control=ours to dominate. Keeping av-cam + OSD only is recommended |
| 0005 | [Engine standalone blobs (sabin)](0005.%20engine-firmware-blobs-sabin.md) | Full catalog of 63 SPICA·AVCD·codec blobs, a6400 spica/vcdcodec confirmed |
| 0006 | [video-pipeline kernel modules](<0006. video-pipeline-kernel-modules.md>) | stream/stream2=`/dev/stream*` physical-buffer mmap channel, mcmn_drv=storage media (not video), sabin loader confirmed to be userland av-cam.bin |
| 0007 | [SPICA scaler coefficient blob format](<0007. spica-scaler-coefficient-format.md>) | **Format confirmed, operation open**: sabin tap blobs = raw **15-bit signed** coeffs (bit15 unused, 100%), **100-fold periodic blocks** (luma 240 / chroma 200), container magic `AA0A1391`. "Polyphase FIR" reading *refuted*. Descriptor shows SPICA = **3-stage PRE/MAP/POST pipeline** (`SPC_PRE_`/`SPC_MAP_`/`SPC_POST`), so tap tables feed a non-trivial pipeline (MAP=warp/LUT), not a plain scaler. Next: decode the PRE/MAP/POST section bodies |
| 0008 | [BIONZ SA DSP operation catalog & request interface](<0008. sa-dsp-operation-catalog.md>) | **Engine processing catalog recovered**: all SA-DSP ops (SPICA scale, BFNR/KKNR/LFNR/YKNR noise-reduction, SFTFCS soft-focus, BOKS/BDEX/STAR/TBOX/PreDCV, DUALREC, NFLASH/GOLFSHOT) via `sa_func_<OP>_{acquire,init,start,release}` + uniform `cha_mbx0..3` request (= the live-captured SA mailbox). Pixel math stays in DSP microcode → functional/replay model |
| 0009 | [Engine control plane — AE/shading+WB/AF](<0009. engine-control-plane-ae-awb-af.md>) | **3A control algorithms mapped**: AE (`b1_AutoExpose_Req` + shutter/AGC/iris drive SM), SHD (lens/sensor shading + per-Bayer-channel WB gains `gain_r/g1/g2/b`, per-lens-mount), AF (island-grid contrast + focal-plane PDAF + tracking). ARM-side → Ghidra-tractable; formulas = next decompile pass |
| 0010 | [Engine op blob stage structure (NR/defect/sharpen)](<0010. engine-op-blob-stage-structure.md>) | **Processing algorithms recovered at stage level**: KKNR = PRE+KK1+KK2+KK3+PST (5-stage), defect-detect = ZIT hist→det→unit→Z1C→thin, defect/sharpen/soft-focus/LFNR/tracker stages. Per-stage pixel math = DSP microcode (opaque) → functional/replay |
| 0011 | [av-cam 3A/SPICA recovered formulas (Ghidra)](<0011. avcam-3a-spica-recovered-formulas.md>) | **First formula-level recovery (ARM side)**: lens-shading gain `sat8(interp(lenspos)×base_ch)` + 4×32-pt radial curves (`FUN_4387d9b4`), WB/shading gain-curve lerp `base+(f×(tgt−base))>>4` f∈±16 ×4 Bayer planes (`FUN_4387b468`), engine YC/shading param-block layout (`FUN_4383e830`), SPICA job geometry W·H·2 + engine cmds 0x50/51/52 (`FUN_43a893f6`). Full av-cam Ghidra project (35034 funcs) now reusable for on-demand decompile |

## Cross-References (no duplication)
- Panel ch51⊕ch53 composition itself: [../display/0003](<../display/0003. panel-routing.md>), present: [../display/0002](<../display/0002. present-pipeline.md>)
- SDCom connection/catalog/Get·Shift/safety rules: [../sdcom/](../sdcom/README.md)
- Camera read gates/view mode enum: [../camera/](../camera/README.md)
- Zebra/peaking persistence (Backup prop): [../backup/](../backup/README.md)
- Emulator HW model / RE ledgers (sources): `RE_SENSOR_ISP.md`, `RE_LIVEVIEW_PIPELINE.md`, `RE_LIVEVIEW_IMAGE.md`, `RE_LIVEVIEW_REQUEST.md`, `RE_DISPLAY_SCANOUT.md`, `RE_SA_DSP.md`, `RE_STILL_CAPTURE.md`, `HARDWARE.md` in `packages/emulator/docs/`

## Confidence Notation
`observed` (observed on real hardware) · `derived` (derived statically from binaries) · `inferred` (presumed / path confirmed by emulator execution). This category is mainly derived+inferred, and real-hardware verification is incomplete.
