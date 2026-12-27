# scene — Scene (SCN), Auto Intelligence, Detection RE

Maps end to end the **scene recognition/selection + subject detection** family of the a5000 (ILCE-5000): iAuto/Superior Auto (scene recognition, multi-frame composition), individual SCN scenes, face detection (+registration/priority), smile shutter (+sensitivity), soft skin, and auto object framing (a5000=PortraitIFraming).

The common model = the same as [focus](../focus/README.md): **the engine (av-cam/MPR/DetectCh) owns recognition, detection, and composition**, **ObjRenderer renders frames/icons directly onto the display plane**, and the view (UI) only sets modes + reads state. The exposure/drive/look axes are in [shooting](../shooting/README.md), and the mode enum is in [camera/0001](../camera/0001.%20funcevent-mode-enum.md), so they are not duplicated here.

## Documents
- [0001. scene-auto-and-detection.md](<0001. scene-auto-and-detection.md>) — per-feature control ids + engine mechanisms + OSD/detection-event paths + route-b verdicts.
- [0003. detection-round-trips-face-scene-preview.md](<0003. detection-round-trips-face-scene-preview.md>) — **D3.** Both-ends data plane for face (0x1E01→0x2012→cb 14), scene-recog (param 4803→0x2026→cb 2, 9 iAuto classes), preview (0x19→0x200F→cb 13). Invariant: enable bit=1<<idx, cb msgType=idx. Face record carries rect+age(baby/child/adult)+smile/eye. All engine-push, brick-0.
- [0002. scn-avbb-mpr-framework.md](<0002. scn-avbb-mpr-framework.md>) — **scenario (SCN) framework**: the `libtestcmd_scn.so` dlopen dispatcher + common `scenario_run`/`sid` (0x10a0000) ABI. The 19 AVBB AV pipeline state machines (live view=`START_PANELEVF`=VDF→panel). The 8 MPR maintenance modules (FLASH_BACKUP_INIT·INSTALL_MAP_DEMOMOVIE=direct flash write=brick, forbidden). libInfraScalarMpr=MPR runtime. **static-confirmed** (Ghidra).
- [0004. stock-soft-skin-still-boundary.md](<0004. stock-soft-skin-still-boundary.md>) verifies S27 Off and Mid through the live LIRO command and compares three decoded stock-QEMU portrait stills. It also records the S27 menu row opening the stock picker, which fixes the stored level after Off.

## Status Summary (per Feature)

| Feature | Control id (what we set) | Engine mechanism | OSD/event | route-b verdict |
|---|---|---|---|---|
| iAuto / Superior entry | param 263 exposureMode / `IAutoMode` node | — | engine | ✅ set (enum via device-dump) |
| Scene recognition icon | read: event **0x2+0x12c3**, `PARAMID_SCENE_NUM`, `MprIf::GetHighlightSceneInfo` | **MPR proprietary** | engine icon / our read-overlay possible | 🔶 recognition=engine, icon read possible |
| Superior multi-frame composition | `SuperiorAutoSettings` (ContShooting/ImageExtract), `PARAMID_AUTO_ADVANCE_IMAGE_EXTRACT` | **engine proprietary (HHT/HDR)** | engine | 🔶 only Settings selectable |
| SCN individual scene | node `SceneSelection` / `PARAMID_SCENE_SELECT` / event **0x1211** (CVPDM group=IDA-TODO) | engine preset forced | engine | ✅ set (scene enum via device-dump) |
| Face detection on/off/priority | **SDCom param 304 faceScanMode + 303 displayFaceFrame**, msg **0x1015/0x1016**, `PARAMID_FACE_DETECTION_MODE`/`_PRIORITY_TRACKING_MODE` | **DetectCh (av-cam)** | **engine ObjRenderer** (PANEL/LINE/EVF), event **0x1e01**/`MSGID_FACE_DETECT_EVT`, mode **0x12a6** | ✅ set (SDCom direct), frame=stock passthrough |
| Face register/delete/priority | `ObjFaceRecorder` MSGID family | `modelIndivRecognition.so` | engine | ⚠️ callable, not wired, data device-private |
| Smile shutter + sensitivity | node SmileShutter (Slight/Normal/Big), `PARAMID_SMILE_SHUTTER_MODE`/`_DETECTION_SENSITIVITY` | DetectCh | engine `BKID_DISPLAY_SMILE_*` | ✅ set, release=engine |
| Soft skin | **SDCom param 355 softSkinEffect**, event **0x135e** | `DetectCh::beautyEffectDetection` / OBJEFFECT Artfilter | engine (post-capture processing) | ✅ level set, look not reproducible |
| Auto object framing | node `PortraitIFraming`, `PARAMID_AUTO_FRAMING_MODE`, `MSGID_SET_AUTO_FRAMING_MODE_CMD` | `pvt_CalcAutoFramingArea` (engine) | engine (area notification `MSGID_NOTIFY_AUTO_FRAMING_AREA_EVT` + second image save) | ✅ on/off set, crop=engine |

Legend: ✅ setting path confirmed (static) · 🔶 delegated to the engine / read only · ⚠️ possible but not wired.

## Key Conclusions
- **Detection, recognition, composition, and frame rendering are all owned by the stock engine** (face=DetectCh, scene=MPR, composition=av-cam HHT/HDR, frame=ObjRenderer). route-b **only sets the mode** and receives the result through **stock OSD passthrough** — the same design as focus/shooting.
- The cleanest control plane we use directly: **SDCom 0x1003 param 303/304/355** + msg **0x1015/0x1016** (face). The rest (SCN scenes, smile, auto framing) go through the engine PARAMID / menu node (CVPDM group) path.
- Read the event 0x2+0x12c3 only when our OSD wants to draw the scene icon itself. The face frame is already drawn by the engine, so no reimplementation is needed.

## Device-Only / IDA Unconfirmed
1. Enum values (exposureMode/faceScanMode/smile sens/softSkin/auto-framing/SCN scenes) — device-dump.
2. The **CVPDM group eventId** of the SceneSelection·FaceDetect_SmileShutter·PortraitIFraming nodes — IDA (Wrapper getter / settings_tree `13=`).
3. Face coordinate payload (0x1e01↔MSGID_FACE_DETECT_EVT) — only when we draw it ourselves, real-hardware capture.
4. The presets each SCN scene locks, the full list of scene recognition classes, registered-face limit/format (device-private).

Related: [camera](../camera/README.md), [focus](../focus/README.md), [shooting](../shooting/README.md), [sdcom](../sdcom/README.md), [imaging](../imaging/README.md), [settings](../settings/README.md), [menu](../menu/README.md).
