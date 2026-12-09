# movie — Movie Recording / Image Stabilization / Zoom

> The behavior and route-b drivability of the a5000's movie recording (RECORD/ENCODE) pipeline, SteadyShot (still/movie), and zoom (optical/ClearImage/digital). Playback (decode/gallery) belongs to [playback](../playback/README.md) — no overlap.

Status: static analysis confirmed (cross-checked against the local Hex-Rays cache `packages/data/re/ida/` + SDCom catalog + emulator RE docs). The real-data encode (SA DSP) and some param enum values need device confirmation (stated in each document).

## Documents
| # | Title | Contents |
|---|---|---|
| [0001](0001.%20movie-record.md) | Movie recording pipeline | start/stop state machine, container/codec (AVCHD/MP4, H.264 profile, fps/bitrate), engine encoder (InfMovieEncoder) + SA DSP + mux/write, audio (mic/level/wind noise) |
| [0002](0002.%20steadyshot-and-zoom.md) | SteadyShot & Zoom | still (lens OSS) vs movie (OSS + electronic) SteadyShot, optical/ClearImage (super-resolution)/digital zoom, magnification stepping, zoom live view plane |
| [0003](<0003. record-dataflow-and-playback-paths.md>) | **D3** Record dataflow + playback paths | SDCom→processor→`SystemEventIssuerMovie::issueEvent(cat 22)`→`s_postEventFunc`→`ModelMovieRec`; hook registrant = ScalarView ctor (libObj:719249); 0x3002 gated on 0x3000 preconditions; two playback paths (view/MprIf vs SDCom still-only); **movie playback has zero SDCom surface** |

## One-Line Conclusions (per-feature control id + mechanism + route-b)
| Feature | control | Engine mechanism | route-b |
|---|---|---|---|
| Recording start/stop | SDCom `StartMovieRecording 0x3002` / `StopMovieRecording 0x3003` (preceded by `MovieConnectMedia 0x3000`) | `ObjMovieRecorder`→`InfMovieEncoder` (EncOpen2/EncStart2/EncStop2)→SA DSP ZIMA H.264 encode→MC/SDF mux→SD | **Drivable** (SDCom toggle). Encode/mux stay stock |
| Format/record setting | Setting nodes `MovieFileFormat`/`MovieRecSetting` + SDCom `MovieSetParameters 0x300A` | EncOpen2 `codecId`/`fileFormat` selection (AVCHD/MP4, dual-rec) | Toggleable but enum values need measurement; recommend keeping some stock setting paths |
| Audio | Setting nodes `MovieAudioRecordingLevel`/`WindNoiseReduction` + SDCom `AudioSetParameters 0x3100` | Built-in mic→AudioIp capture ring→SA DSP AAC/AC-3 encode, wind NR = AudioIp IIR low-cut filter | **Drivable** (SDCom), PCM path stays stock |
| Still SteadyShot | param `331 steadyShotStill` (`CameraSetParameters 0x1003`) | **Lens OSS (optical) only** — no body IS. Lens OSS commanded over UART1 | **Drivable** |
| Movie SteadyShot | param `372 steadyShotMovie` | Lens OSS + **electronic** (angle-of-view crop/rotation correction, gyro angle) | **Drivable** |
| Optical zoom (PZ) | `CameraStartZoom 0x102E` (speed 1..8)/`StopZoom 0x102F`, `KEY_LENS_ZOOM_LEVER` | Lens PZ motor driven over UART1 | **Drivable** (PZ lenses only) |
| ClearImage zoom | param `345 superResolutionZoomMode` + zoom command | Engine SDF **super-resolution filter** (`SequenceFilterSuperResolutionCmd`) | **Drivable**, computation stays stock |
| Digital zoom | param `346` (+`344 smartZoom`) + `SetDigitalZoom 0x1030` (param 102) | Engine crop + upscale | **Drivable** |

Recommended model = **same as shooting passthrough** ([route-b-stock-osd-passthrough]): the stock engine handles video/encode/zoom/OSS (ch51 video plane), and our UI toggles/triggers via SDCom and overlays only the ch53 OSD.
