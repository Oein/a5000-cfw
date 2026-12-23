# flash — Built-in Pop-up Flash (Strobe) RE

> Maps the a5000 (ILCE-5000) **built-in pop-up flash** end to end: flash modes (off/auto/fill/slow sync/rear sync), flash compensation (light amount), red-eye reduction, and the pop-up · charge · fire mechanism with the status events for the OSD.

The common model = the same **engine-owned data plane** as focus/shooting/scene: the flash's charging, pop-up, and fire timing are owned by the **stock engine (libObj `ObjCamera`/`CamMgr` + the power sub-board)**, and the view (UI) only does **mode/compensation/red-eye set + state read**. The engine performs the firing synchronized with the shutter in the shooting sequence — route-b does not need to touch it (shooting passthrough).

Status: **Static analysis confirmed** (local Hex-Rays cache `packages/data/re/ida/libObj.so.c` + SDCom catalog `packages/data/re/scalar/`). The low-level HV charge/trigger (driving the flash element) is **not in** the decompiled set (av-cam) → owned by the power sub-board/sub-MCU, so device-only. Some raw enum values need a real-device live dump (noted in the document).

## Documents
- [0001. flash-modes-and-fire.md](<0001. flash-modes-and-fire.md>) — flash mode/compensation/red-eye control ids + enums + pop-up/charge/fire mechanism + OSD state path + route-b verdict.
- [0002. popup-charge-ready-path.md](<0002. popup-charge-ready-path.md>) — **D3.** Pop-up/charge/test = ObjCamera ObjMsg cat 0x3100 (0x7572/0x7570/0x6512); status NIDs (EID 0x201E/0x201D/0x201F, charge 0/1/2). **Corrects 0x1352**: it is the flash-charge *param-id* read via registered event **0x2**, not an event number. All brick-0.
- [0003. charge-timing-and-mode-sequences.md](<0003. charge-timing-and-mode-sequences.md>) — charge states, command sequence of each mode, prefire metering in the emulator, the stock/CFW comparison of Fill, Slow Sync, Rear Sync and Red Eye Reduction (§10), a paired charged-to-recharging sequence (§11), and the missing main-flash stimulus in the sensor raster (§12). §14: opt-in flash light in the saved frame, the Auto hysteresis (1 EV on this body) and the 120 s top-up timer.

## One-line conclusions (control id + mechanism + route-b per feature)

| Feature | control id (we set) | Engine mechanism | OSD/event (read) | route-b verdict |
|---|---|---|---|---|
| Flash mode | **SDCom param 264 `strobeModeType`** (set=`CameraSetParameters 0x1003`), reflected copy `276 strobeModeType2` / engine `PARAMID_STROBE_MODE` · `MSGID_SET_STROBE_MODE_CMD` | The engine decides fire/sync (front/rear curtain) timing according to the mode | SDCom event `0x1319` (+`0x1346 0x134b`), `CameraEventFlashModeParamList` | ✅ set (SDCom direct), enum = inventory confirmed |
| Flash compensation (light amount) | **SDCom param 278 `strobeEvShift`** / engine `PARAMID_STROBE_EV_SHIFT` · `MSGID_SET_STROBE_EV_SHIFT_CMD` (step=`PARAMID_STROBE_EV_STEP`) | Fire amount compensation (±3.0EV) | — | ✅ set (SDCom direct), 32-value enum confirmed |
| Red-eye reduction | **SDCom param 277 `redEyeReduction`** / engine `PARAMID_RED_EYE_REDUCTION_MODE` · `MSGID_SET_RED_EYE_REDUCTION_MODE_CMD` | Pre-flash before the main flash | State `NID_AUTO_RED_EYE_REDUCTION_STATUS` | ✅ set (On/Off), mind the raw value (§below) |
| Pop-up state (up/down) | engine `PARAMID_STROBE_POPUP` (set=`MSGID_SET_STROBE_POPUP_CMD`) | Pop-up motor (owned by engine/sub-board) | **`NID_STROBE_POPUP`** (EID `0x201E`) = 0 down/1 up → PARAMID 38396 (bool) | 🔶 show via read on OSD, raising delegated to the engine |
| Charge state (fire ready) | — (read-only) | Capacitor charging (power sub-board), overheat protection `OFF_BY_CHARGE_MOTOR_THERMAL` | **`NID_STROBE_CHARGE`** (EID `0x201F`) = 0/1/2 → PARAMID `0x95FD`; SDCom event `0x2`, read-only parameter `0x1352` | 🔶 "fire-ready" OSD possible via read |
| Auto-fire prediction | — (read-only) | AE decides whether to fire in auto mode | **`NID_AUTO_STROBE_STATUS`** | 🔶 auto-mode fire icon via read |
| Fire/sync | (no control needed) | The engine shooting sequence fires synchronized with the shutter; front curtain = normal, rear curtain = modes 4/5, EXIF flag `PARAMID_NOTIFY_EXIF_FLASH` (EXIF 0x980A) | Engine | ✅ keep stock (shooting passthrough), no action needed |
| Test fire | engine `MSGID_SYNC_STROBE_TEST_CMD` (cat `0x3100` msg `0x6512`) | One immediate fire | — | ⚠️ callable but unnecessary |

Legend: ✅ set path confirmed · 🔶 delegated to engine/read only · ⚠️ possible but unused.

## Key conclusions
- **Command `0x4018` carries conversion-lens configuration.** The pinned P/AF-S/Fill replay received a zero value through the stock setup batch. Stage `0x3012` checks conversion-lens context and an independent DFS transition flag. In the instrumented Slot B replay, head motion changed charge telemetry `0 → 1 → 0` while the DFS gate and pending flag remained zero. The saved JPEGs reported Exif Flash `0x0010`. The preflash gate is the next item; firing remains open in 0002.
- **The capture-time flash gate is CaptureStartRes byte 1 bit 0.** Stock decides again for every capture from the sub-CPU reply; the emulator sends zeros, so every capture setting packet so far said "no flash". With only that bit set, the engine selected prelight mode 1 and ran the prefire jobs (live, two runs). The packaged model lacks the prefire exchange (CAIF commands 6, 7, 9, 8). With `-M flash-prefire=on` (default off) and the corrected Sgc1 frame reservation, a capture with the head up runs the prefire steps and the main exposure and saves a JPEG/ARW pair with Exif Flash `0x0015`. That value is a model artefact: the reply lacks the flash kind (0003). No flash light is modelled. See the last section of [0002](<0002. popup-charge-ready-path.md#capture-time-readiness-comes-from-capturestartres>).
- **Flash mode/compensation/red-eye are set directly with SDCom `0x1003` params (264/278/277)** — exactly the same verified path as the shooting parameters. route-b GREEN.
- **Pop-up, charge, and fire are all owned by the stock engine/power sub-board.** We only **read the state** (`NID_STROBE_POPUP`/`NID_STROBE_CHARGE`/`NID_AUTO_STROBE_STATUS`) and use it for **OSD icons** (popped up/charge complete/auto-fire expected). The fire timing (front/rear curtain) is decided by the mode, and shooting stays stock.
- **The a5000 has no hot-shoe/external strobe hardware**. The firmware has all of the `CA_EXT_STROBE`/`HOTSHOE_STROBE`/`WIRELESS`/`HSS`/`FEL`/manual-level (modes 7~21) paths, but they are **inert on the a5000 body** (shared-firmware leftovers). Valid a5000 modes = 0 off · 1 auto · 2 fill · 3 slow sync · 4/5 rear sync + 22~24 red-eye variants.

- **[0003](<0003. charge-timing-and-mode-sequences.md>): charge signals, mode sequences and prefire metering (static).** The sub-micro charges the flash and reports only "full" and "charging". Every firing mode uses the same prefire exchange. The emulator used to send zero output limits and equal metering passes, which pinned the main output to the lowest code. Since that was corrected the main code follows the reflected light (section 9).

## device-only / unconfirmed
1. **Low-level HV charge · trigger drive** (flash element GPIO/power rail): not in the av-cam decompile → owned by the power sub-board/sub-MCU. Not statically possible, real-device measurement needed (unnecessary with shooting passthrough).
2. **Runtime raw enum ↔ inventory menu enum** correspondence of `strobeModeType` (264) — the reference body dump `264=2` (fill) matches inventory `2=Fill-flash`, but the full mapping is to be confirmed by a live dump.
3. `redEyeReduction` (277) reference dump **raw=2** observation vs inventory `On=0/Off=1` — raw 2 = presumed "N/A (popped down)", to be confirmed by a real-device toggle dump.
4. ~~The meaning of the values of `NID_STROBE_CHARGE`~~ answered in 0003: 0 is charged, 1 is charging.

Related: [shooting](../shooting/README.md), [sdcom](../sdcom/README.md) (event subscription 0004), [camera](../camera/README.md), [scene](../scene/README.md), [settings](../settings/README.md), [menu](../menu/README.md).
