# sensor — Motion/Orientation Sensor (Accelerometer, Digital Level)

The path that reads body attitude/orientation. accel.ko (MMA845x) → libdig_level (angle, quadrant) → SDCom event / Android HAL. All read/subscribe = brick-safe.

| No. | Report | Status |
|---|---|---|
| 0001 | [Reading body rotation/orientation](0001.%20orientation-read.md) | derived (producer chain, 4-quadrant classification, SDCom/Android paths); msgId and axis mapping await real-hardware confirmation |

## Open Items
- Numeric msgId of `StartDigitalLevel`/`StopDigitalLevel`, SD_EVENT_ID and ParamList layout of `SDEVENT_DIGITALLEVEL_ANGLE_UPDATE` (event round-trip instrumentation)
- Whether the a5000 real hardware actually emits an angle stream (`PROP_DEVICE_DIGITAL_LEVEL`); verify immediately with the Android `OrientationWatcher` log
- Seal the 1:1 axis/sign mapping of libdig_level 0/1/2/3 ↔ Android 0/90/180/270 ↔ EXIF orientation

Raw dumps (IDA, device captures, app source quotes) are in `packages/data/re/` (private).
