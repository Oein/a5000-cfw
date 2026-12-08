# binaries — Whole-firmware binary RE (what each does, API, arguments, functions)

Systematic reverse-engineering of **every ELF binary** in the a5000 firmware: its role,
the API it **exposes**, the API it **requires** (with argument types), and — per
function — what it does. Driven by the goal of a 1:1 emulator + all processing
algorithms (AI_DOCS/0004); this category is the breadth backbone that the per-subsystem
and imaging reports deepen.

**Layered approach** (see 0001):
1. Inventory — classify all 645 ELFs (done).
2. API surface — demangled exports/imports for all 645 (done; `packages/data/re/api/`).
3. Per-function behavior — decompilation, prioritized camera-first (av-cam piloted).

| No. | Title | One-line |
|---|---|---|
| 0001 | [firmware-binary-inventory-and-api-surface](<0001. firmware-binary-inventory-and-api-surface.md>) | 645 ELF / 119,410 exported funcs across 4 partitions (nflasha3 av-cam · 7 base libs · 15 Sony middleware · 16 Android). Symbols C++-mangled → full API (name+args) recovered firmware-wide via `nm -D \| c++filt`. Process/daemon map + subsystem namespaces. Behavior = decompile, av-cam piloted |
| 0002 | [scenario-plugin-behavior-catalog](<0002. scenario-plugin-behavior-catalog.md>) | **35 scenario plugins fully RE'd at function level**: each `scenario_run(uchar*args,int argc)` — AVBB(19 VDF/ADF/HDMI pipeline start-stop, engine msg 0x301/302/501), CAMERA(8 EE/movie/zoom/face), MPR(8 MprIf+media maintenance). argc, engine-msg codes, call sequences recovered |
| 0003 | [nflasha15-middleware-library-map](<0003. nflasha15-middleware-library-map.md>) | **158 Sony middleware libraries classified by role**: OSAL (osal_uipc/utm/ulogio) · control (libsdcom=SDComMsg, libmpr=MprIf) · AVBB framework (libBizFw) · algorithms (libclema, libJiritsu=iAuto) · UI/view (viewUnified4/stella, Track-B replacement surface) · Infra services (DLNA/PTP/USB/HDMI/GPS/remote) · Updater(7, brick-class) |
| 0004 | [nflasha16-android-stack-and-camera-bridge](<0004. nflasha16-android-stack-and-camera-bridge.md>) | **Android partition split**: ~40 upstream AOSP/open-source (identify-skip) vs Sony camera bridge — `libcamera`=com_sony_scalar (CameraEx HAL, Track A), `libscalar_*`=SDComHelper/Scalar*If (settings/property/display/sysstatus over SDCom) + JNI. **All 645 ELF now role-characterized.** Android↔camera boundary = SDCom-mediated |
| 0005 | [libclema-glc-spatial-clustering-algorithm](<0005. libclema-glc-spatial-clustering-algorithm.md>) | **Processing algorithm recovered**: libclema(ClemaAlgo→internal Glc) = geohash-grid spatial clustering of geotagged photos. 58-bit interleaved lat/lng geocode, resolution L=min(2N,58), grid-bin → directional cell merge (EvalNDirection/4Direction-ExpandLevel/FullMatchGridOrder) under great-circle radius (acos/sqrt). Map/by-location playback grouping. Fully re-implementable (no DSP) |
| 0006 | [libjiritsu-service-adjustment-agent](<0006. libjiritsu-service-adjustment-agent.md>) | **Behavior recovered + role correction**: libJiritsu(IM_JIRITSU) is NOT iAuto — it is the autonomous service/adjustment command agent. jit_thread reads a command stream (magic `J`), cmd_*/adj_cmd_* opcodes (mount/format/get/set_file/**set_firm**), AES+MD5 authenticated. adj_cmd_set_firm mounts a partition and writes firmware (⚠ brick-class) |
| 0007 | [libsdcom-control-plane-protocol](<0007. libsdcom-control-plane-protocol.md>) | **Control-plane protocol recovered**: SDComMsg object (Dst@0/Src@4/Type@8/TransactionId@0xc + typed param list) + wire segmentation (per-segment byte+1 bit0=continuation, reassembled via isContMessage) + SDComIPC transport (send/sendSync with transaction-id-matched req/reply, receiveThread, onCommandRequested/onEventReceived listener). The channel both tracks + emulator speak; volatile=brick-safe |
| 0008 | [camerex-hal-app-camera-surface](<0008. camerex-hal-app-camera-surface.md>) | **CameraEx HAL (Track A base) recovered**: full app↔camera chain App→JNI→CameraEx client→Binder→service→SDCom→engine. Command=sendCommand(cmd,a1,a2) Binder passthrough (codes=Java constants); event=JNICameraExContext post* liveview metadata (Aperture/Shutter/Face/FocusDone/SceneMode/Zoom/PreviewMag…). connect(id,OpenOptions). Whole surface volatile=brick-safe |
| 0009 | [libmpr-media-processing-subsystem](<0009. libmpr-media-processing-subsystem.md>) | **Media subsystem (largest lib, 9.3MB/1276 exports) structured**: MprIf media-command interface — Rec(RecStart/Stop + SetRec* param family) · Play(Still/Movie/Highlight) · File(Move/Protect/Divide/Mount/DPOF/dubbing) · Recovery(Salvage/Restore/RepairAvi/Dsys) · per-backend AviMMgr(Flash/MS/Hdd/Ssd/Usb). Container/Exif/DCF orchestration, not pixels. Record/still async pattern recovered (acquire vtbl+0x18 → post vtbl+0x20 → AsyncApiDone; RecStart ≤3 targets, WriteStill ≤2×0x40) |
| 0010 | [senser-service-command-subsystem](<0010. senser-service-command-subsystem.md>) | **Naming clarification + behavior**: "Senser"(libsencore/sen.elf) is NOT the image sensor — it is the host-communication/adjustment service-command framework (CoreModule normal/usb/adjctrl modes, Reactor InitiationDispatcher, Command→DoExecute, plugin modules). SenserPacket status@0xb(0x82=err), HostCommunicationCommand = fixed 0x10c req/resp over DeviceIo 0x801/0x802. Real imager = engine/kernel level |
| 0011 | [libbizfw-avbb-framework-command-catalog](<0011. libbizfw-avbb-framework-command-catalog.md>) | **AVBB framework base + command catalog**: libBizFw(OBJAVBBCBASECLASS) = functor-driven FSM (Fsm/Action/Guard functor/DefaultSeqController) + typed channels (Adf/Hdmi/Detect/Dmm/Dataflow/Hapi) + BizObjPin; the base all 19 AVBB scenarios subclass. Command catalog: 70 ADF audio params (rec-level/limiter/wind-NR/low-cut/mic-sens/HP/ivoice/underwater/zoom-link) + 12 HDMI, each with _COMP reply |
| 0012 | [libinfrahdmi-hdmi-output-control-service](<0012. libinfrahdmi-hdmi-output-control-service.md>) | **HDMI output control service**: HdmiCtrl 타입드 Data<T> 상태(power/mode/mute/3D/gmp) + StateWrapper 연결 FSM(Disconnected/HPD_Lo, HPD 엣지 구동) + ApiHandler(DataflowInfraMsg/device msg). 하드웨어는 HDMISenserResponder→Senser 호스트명령(0010)으로 TMDS/resolution/color/xvcolor/power/audio 설정. AudioData(LPCM/AC3), ContentData(InfoFrame), ApiCallback<0..19>. 체인: AVBB시나리오(0002)→libBizFw명령(0011)→이 서비스→Senser(0010)→PHY |

## Confidence
`derived` (static from binaries). API surface = exact (from symbol tables). Role
classification = inferred from export namespaces. Behavior = decompiled where stated.

## Cross-references
- av-cam functions/formulas: [../imaging/0011](<../imaging/0011. avcam-3a-spica-recovered-formulas.md>)
- Engine blobs (sabin, non-ELF): [../imaging/0005](<../imaging/0005. engine-firmware-blobs-sabin.md>)
- Control plane (SDCom): [../sdcom/](../sdcom/README.md) · DMM carve-out: [../memory/0003]
- Ghidra capability: memory [[avcam-ghidra-capability]], skill re-tools
