# docs/RE/playback

Reverse engineering of the stock handling paths for playback (movie playback) and gallery/review (stored images, especially RAW .ARW). This is the evidence base for the route-b custom UI to drive/replace playback and the gallery directly. Status: 4 reports written, centered on static analysis (local Hex-Rays cache cross-checked against emulator RE docs). Items requiring device confirmation are listed in each document.

| No. | Title | One-line summary |
|---|---|---|
| 0001 | [video-playback](<0001. video-playback.md>) | Movie playback pipeline: container (AVCHD/MP4) → InfraMovieDecoder → SA ZIMA (AVC) → VDF YUV pin → VPH ch51, audio SA codecs, transport/control panel, route-b integration model |
| 0002 | [raw-gallery-thumbnail](<0002. raw-gallery-thumbnail.md>) | Gallery data model (MprIf/ObjMedia/AV index DB), funcMode-21 views (ViewIndexPb/ViewSinglePb), RAW thumbnail/preview = embedded ScreenNail (not a re-develop), InfraCacheMgr thumbnail cache, route-b integration model |
| 0003 | [stock-browser-position](<0003. stock-browser-position.md>) | Reading the stock browser's groups, item counts and current content; why a stock screen cannot yet be opened at a chosen file |
| 0004 | [end-of-stream-and-stop-contract](<0004. end-of-stream-and-stop-contract.md>) | What the DSPs owe the firmware at the end of a clip and after MENU: the video stop answer does not wait for queued pictures, audio replies `0x68`, `0x66`, `0x72`. Implemented as `-M movie-play=on`; natural end, MENU, pause and resume work for MP4. AVCHD does not play yet |
| — | [movie/0003 §2](../movie/<0003. record-dataflow-and-playback-paths.md>) | **D3** two-path split: Path A on-camera gallery = `ObjPlayerMprAcsr::PlayMovie/PlayStillSingle`→libmpr/AviMMgr→ch51 (intra-im.elf, no SDCom); Path B = SDCom Player factory `Decode/Display/Record/DetectFace` (still-only, category 5). **Movie playback: zero SDCom surface** (precise negative) |

## Key conclusions (summary)
- **The playback video plane = VPH ch51 (panel YUV)** — the same plane as live view. Our OSD (ch53 panel OSD) stays separate as-is → the same structure as the route-b shooting passthrough allows an overlay on playback too.
- **Stock playback/gallery is a separate media subsystem** (engine ModelManager → ObjMedia/ObjCntMgr/MprIf → libmpr). In the emulator this PLAY path has historically been unstable because of its dependency on the EE_STOP handshake (it now completes with null-SA), and driving it on a real device is brick-sensitive.
- **RAW thumbnails/previews are not a re-develop; the embedded ScreenNail/thumbnail JPEG put into the ARW at capture time is decoded.** The engine RAW re-develop (InfDecoder ExecCmd_IMG_RawDevelop) is only a separate feature (RAW→JPEG/magnification), not the default gallery display path.
- **Recommended route-b model**: still-image gallery = we open DCIM directly and decode the embedded JPEG (already implemented as `playback_inproc.cpp`, brick-safe). Movies = driving the stock decoder is impractical → trigger stock playback and overlay only our OSD (same as the shooting passthrough).

The [pinned stock MP4 trace](<0001. video-playback.md#8-pinned-stock-mp4-playback-trace>) follows the registered synthetic clip through decoder open and picture-buffer exhaustion. The retained SA0 startup image confirms that the DSP loads its next branch target independently of the table-pointer mailbox. The stock resident relocates its second stage and configures separate windows for the following descriptor and code.

The [stock-recorded MP4 gallery replay](<0001. video-playback.md#816-stock-recorded-mp4-first-sample-admission>) identified an earlier issue in the recorder output: the empty video sync-sample table causes first-sample rejection despite decodable IDR access units.

[YC compression on the panel path](<0001. video-playback.md#yc-compression-on-the-panel-path-why-movie-frames-looked-luma-only>) corrects the luma-only reading of movie frames: the one-byte-per-pixel panel format is hardware-compressed colour, written through `F3802000` (movie) or `F388E000` (live view) and expanded by the VPH reader at `F3442000`.

[End of a clip](<0001. video-playback.md#end-of-a-clip-the-stop-reply-contract-and-what-fails-after-it>) corrects attention `0x36` to DEC_FAIL (the AUD_STREAM name belongs to `0x35`), gives the D701 stop reply contract, and shows that natural end and early MENU both fail one step after a successful Stop, in codec operation `0x0D`. The failing event is the video decoder close: it returns -1 because the decoder has not completed its stop, whose acknowledgement the DSP writes at `+0x5C` of the completion ring. A [live check](<0001. video-playback.md#live-check-the-stop-acknowledgement-ends-the-clip-normally-and-movie-colour>) with that acknowledgement modelled ended the clip on the stock clip view with no System Error, in the private diagnostic build.
