# system — System / Maintenance (Remaining Setup Tab Items) RE

> Maps the **system/maintenance** items of the a5000 (ILCE-5000) **Setup (toolbox) tab** that other categories have not yet covered: demo mode, sensor cleaning (whether it exists), version display, certification logo, image DB recovery, and media info display. "Already mapped system items" are not reworked; they point to the corresponding documents.

Common model: most of these items are either **value toggles (Backup propId / setting node)** or **view launches (open-view Event)** — not real-time camera data surfaces. Executable ones follow the ViewManager open-view Event path of [menu/0003](<../menu/0003. app-launch-and-action-items.md>) as is.

Status: **statically confirmed** (cross-checked against the `packages/data/re/ida/` Hex-Rays cache + the device-measured menu inventory `packages/data/re/static/inventory.md` + `docs/RE/menu/0002`). The safety grade of persistent writes is in [backup](../backup/README.md).

## Documents
- [0001. maintenance-and-misc.md](<0001. maintenance-and-misc.md>) — control + mechanism + route-b verdict for demo/cleaning/version/certification logo/image DB recovery/media info, and the "already covered" mapping.

## One-line conclusions

| Item | control | Mechanism | route-b verdict | Covered in |
|---|---|---|---|---|
| **Demo mode** `SetupDemoMode` | Persistent toggle On=0/Off=1 (Backup/setting node) + execute `viewDemoMoviePb` | Plays a demo movie when idle | ✅ Toggle + view launch (safe) | **New (here)** + execution path menu/0003 |
| **Sensor cleaning** `SetupCleaningMode` | — | `ModelCleaning`/`MSGID_CLEANING_MODE_CMD`/`SeqCleaningMode` exist in firmware but are **not exposed in the a5000 menu** | ⛔ Not exposed on a5000 (no implementation needed) | **New (here) — key finding** |
| **Version** `SetupVersion` | Read-only view `ViewVersionNumberToInstance` (viewUnified6) | Displays firmware/lens version strings | ✅ View launch (read) | **New (here)** + menu/0003 |
| **Certification logo** `CertificationLogo` | Read-only view `view/CERTIFICATIONLOGO` (viewUnified6) | Displays regulatory certification icons | ✅ View launch (read) | **New (here)** + menu/0003 |
| **Image DB recovery** `MemoryCardRecoverImageDB` | Execution view `view/MANUALREPAIR`/`AUTOREPAIR` (viewUnified8) | Rewrites the SD image DB (.MDB, etc.) (originals preserved) | 🔶 View launch (long-running, no auto-execution) | menu/0003 (path) + here (mechanism) |
| **Media info display** `MemoryCardDisplayCardSpace` | Read-only view | Shows separate estimates of remaining stills and movie time | ✅ View launch (read) | [Matched still and movie counters in stock and Card CFW](<0001. maintenance-and-misc.md#stock-and-guarded-capacity-comparison>) |
| PAL/NTSC `SettingSetupNtscPalSEL` | Persistent + reboot | TV format switch | ⚠️ Via stock view recommended (Tier B) | menu/0004 (native-only) |
| USB connection/LUN, HDMI resolution/control | Persistent toggle/view | — | ✅ Stock view/toggle | menu/0003·0004, connectivity |

Legend: ✅ safe (toggle/read view) · 🔶 executable, caution · ⚠️ sensitive (persistent/reboot) · ⛔ not exposed on a5000.

## System items already covered by other RE (not reworked)
- **Format / settings reset (Initialize) / file number / REC folder·new folder·folder name / USB connection·LUN / HDMI resolution·control / language / region·date-time / cleaning·calibration execution path** → [menu/0003](<../menu/0003. app-launch-and-action-items.md>) (view-launch + risk/gates), [menu/0004](<../menu/0004. menu-item-implementation-map.md>) (list of ~13 native-only items).
- **Monitor brightness** → [settings/0001](<../settings/0001. monitor-brightness-apply.md>) (group 120).
- **Power save start time / volume / audio signals / delete confirmation / tile menu** and other setting-node toggle enums → [menu/0002](<../menu/0002. stock-menu-inventory-device-verified.md>) (measured inventory) + [backup](../backup/README.md) (persistent propIds, write-safe set).
- **Persistent storage safety grade** (propId Tier A/B/C) → [backup/0001](<../backup/0001. backup-bin-structure-and-write-safety.md>)·[0002](<../backup/0002. propid-mapping-measured.md>).

## Key conclusions
- The remaining Setup tab items are **not real-time engine data surfaces** — they are value toggles (persistent = backup propId, volatile = setting node) or view launches. route-b only needs to **launch stock views via the open-view Event** (menu/0003 path) or perform **safe toggles**. Brick risk 0.
- **Sensor cleaning is not in the a5000 menu** (key finding): the shared firmware has `SetupCleaningMode`/`ModelCleaning`/`MSGID_CLEANING_MODE_CMD`/`SeqCleaningMode` compiled in, but the device-measured Setup tab (inventory, menu/0002) has no such item → the a5000 has no ultrasonic dust-removal hardware, so the node is gated off. Nothing to put in our UI.
- Version/certification logo/media info = read-only views. Demo mode = persistent On/Off + demo playback view. Image DB recovery = executable (long-running, no auto-execution).

## device-only / unconfirmed
1. The exact **Backup propId** (subsystem 0x107 index) of persistent toggles such as `SetupDemoMode` / PAL·NTSC — confirm by comparing against the backup/0002 measurement table (device menu-write dump).
2. The **source** of the firmware/lens version strings read by `SetupVersion` (details of the system model query path) — read-only, so no route-b impact; IDA if needed.
3. The sensor cleaning gate condition (InhFeatureCheck model flag) — only a5000 non-exposure is confirmed; gate branch details are unconfirmed (unnecessary).

Related: [menu](../menu/README.md), [settings](../settings/README.md), [backup](../backup/README.md), [connectivity](../connectivity/README.md), [playback](../playback/README.md).
