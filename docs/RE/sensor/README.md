# sensor — Motion/Orientation Sensor (Accelerometer, Digital Level)

The path that reads body attitude/orientation. accel.ko (MMA845x) → libdig_level (angle, quadrant) → SDCom event / Android HAL. All read/subscribe = brick-safe.

| No. | Report | Status |
|---|---|---|
| 0001 | [Reading body rotation/orientation](0001.%20orientation-read.md) | **D3, precise negative for the ILCE-5000.** Producer chain and quadrant logic derived. Stock QEMU traced SDCom start/stop to `psm_dig_level_angle_notification`, which refuses them because the Backup product gate (`0x012F0003`, `0x00A40000`, `0x012F0020` all 0) leaves the function mode at 0. No angle stream exists on this model (§9). |
| 0002 | [image-sensor-control-surface](<0002. image-sensor-control-surface.md>) | **D3, precise negative.** IMX156 control (P2S serializer, write-only, `Imager::SetExposure/SetRead`) lives ONLY in av-cam.bin — `IMX156`/`P2SWait`/`436AE4EC` in ZERO of 627 `.c`. App reaches it only indirectly (ISO/shutter/aperture → engine AE loop); the only app-facing surface is read-only frame-size (EID 0x2065). brick-0 by inaccessibility |

## Open Items
- Start/stop IDs are `0x0200`/`0x0201` (§8). The angle event ID, its ParamList and the axis mapping cannot be produced on an ILCE-5000: the product gate disables the level (§9). They need a body whose Backup enables the level.
- A real-camera log from the Android `OrientationWatcher` would confirm the gate on hardware. It is read-only and optional.

Raw dumps (IDA, device captures, app source quotes) are in `packages/data/re/` (private).
