# docs/RE/camera

Reverse-engineering reports on camera state (view mode, model info reads). Status: 7 reports written (0003-0007 = the camera param view-wrapper cluster, static Ghidra RE), mostly static analysis plus some real-device confirmation.

| No. | Title | One-line summary |
|---|---|---|
| 0001 | [funcevent-mode-enum](<0001. funcevent-mode-enum.md>) | getCurrentFuncEventMode code table and IsViewModeDiadem |
| 0002 | [model-camera-read-gate](<0002. model-camera-read-gate.md>) | Why getModelInfo returns -1 with live view off (model[+8] range gate) |
| 0003 | [camera-param-wrappers-panorama](<0003. camera-param-wrappers-panorama.md>) | Sweep-panorama wrappers (mode/2D/3D dir): propIds, enums, view-layer template |
| 0004 | [camera-param-wrappers-mode-scene-flash](<0004. camera-param-wrappers-mode-scene-flash.md>) | Shooting-mode/scene/flash/stabilization CVPDM wrappers (10 libs): template, CVPDM group map, flash-comp/soft-skin propIds |
| 0005 | [camera-param-wrappers-exposure](<0005. camera-param-wrappers-exposure.md>) | Exposure wrappers (ISO/Av/Tv/EV/program-shift/speed-priority)+cmnShiftIso: get/set template, ISO/EV enums, step attr 0x286, SDCom Shift equivalents |
| 0006 | [camera-param-wrappers-focus-drive-af](<0006. camera-param-wrappers-focus-drive-af.md>) | Focus/drive/AF-assist wrappers (area/mode/drive/peaking/tracking/portrait/face-smile): CVPDM/MWF template |
| 0007 | [camera-param-wrappers-image-quality](<0007. camera-param-wrappers-image-quality.md>) | Image/quality wrappers (size/quality/aspect/creative/DRO-HDR/art/WB/ND): common template + per-lib propIds/enums |
