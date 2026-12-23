# movie — Movie Recording / Image Stabilization / Zoom

> The behavior and route-b drivability of the a5000's movie recording (RECORD/ENCODE) pipeline, SteadyShot (still/movie), and zoom (optical/ClearImage/digital). Playback (decode/gallery) belongs to [playback](../playback/README.md) — no overlap.

Status: static analysis confirmed (cross-checked against the local Hex-Rays cache `packages/data/re/ida/` + SDCom catalog + emulator RE docs). The early stock recording trace reproduced start and stop and saved an MP4 with no video payload. The capture traces identify a stock DMM rendezvous allocation failure once eight movie surfaces remain held. An isolated SA0 release-watermark model restored native buffer recycling and delivered 215 diagnostic AVC reports and 430 accepted ES queue entries in one replay. Native video write-pointer notifications reached the stream endpoint. Separate AVC metadata and AudioIp PCM candidates recovered native SPS/PPS counts and one stock AAC StartEncode dispatch. Isolated SA3 candidates restore driver readiness and consume the native five-command audio setup batch. A cold stock AAC replay consumed 128 reports generated from the native PCM ring and wrote one AAC sample description to its MP4. The native AAC stop request stayed busy and both MP4 tracks still had zero samples ([0003](<0003. record-dataflow-and-playback-paths.md#native-spica-job-production-after-movie-starts>)).

The sync-class diagnostic passed native video reservation and wrote both AVC and AAC track descriptions. The MP4 still contained no samples. Its AVC description revealed that the muxer expects length-prefixed NAL units. See [0003](<0003. record-dataflow-and-playback-paths.md>).

A stock cold replay using physical Movie input finalized an eight-second MP4 with 240 strictly decoded H.264 frames at 1440 × 1080 and 375 strictly decoded AAC frames at 48 kHz stereo. The isolated model used a synthetic frame fixture and a generated PCM tone. The stock gallery accepted the unmodified MP4 and submitted five AVC picture descriptors. The playback screen remained at 0:00:00 while the decoder awaited picture completions. Scene-derived encoding and AVCHD also remain open. See [0003](<0003. record-dataflow-and-playback-paths.md>).

A later [paired native Movie capture](<0003. record-dataflow-and-playback-paths.md#paired-stock-and-guarded-native-movie-capture>) used the same opt-in recorder model on stock and guarded CFW. Both MP4s strictly decoded with 120 video and 187 audio frames. Every sampled source byte was zero.

The [Movie DMA direction check](../emulator/RE_MOVIE_STANDBY.md#614-movie-spica-dma-direction-and-the-missing-panel-handoff) identifies the 88,000-byte region as a SPICA path-B input and separates it from the IIB output.
The [RC strip replay](../emulator/RE_MOVIE_STANDBY.md#617-movie-rc-output-2-supplies-spica-selector-1)
identifies the Movie SPICA input producer and traces the two-frame
MDMA descriptor ring that supplies its 1440 × 1080 stream.
The [request and IRQ trace](../emulator/RE_MOVIE_STANDBY.md#618-movie-rc-request-setup-and-the-separate-dram-interrupt)
maps Movie RC setup, status readbacks, and the DRAM output's IRQ 40 dispatch.
The [RGB APL control](<0007. native-apl-setup-and-completion.md#rgb-scene-and-the-still-strip-apl-control>)
matched the scene in still P and traced why the existing still-strip APL model leaves the Movie P preview black.
The [Movie scene model](<0007. native-apl-setup-and-completion.md#modeled-movie-preview>)
reproduced the supplied RGB scenes in stock and guarded replacement Movie P and through a stock REC run.
The [scene-derived MP4 diagnostic](<0007. native-apl-setup-and-completion.md#scene-derived-mp4-diagnostic>)
encoded the native APL surface and verified the decoded scene in a progressive 1440 × 1080 MP4.
[Native Gallery playback](<0007. native-apl-setup-and-completion.md#native-gallery-playback-of-the-scene-recording>)
played the scene recording to completion with PCM once the native writer received both IDR and P pictures.
The [changing-scene test](<0007. native-apl-setup-and-completion.md#changing-scene-input>)
verified predicted pixels when adjacent encoder requests supplied distinct surfaces.
The [AVCHD 60i field replay](<0005. avchd-encoder-request-and-field-pictures.md#7-scene-input-for-1920--1080-60i>)
verified both source parities at the native SA0 input and the live LCD during REC.
The [native AVCHD mux replay](<0005. avchd-encoder-request-and-field-pictures.md#field-scenes-through-the-native-mux>)
saved and played the scene with both field parities. The [plane prediction replay](<0005. avchd-encoder-request-and-field-pictures.md#moving-ramp-with-plane-prediction>)
also saved and played a moving ramp at a bounded luma error in stock and guarded sessions.
The [24p FH preview](<0005. avchd-encoder-request-and-field-pictures.md#24p-fh-preview-surface>) fills the stock panel. [24p encoder diagnostics](<0005. avchd-encoder-request-and-field-pictures.md#24p-scene-encoding-with-a-start-deadline-diagnostic>) decode progressive scene output from SA0. Native 24p startup timing and final clip publication remain open.
Native 24p source pins continue arriving past the final V after Stop. The encoder's final picture and segment-end entries remain unreached.
The paired 60i trace finalized both streams. A 47.952 Hz 24p V-clock diagnostic reproduced the native BeginEnc deadline miss.
The 24p codec sent a source timing update at frame 2. The source read the same timing word at codec frame 4 and used it to build the late BeginEnc deadline. In the 60i controls the first update matched the current codec frame.
The native mode-ready path constructed the first 24p timing record at frame 2. Separate 48-rate engine VD and 30-rate V-clock controls reproduced the deadline miss and zero-byte clip.
The paired native dispatch trace measured three raw codec increments before the 24p timing record reached the source. The corresponding 60i delivery had zero intervening increments and that clip decoded successfully.
A replay with deterministic scheduling disabled reproduced the three- and zero-increment dispatch intervals. The 60i clip decoded and the 24p output remained empty.
[Live 60i AVCHD interruption](<0008. interrupted-mp4-card-return.md#removal-during-live-avchd-publication>) leaves a decodable prefix in the bytes read before native recovery removes the partial file in stock and guarded replacement sessions.

## Documents
| # | Title | Contents |
|---|---|---|
| [0001](0001.%20movie-record.md) | Movie recording pipeline | start/stop state machine, container/codec (AVCHD/MP4, H.264 profile, fps/bitrate), engine encoder (InfMovieEncoder) + SA DSP + mux/write, audio (mic/level/wind noise) |
| [0002](0002.%20steadyshot-and-zoom.md) | SteadyShot & Zoom | still (lens OSS) vs movie (OSS + electronic) SteadyShot, optical/ClearImage (super-resolution)/digital zoom, magnification stepping, zoom live view plane, and guarded S46 Fine JPEG cap and caution verification |
| [0003](<0003. record-dataflow-and-playback-paths.md>) | **D3** Record dataflow + playback paths | SDCom→processor→`SystemEventIssuerMovie::issueEvent(cat 22)`→`s_postEventFunc`→`ModelMovieRec`; hook registrant = ScalarView ctor (libObj:719249); 0x3002 gated on 0x3000 preconditions; two playback paths (view/MprIf vs SDCom still-only); **movie playback has zero SDCom surface** |
| [0004](<0004. avchd-segment-end-and-clip-listing.md>) | AVCHD segment end and clip listing | Why the emulator's AVCHD file ended after one picture, and what stock needs to list a clip |
| [0005](<0005. avchd-encoder-request-and-field-pictures.md>) | AVCHD encoder request and field pictures | What the firmware asks SA0 for (PAFF, 15-frame GOP, B fields, CABAC), the access unit the model builds, and the checks of a recorded clip |
| [0006](<0006. recording-state-and-times-on-the-panel.md>) | Recording state and times on the panel | Model `@M0D4`: state, elapsed time, remaining time. Our shooting screen shows them. MOVIE closes every screen |
| [0007](<0007. native-apl-setup-and-completion.md>) | Native APL setup and completion | Movie P input selector, output-ring record, address registers, compressed YC writer and VPH reader, and separate IRQ path |
| [0008](<0008. interrupted-mp4-card-return.md>) | Interrupted MP4 card return | Native recovery confirmation after verified card return, same-session recording and NOHOT suspension. Stock and the guarded replacement leave the partial MP4 unchanged when the card is removed during first publication. |
| [0009](<0009. final-gop-and-thm-thumbnail.md>) | Final GOP and THM thumbnail | The last one-picture IDR group not being played is stock libmpr behaviour (SetPlayEnd's backward sync search). The THM was an emulator gap (resize refused the compressed surface, JPEG ignored its input), fixed on inner `eng-movie-tail-thm`. The guarded-CFW "playback stall" is the stock paused preview after our hand-off, not a regression (§4). |
| [0010](<0010. clip-end-silence-second-clip-and-other-formats.md>) | Clip-end silence, second clip, other formats | Emulator gaps fixed (opt-in): silence after a clip's end, MP4 VGA record/play, AVCHD 60i FX/FH, two clips per session; AVCHD fast forward 1–4 works. Open: VGA scene/thumbnail, AVCHD 24p and bitrate. |
| [0011](<0011. vga-scene-thumbnail-and-the-two-avchd-items.md>) | VGA scene/thumbnail and the two AVCHD items | MP4 VGA shows the scene and a real thumbnail (opt-in). AVCHD 24p's 0-byte clip is a stock SDF frame-number race (not a model gap); the ~35 Mbit/s AVCHD bitrate is a model simplification (no rate control). |
| [0012](<0012. aac-decode-batch-sample-accounting.md>) | AAC decode-batch sample accounting | The per-batch AAC PCM sample count is exact: units×1024 per batch, total = N×1024 = duration×rate, boundaries 1024-aligned, no priming/padding; the ≤308-unit cross-batch delta is the separate-host-call PNS artifact, not a count bug. No code change. |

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

## AVCHD

[0004](<0004. avchd-segment-end-and-clip-listing.md>) explains the one-picture AVCHD file in the emulator: the SA0 model labelled every report as an I-picture, so the multiplexer divided the recording at the third report. After that fix, a skipped V number and unanswered encoder commands still blocked the file. With all three corrected, stock saves a complete AVCHD clip (section 10). It also lists the gates a copied clip has to pass before stock shows it.
