# RE Documentation Index (Sony a5000 / ILCE-5000 route-b)

## Project RE Status
The goal is to replace the a5000's stock UI with a better custom UI while preserving every function, and the reverse engineering for this has **virtually finished identifying the interfaces through static analysis**. The screen is organized as im.elf's Rigel Window Server (compositing) / VDF (video planes), camera control as SDCom (queue 0x1540432), input as evdev + ABT, and persistent settings as `/setting/Backup.bin` (the 173 menu-write entries of subsystem 0x107 are the safe set). SDCom Get/Shift, the keymap, dial direction, six native setting propIds, the route-b injected menu, and the present solution have been verified on the device/emulator. Still unconfirmed are D2A acquisition by a standalone process, the codes of some keys (trash/Fn/DISP), native transmission of all ABT keys, event id round trips, and so on. All reports describe only behavior and offsets so that they can be made public, and raw dumps, captures, and Sony-derived tables are kept in `packages/data/re/` (gitignored). The top constraint is **zero brick risk** (no flash writes, RAM tmpfs execution, the volatile SDCom path, preserving the recovery invariant).

Confidence notation: `observed` (observed on the device) · `derived` (statically derived from binaries) · `inferred` (estimated).

## Categories

| Category | One-line status | Notes |
|---|---|---|
| [binaries](binaries/README.md) | **Whole-firmware binary RE (0001)**: 645 ELF / 119,410 exported funcs across 4 partitions (nflasha3 av-cam · 7 base · 15 Sony middleware · 16 Android). Symbols C++-mangled → **full API (name+args) recovered firmware-wide** (`nm -D \| c++filt`, dumps in packages/data/re/api). Process/daemon map + subsystem namespaces | API surface=complete for all; per-function behavior=decompile, av-cam piloted (imaging/0011). Upstream libs (boost/icu/v8/skia/crypto) identified-not-rederived |
| [display](display/README.md) | GPU compositing, present, panel routing, Rigel client, OSD submission paths, cached mapping, GPU handoff (0007), metering/display aids (0008), **simultaneous HDMI+LCD (0009)** | Stock OSD=GLES2; metering=CVPDM g22/SDCom 270, grid/histogram/DISP are ch53, no electronic level; **simultaneous HDMI+LCD=HW capable, SW policy (possible conditional on keeping route-b reversible)** |
| [imaging](imaging/README.md) | Live-view pipeline (AIF/ISP/RC/VDF/VPH) · control plane · lean stack · engine blobs (0005: AA0A1391 container decoded) · video kernel modules (0006) · SPICA format (0007) · **SA-DSP op catalog + microcode-vs-coeff evidence (0008)** · **3A map (0009)** · **op blob stage structure (0010)** · **⭐ av-cam ARM 3A/SPICA formulas recovered via Ghidra (0011)** | Image generation=preserved from Sony; algorithm recovery toward 1:1 (AI_DOCS/0004): ARM-side control formulas (shading/WB gain, SPICA geometry) now decompiled; DSP pixel kernels stay opaque → functional/replay |
| [camera](camera/README.md) | Camera read gate, mode enum, etc. — reports exist | Owned by another agent |
| [settings](settings/README.md) | Setting application path, CVPDM group table, etc. — reports exist | Owned by another agent |
| [input](input/README.md) | evdev keymap observed, ABT 436B message derived, dial direction=degree sign (corrected on device) | Trash/Fn/DISP codes unconfirmed |
| [menu](menu/README.md) | Node tree (root 0x4822D4), measured 106 items, action/app launch paths, implementation map · **UI object/view framework (0005): libObj=`ux::` toolkit, viewUnified2=UI proper (MENU=ViewGlobalMenu), replacement seam=route-b verified** | Injecting a 7th tab/item is impossible RAM-only |
| [sdcom](sdcom/README.md) | Connection · 146 messages · Get/Shift confirmed on device, D2A state machine, safety rules, **on-device enum domains (0006: exposureMode/ISO/aspect/colorSpace confirmed, creative 261 empty array reconfirmed)** | Standalone D2A unconfirmed / re-dump per-mode domains |
| [backup](backup/README.md) | Backup.bin Tier A/B/C, six propIds measured, zebra not possible via SDCom | CVPDM group writes belong to settings |
| [boot](boot/README.md) | Partitions/boot chain, factory WBI always-resume, dmode+env.txt autostart, recovery invariant, **warm-boot restore · emulator SS mode (0005)**, **emuNAND feasibility (0006)** | ⚠️ **LD_PRELOAD autostart does not take effect on warm resume → route-b injection is robust** |
| [persistence](persistence/README.md) | **Cold-boot-surviving patch feasibility (0001)**, **lessons from the a6400 sibling CFW (0002)** — a5000 has no code signing, LD_PRELOAD is the top candidate | Investigation of the highest-brick-risk path (not a procedure) |
| [memory](memory/README.md) | **RAM footprint/trim (0001)** — Linux 175.8MB, reclaimable ~48MB, the real risk = on OOM im.elf dies first (oom_adj=0) · **On-device confirmed (§9): im.elf RSS 47MB·oom_adj=0, all of Android −16** · **dmm.ko=carve-out unit/extent allocator (0003)**: no char/ioctl, OSAL op 0x00~0x1b + `dmm_direct_call`, /proc/udm/dmm_* read-only | Our UI +9.8MB → ~3MB reducible; DMM is safe to observe only (allocation changes=brick) |
| [playback](playback/README.md) | **Movie playback (0001) · RAW gallery thumbnails (0002)** — playback video=ch51 (live-view plane), RAW decodes the embedded JPEG (not a re-development) | Still=our direct decode (implemented), movie=stock trigger + ch53 overlay |
| [network](network/README.md) | **AF→WiFi disconnect (0001)** — not intentional, PREEMPT_RT scheduling starvation · **On-device static confirmation (§9): im.elf RR 71 threads (6~123) > ksdioirqd FIFO1, WiFi IRQ221=CPU0 co-located** | RAM-only fix possible (IRQ affinity · ksdioirqd promotion); remaining is a dynamic A/B under live-view load (in person) |
| [shooting](shooting/README.md) | **Drive/release (0001) · look/quality/WB (0002)** — control-plane params 256~388, set=`CameraSetParameters 0x1003` | Turning on all stock features OK, injecting new looks/effects impossible (Artfilter/ColorMode exclusive) |
| [focus](focus/README.md) | **Focus system (0001)** — AF mode (CVPDM g13) · area (g187) · spot (g188) · trigger (S1/0x1006) · magnification · MF assist · peaking | Data plane=engine-owned, mode/area wired and verified in route-b |
| [movie](movie/README.md) | **Recording (0001) · SteadyShot/zoom (0002)** — Movie factory 0x3000/02/03, H.264=SA DSP ZIMA, no in-body IS, three zooms ch51 | All pass-through (SDCom toggle + ch53 overlay) |
| [connectivity](connectivity/README.md) | **Wi-Fi · NFC · USB · apps (0001)** — remote=orb-server WebAPI :10000 (Camera Remote API), DLNA/transfer/MTP/NFC=inside im.elf | Remote can be driven directly by route-b, the rest triggers stock |
| [scene](scene/README.md) | **Scene · auto intelligence (0001)** — iAuto/SCN (param 263/select), face detection (303/304·0x1015), smile · soft skin (355) · auto framing | Settable, recognition · detection · framing=engine passthrough |
| [flash](flash/README.md) | **Flash mode/emission (0001)** — mode param 264, compensation 278, red-eye 277; pop-up/charge=engine (charge event 0x1352) | set ✅, emission=shooting passthrough |
| [sensor](sensor/README.md) | **Body orientation reading (0001)** — accel.ko (MMA845x)→libdig_level (atan2 4 quadrants 0/1/2/3)→SDCom `StartDigitalLevel` + `SDEVENT_DIGITALLEVEL_ANGLE_UPDATE` subscription / Android SensorManager (sensors.diadem HAL) | All reads/subscriptions=brick 0; no kernel node (via OSAL/HAL); msgId·axis mapping awaiting on-device confirmation |
| [system](system/README.md) | **Maintenance/misc (0001)** — demo/version/certification logo/media info/DB restore; sensor cleaning=absent on the a5000 | All brick 0 (read views/safe toggles), the rest of the system is in menu/backup/settings |
| [subsystems](subsystems/README.md) | **Binary exhaustive map (0001)** — a6400 channel→a5000 mapping, ledger and priorities of 58 .ko + core .so · **a6000 cross-ref (0002)** confirms findings (identical Sony source tree) | Low-level binary layer (beneath the feature-oriented RE) |
| [misc](misc/README.md) | RE scope ledger, Track B critical path, device workflow, UI resources, operating constraints | |

## Suggested Reading Order
1. [misc 0001](misc/0001.%20re-scope-surfaces-and-ledger.md) — scope and correction history
2. [misc 0002](misc/0002.%20trackb-critical-path.md) — critical path
3. Areas as needed: input / sdcom / menu / backup / boot

## Common Rules
- Report names: `NNNN. <kebab-name>.md`, with a status table in each category's `README.md`.
- Raw material (IDA dumps, capture logs, Sony-derived tables, personal data) is kept only in `packages/data/re/` (gitignore). This directory holds only public-safe reports containing behavior descriptions and offset citations.
