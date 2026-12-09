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
| 0011 | [av-cam 3A/SPICA recovered formulas (Ghidra)](<0011. avcam-3a-spica-recovered-formulas.md>) | **Formula-level recovery (ARM side)**: lens-shading gain + radial curves (`FUN_4387d9b4`), WB/shading gain-curve lerp (`FUN_4387b468`), **lens-mount shading** `base×mount(6/7/9)×0.9×2^e` (`0x4387abc8`), YC/shading param-block layout (`FUN_4383e830`), **DCV core `FUN_43825b1c`** (2×2 Q14 tilt + mini-float log-domain gain), SPICA job geometry (`FUN_43a893f6`). Full av-cam Ghidra project (35034 funcs) reusable |
| 0012 | [Still-capture geometric processing pipeline](<0012. capture-geometric-processing-pipeline.md>) | **Capture geometric path recovered**: `Capture::rcct_*` descriptor marshallers (DistCorrection H/V, Resize, Fill, Copy — ImageParam→interleaved word/halfword grid descriptor) + `prc_start` 5-stage staged-buffer layout (raw→dist-H→dist-V→resize→out, offsets B+0x96000/0xBB800/0xC6C00/0xCA800). Grid params exposed; resample kernel engine-side |

## Processing-algorithm fidelity ledger (the "all algorithms" axis)
Honest status of every recovered processing algorithm, by fidelity tier:

> **Live-verified against the running emulator (2026-12-09):** `SHD::CalcRateBase` (§3.1), `CalcLensShdGainAdj`
> (§1) and `job_LensMountSHD_GainCalc` (§2.1) were caught executing with the recovered signatures/callers via
> `a5ktrace fn=` probes (gain representation confirmed Q12, unity `0x1000`); `0011` §3.2. Cadence facts also
> established: SHD/WB run every live-view frame, **DCV & NR `CalcParam` run only on still-capture** (`0011`
> §6.2), and `CalcLensShdGainToy` (§2, WB-curve) is event-driven. So "live-verified" below means observed in
> the executing firmware, not only statically recovered.

| tier | meaning | algorithms |
|---|---|---|
| **A — executable & tested** | runnable C, headless self-test, bit-stable | round-div, interpolation, lens-shading gain, WB gain-curve + rate-base saturation, DCV mini-float decode, DCV 2×2 tilt, lens-mount shading scale, **AE least-squares exposure step** (`packages/emulator/tools/sa_procmodel`, 37/37) |
| **B — formula recovered** | exact ARM math documented, not yet wrapped in the test harness | DCV core full control flow (0011 §6), **`DCV::job_YC_CalcParam` = `FUN_43827924` 20-section develop-param dispatcher (driver `FUN_437be460`) — RECOVERED END-TO-END (0011 §6.2): all sections categorised by role — compute (§0/0xb tier-A core `FUN_43825b1c`, §2 sharpness/PSF taps, §3 iris→deconvolution `out_k = round((B_k0+B_k1)/(iVar3·cal_target[plane] − cal_region_sum))`, §4 Q14 per-tap gain, §5 ISO param-fill, §6 sensor override), distribute/aggregate (§1→`+0x144`, §7→`+0x190`), EXIF-MakerNote persist (§9 + §4-companion, tag 0x9405), per-shot read (§0xc/0xd/0xf); dataflow connected, residual = runtime cal tables only** (reached via call-graph, not the PIC string base), **`Camera::YC::CLinearInterp::Calc` = fixed-point linear interp `out = base + round(slope·(neighbor−base)/denom)`, m_InterpMode fwd/rev/passthrough, templated u16/u8/s16 (0011 §7; pins `FUN_4355c620` = signed-divide primitive)**, WB per-Bayer gains (0011 §2/3.1), SHD param-block assembly, lens-mount 64-pt Q14 curve, **NR core — `FUN_4383a060` = `NR::job_YC_CalcParam` — RECOVERED END-TO-END (0011 §6.3): ISO index `e8` (mode-selected) → 3-level tier by two cal thresholds `tier = e8<cal[0xc58]?2:e8<cal[0xc56]?1:0`, then fan-out to ~15 per-section calculators, each = {gate predicate `FUN_438356dc` (on/off by mode/submode/cal-threshold) → fill: mode-indexed cal copy `FUN_43838088` OR AgcCont cal-curve interp via §7 `CLinearInterp` `FUN_438386c0`}, then `FUN_43ad55xx` serialise; residual = runtime cal tables only** (cal *values* runtime-loaded, shared by all modules), libclema geohash-grid clustering (binaries/0005, fully re-implementable) |
| **C — structure / descriptor only** | request/descriptor layout + stage order known; the transform runs in the engine | SA-DSP op catalog (0008), op-blob stage structure (0010), capture geometric pipeline + grid descriptors (0012), SPICA 3-stage PRE/MAP/POST (0007) |
| **D — opaque (replay/functional only)** | per-pixel microcode, no closed form | SPICA tap kernels, NR (BFNR/KKNR/LFNR/YKNR), soft-focus, distortion/resize resamplers, DUALREC, **gamma/tone curve** (no av-cam ARM formula — the curve is a runtime table set via SDCom `SetExtendedGammaTable 0x103E` and applied in DSP microcode; the only gamma/tone strings in av-cam are unrelated keystone/VDF), **demosaic** (= `StartSA_Bayer`, a SA-DSP engine op; no ARM closed form, 0011 §7) — model by request→replay (M2/M5) |
| **open** | located but not extracted | **None of the five 3A `CalcParam` cores remain open** — NR, the last one, is now recovered statically (module cluster `0x43837fd4–`, handler `FUN_4383a060`; the "no module symbol / needs a runtime trace" belief was wrong — NR *does* carry `NR::` log symbols at a lower log level, found by forward-resolving all 3074 `FUN_43894848` sites). Residual = the **runtime-loaded calibration-curve values** (all-zero in ROM, delivered via `GetNr`/`NR::GetBaseData`), shared by every module — a runtime capture, not a code-extraction, task. *(Earlier recovered: DCV dispatcher+leaves+kernels tier A incl. `ipol2psf_coef` clamp + input sources ctx+0x2F4/0x30C/0x378; YAP IsoCont = Q14 3-curve product ± bias, tier B; ZDL = nearest-match + LUT `FUN_43a67a0e`, tier B; AE gain step tier A — 0009/0011 §6.1.)* |

The lean-stack verdict (0004) stands: tiers C/D = Sony imaging core (preserve); tiers A/B
are the parts fully ours to reproduce. The 1:1 emulator reproduces A/B exactly and C/D by
request-replay; bit-exact D parity needs real-device captures (M5, hardware).

## Cross-References (no duplication)
- Panel ch51⊕ch53 composition itself: [../display/0003](<../display/0003. panel-routing.md>), present: [../display/0002](<../display/0002. present-pipeline.md>)
- SDCom connection/catalog/Get·Shift/safety rules: [../sdcom/](../sdcom/README.md)
- Camera read gates/view mode enum: [../camera/](../camera/README.md)
- Zebra/peaking persistence (Backup prop): [../backup/](../backup/README.md)
- Emulator HW model / RE ledgers (sources): `RE_SENSOR_ISP.md`, `RE_LIVEVIEW_PIPELINE.md`, `RE_LIVEVIEW_IMAGE.md`, `RE_LIVEVIEW_REQUEST.md`, `RE_DISPLAY_SCANOUT.md`, `RE_SA_DSP.md`, `RE_STILL_CAPTURE.md`, `HARDWARE.md` in `packages/emulator/docs/`

## Confidence Notation
`observed` (observed on real hardware) · `derived` (derived statically from binaries) · `inferred` (presumed / path confirmed by emulator execution). This category is mainly derived+inferred, and real-hardware verification is incomplete.
