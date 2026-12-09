# subsystems — Exhaustive Binary/Subsystem Analysis

> An index of **low-level binary layer** analysis in the style of the a6400 community. Beneath the feature-oriented RE (camera/display/menu…), it analyzes each `.ko`/`.so`/`.elf` itself.

| # | Report | Status |
|---|---|---|
| 0001 | [Binary/Subsystem Map](0001.%20binary-subsystem-map.md) | a6400 channel→a5000 mapping, ledger and priorities of 58 .ko + core .so |
| 0002 | [a6000-fw-decomp cross-reference](0002.%20a6000-fw-decomp-crossref.md) | Validates our findings against the pioneer a6000 decomp (identical Sony source tree): boot/0008 FTL leaf contract confirmed line-for-line, all map rows confirmed, our page-shadow guard is novel |
| 0003 | [idt ↔ dmm linkage](0003.%20idt-dmm-linkage.md) | The a6400 "idtdmm" channel = two subsystems: `sabin/idt_cam.bin` (engine blob) + `dmm.ko` carve-out allocator, joined only at runtime over UIPC (no static binding). Closes the 0001 open item |
| 0004 | [engine/imaging device request→response ledger](<0004. engine-device-request-response-ledger.md>) | **1:1 M1+M3**: SA DSP (runs sa_* programs), IDT/FOPD develop, AIF/campig/opd modeled at register+IRQ fidelity but **zero pixel processing**. Request→response reg maps + functional-model design (decode request → process virtually w/ recovered algo e.g. SPICA, or replay → respond) |
| 0005 | [first liveview request→response capture](<0005. first-liveview-request-response-capture.md>) | **1:1 M2 (observed)**: captured the liveview request stream via QEMU trace, no code change. SA DSP=8 init calls only (entry 0x1EC10600, fixed buffers), **campig=per-frame pipeline** (1092×825 + 1100×819), IDT silent in liveview. Reprioritizes campig/AIF over SA for liveview fidelity |
| 0006 | [RE depth ledger + D2A-depth program](<0006. re-depth-ledger-and-d2a-program.md>) | **Backbone for total-depth analysis.** Depth scale D0–D3 (D3 = D2A-depth, mechanism traced end-to-end); rates every subsystem by current depth + the gap to D3 + priority; sets the systematic parallel deep-dive program. Target = D3 everywhere except the irreducible SA-DSP pixel kernels |
| 0007 | [im.elf launcher + engine init order](<0007. im-elf-launcher-and-engine-init-order.md>) | **②-gating.** im.elf = tiny table-driven launcher; authoritative init order = libIMDB `imdb_raw` table (dmm.ko…→libMWF→arbiter `ABT_init`→input→`ScalarDaemon_Init`). Rung-② = single-process re-host: dlopen libObj once→MWF_Init→ABT_init→input inits→ScalarDaemon_Init, co-located ({libObj,libMWF,arbiter,libScalarDaemon,libOnDemandLoader} one address space; resource cbs are in-proc fn-ptrs). No argv[0] self-check |
| 0008 | [rung-② gating closure (queue/view/model)](<0008. rung2-gating-closure-queue-view-model.md>) | **②-gating, CLOSED.** The 3 statically-unknown rung-② inputs, all recovered + adversarially verified (opus workflow): (1) launcher OSAL queue id = **`0x94016a`** (im.elf `main` disasm, reg@0x9ba2 & rcv@0x9eaa share it via `dword_15410`); (2) first-view open = exported `viewManagerIf::openView` @`0x394a1c` → `Event(0x11012001)` → `EventManager::push` → SET_A/EE_START/VDF cascade; (3) first-view engine target = **modelId 2** (SCALAR_CAMERA), `issueEvent`@`0xE0C2C`, `s_postEventFunc`=`sub_38D14C` (do not re-register). Wired into `engine_host.c` + `RUNG2_IMPLEMENTATION_SPEC.md`. RE inputs for a working rung-② now closed |
| 0009 | [libObj view framework (registration/anatomy)](<0009. libobj-view-framework-registration-and-anatomy.md>) | **②-enabling.** How `openView` resolves a view: registry = **`ViewIdSoTable`** (`IdSoTable::add`/`getInstance`, both EXPORTED) → resolver `sub_70BDA8` dlopen(so)→dlsym(factory); ~150 stock views (`sub_216D50`, 2 variant branches, not 310). **Polarity correction** (supersedes `menu/0007`·`menu/0008`·`0008`): the SET_A/engine branch fires when the view's **vtable+104 virtual returns 0** (default), not "≠0"; the real live-view driver is **model ownership** (`setModelRequest(true)`+`requestModel("model/STILL_REC")`). Views have no `draw()` — rendering = widget `onDrawNotice`; input → single active view (stack top). Pragmatic UI = **route-b overlay** on a stock engine view; custom framework view optional. `openView` discards its variant arg |

Completed analyses (per-binary reports this map points to):
- `dmm.ko` → [memory/0003](../memory/0003.%20dmm-ko-device-memory-manager.md)
- AVBB/MPR scene → [scene/0002](../scene/0002.%20scn-avbb-mpr-framework.md)
- `osal_uipc.ko` → [sdcom/0007](../sdcom/0007.%20osal-uipc-kernel-ipc-transport.md)
- SPICA/AVCD/sabin engine blobs → [imaging/0005](../imaging/0005.%20engine-firmware-blobs-sabin.md)
- Video kernel modules (stream/stream2/mcmn_drv/ldec) → [imaging/0006](../imaging/0006.%20video-pipeline-kernel-modules.md)
- Storage stack (nand/lld/dmac/devno) → [binaries/0025](<../binaries/0025. boss-storage-stack-and-consolidated-brick-surface.md>)
- Power/off-factor (`upm.ko`) → [binaries/0029](<../binaries/0029. upm-power-management-off-factor-engine.md>)
- Engine-RTOS host / ITRON-on-Linux (`liro.ko`) → [binaries/0030](<../binaries/0030. liro-itron-on-linux-engine-rtos-host.md>)
- HDMI-CEC (`cec.ko`) → [binaries/0031](<../binaries/0031. cec-hdmi-cec-driver.md>)
- HDMI kernel core (`hdmi.ko`) → [binaries/0032](<../binaries/0032. hdmi-kernel-core-driver.md>)

**Inventory status**: 42 map rows have roles confirmed (✅/🔶), 6 undetermined. All a6400 channels (av-cam/libmpr/libobj/dmm-ko/vcdcodec/spica/idtdmm/uxcscn/def-output) are mapped to the a5000 (def-output = libSysDef output PINs, inferred).
Kernel module roles: mostly confirmed from source paths (`/vobs/Etools-*_131H/`) + symbols — storage/NAND (nand/lld/ldec/dmac/mcmn_drv), power (upm/liro), IPC (osal_uipc), memory (dmm), GUI (grm_gles/grm_ma=Guiengine), I/O (hdmi/cec/sircs/indctr), logging (kikilog/osal_ulogio), sensors (compass/mag).

## Next (in progress / planned)
- **§4 binary-subsystem agenda now fully resolved** (2026-12-09): every §4 priority #1–#8 + idt↔dmm + def-output(N/A) has a dedicated per-binary report or confirmed cross-ref. The last #8 kernel modules (upm/liro/cec/hdmi) got dedicated reports [binaries/0029–0032](<../binaries/>), all verified brick-neutral or low-risk (Backup-propId-only).
- Remaining breadth (optional deepening): CAMERA*.so engine wrapper details, remaining auxiliary view .so files; continue the whole-firmware ELF sweep in [binaries/](../binaries/README.md).
