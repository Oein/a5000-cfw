# docs/RE/camera

Reverse-engineering reports on camera state (view mode, model info reads). Status: 2 reports written, mostly static analysis plus some real-device confirmation.

| No. | Title | One-line summary |
|---|---|---|
| 0001 | [funcevent-mode-enum](<0001. funcevent-mode-enum.md>) | getCurrentFuncEventMode code table and IsViewModeDiadem |
| 0002 | [model-camera-read-gate](<0002. model-camera-read-gate.md>) | Why getModelInfo returns -1 with live view off (model[+8] range gate) |
