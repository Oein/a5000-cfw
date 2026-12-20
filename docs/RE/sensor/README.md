# sensor — Motion/Orientation Sensor (Accelerometer, Digital Level)

The path that reads body attitude/orientation. accel.ko (MMA845x) → libdig_level (angle, quadrant) → SDCom event / Android HAL. All read/subscribe = brick-safe.

| No. | Report | Status |
|---|---|---|
| 0001 | [Reading body rotation/orientation](0001.%20orientation-read.md) | Derived producer chain and quadrant logic. Stock application mode confirmed SDCom start/stop through the native parser. Angle output, client event identity and physical-axis correspondence remain open. |
| 0002 | [image-sensor-control-surface](<0002. image-sensor-control-surface.md>) | **D3, precise negative.** IMX156 control (P2S serializer, write-only, `Imager::SetExposure/SetRead`) lives ONLY in av-cam.bin — `IMX156`/`P2SWait`/`436AE4EC` in ZERO of 627 `.c`. App reaches it only indirectly (ISO/shutter/aperture → engine AE loop); the only app-facing surface is read-only frame-size (EID 0x2065). brick-0 by inaccessibility |

## Open Items
- Numeric msgId of `StartDigitalLevel`/`StopDigitalLevel`, SD_EVENT_ID and ParamList layout of `SDEVENT_DIGITALLEVEL_ANGLE_UPDATE` (event round-trip instrumentation)
- Whether the a5000 real hardware actually emits an angle stream (`PROP_DEVICE_DIGITAL_LEVEL`); verify immediately with the Android `OrientationWatcher` log
- Seal the 1:1 axis/sign mapping of libdig_level 0/1/2/3 ↔ Android 0/90/180/270 ↔ EXIF orientation

Raw dumps (IDA, device captures, app source quotes) are in `packages/data/re/` (private).
